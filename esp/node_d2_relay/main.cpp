#include <Arduino.h>
#include <WiFi.h>
#include <esp_now.h>
#include <esp_wifi.h>
#include <string.h>
#include "rf_protocol.h"
#include "../secrets.h"

namespace {
  struct RxPacket {
    uint8_t  src_mac[6];
    uint8_t  data[SafetyConfig::WIRE_FRAME_BYTES];
    uint32_t rx_ms;
  };

  struct DedupKey {
    uint8_t  origin;
    uint8_t  type;
    uint64_t boot_id;
    uint32_t seq;
    bool     used;
  };

  constexpr size_t RX_QUEUE_LEN = 16;
  constexpr size_t DEDUP_SIZE   = 64;

  QueueHandle_t rx_queue = nullptr;
  DedupKey      dedup_ring[DEDUP_SIZE]{};
  size_t        dedup_head = 0;

  volatile bool last_send_done = false;
  volatile bool last_send_ok   = false;

  uint32_t stat_forwarded = 0;
  uint32_t stat_dropped   = 0;
  uint32_t last_stat_ms   = 0;

  bool macEquals(const uint8_t a[6], const uint8_t b[6]) {
    return memcmp(a, b, 6) == 0;
  }

  bool isDuplicate(const RfFrame& f) {
    for (size_t i = 0; i < DEDUP_SIZE; ++i) {
      if (dedup_ring[i].used &&
          dedup_ring[i].origin  == static_cast<uint8_t>(f.origin) &&
          dedup_ring[i].type    == static_cast<uint8_t>(f.type) &&
          dedup_ring[i].boot_id == f.boot_id &&
          dedup_ring[i].seq     == f.seq) {
        return true;
      }
    }
    return false;
  }

  void rememberFrame(const RfFrame& f) {
    dedup_ring[dedup_head].origin  = static_cast<uint8_t>(f.origin);
    dedup_ring[dedup_head].type    = static_cast<uint8_t>(f.type);
    dedup_ring[dedup_head].boot_id = f.boot_id;
    dedup_ring[dedup_head].seq     = f.seq;
    dedup_ring[dedup_head].used    = true;
    dedup_head = (dedup_head + 1) % DEDUP_SIZE;
  }

  bool addPeer(const uint8_t mac[6]) {
    esp_now_peer_info_t peer{};
    memcpy(peer.peer_addr, mac, 6);
    peer.channel = WIFI_CHANNEL;
    peer.encrypt = false;
    return esp_now_add_peer(&peer) == ESP_OK;
  }

  // Bloke etmeyen ESP-NOW alma callback'i: sadece boyut + MAC kontrol edip kuyruga atar
  void onDataRecv(const uint8_t* mac, const uint8_t* data, int len) {
    if (!mac || !data || len != SafetyConfig::WIRE_FRAME_BYTES) return;
    if (!macEquals(mac, MAC_D1_SENSOR) && !macEquals(mac, MAC_D3_GATEWAY)) return;

    RxPacket pkt;
    memcpy(pkt.src_mac, mac, 6);
    memcpy(pkt.data, data, SafetyConfig::WIRE_FRAME_BYTES);
    pkt.rx_ms = millis();

    BaseType_t woken = pdFALSE;
    xQueueSendFromISR(rx_queue, &pkt, &woken);
    if (woken) portYIELD_FROM_ISR();
  }

  void onDataSent(const uint8_t* /*mac*/, esp_now_send_status_t status) {
    last_send_ok   = (status == ESP_NOW_SEND_SUCCESS);
    last_send_done = true;
  }

  bool sendWithRetry(const uint8_t dst_mac[6], const uint8_t wire[SafetyConfig::WIRE_FRAME_BYTES]) {
    for (uint8_t attempt = 1; attempt <= SafetyConfig::MAX_SEND_ATTEMPTS; ++attempt) {
      last_send_done = false;
      last_send_ok   = false;
      if (esp_now_send(dst_mac, wire, SafetyConfig::WIRE_FRAME_BYTES) == ESP_OK) {
        uint32_t t0 = millis();
        while (!last_send_done && (millis() - t0) < 50) {
          delay(1);
        }
        if (last_send_done && last_send_ok) return true;
      }
      if (attempt < SafetyConfig::MAX_SEND_ATTEMPTS) {
        delay(SafetyConfig::RETRY_BACKOFF_MS);
      }
    }
    return false;
  }
}

void setup() {
  Serial.begin(115200);
  delay(1000);
  Serial.println("\n=== D2 RELAY (ESP-NOW 2-HOP AKTARICI) ===");

  rx_queue = xQueueCreate(RX_QUEUE_LEN, sizeof(RxPacket));
  if (!rx_queue) {
    Serial.println("[D2] HATA: Kuyruk olusturulamadi!");
    while (true) delay(1000);
  }

  WiFi.mode(WIFI_STA);
  WiFi.disconnect();
  esp_wifi_set_channel(WIFI_CHANNEL, WIFI_SECOND_CHAN_NONE);

  if (esp_now_init() != ESP_OK) {
    Serial.println("[D2] HATA: ESP-NOW baslatilamadi!");
    while (true) delay(1000);
  }

  esp_now_register_recv_cb(onDataRecv);
  esp_now_register_send_cb(onDataSent);

  addPeer(MAC_D1_SENSOR);
  addPeer(MAC_D3_GATEWAY);

  Serial.printf("[D2] Hazir | MAC=%s | Sabit Kanal=%u\n",
                WiFi.macAddress().c_str(), WIFI_CHANNEL);
}

void loop() {
  RxPacket pkt;
  while (xQueueReceive(rx_queue, &pkt, 0) == pdTRUE) {
    uint32_t age = millis() - pkt.rx_ms;
    if (age > SafetyConfig::RF_QUEUE_MAX_AGE_MS) {
      stat_dropped++;
      continue;
    }

    RfFrame f;
    if (!rf_decode(pkt.data, SafetyConfig::WIRE_FRAME_BYTES, f)) {
      stat_dropped++;
      continue;
    }

    // D2 yalnizca ilk hop paketlerini (hops=0, ttl=2) kabul eder
    if (f.hops != 0 || f.ttl != 2) {
      stat_dropped++;
      continue;
    }

    // Siki yon ve kaynak MAC eslesmesi
    const uint8_t* dst_mac = nullptr;
    if (macEquals(pkt.src_mac, MAC_D1_SENSOR) &&
        f.origin == NodeId::D1_SENSOR && f.destination == NodeId::D3_GATEWAY) {
      dst_mac = MAC_D3_GATEWAY;
    } else if (macEquals(pkt.src_mac, MAC_D3_GATEWAY) &&
               f.origin == NodeId::D3_GATEWAY && f.destination == NodeId::D1_SENSOR) {
      dst_mac = MAC_D1_SENSOR;
    } else {
      stat_dropped++;
      continue;
    }

    if (isDuplicate(f)) {
      stat_dropped++;
      continue;
    }
    rememberFrame(f);

    // Yalnizca hops (+1) ve ttl (-1) guncellenir
    if (!rf_apply_hop(f)) {
      stat_dropped++;
      continue;
    }

    uint8_t out_wire[SafetyConfig::WIRE_FRAME_BYTES];
    if (!rf_encode(f, out_wire)) {
      stat_dropped++;
      continue;
    }

    if (sendWithRetry(dst_mac, out_wire)) {
      stat_forwarded++;
    } else {
      stat_dropped++;
    }
  }

  uint32_t now = millis();
  if (now - last_stat_ms >= 5000) {
    last_stat_ms = now;
    Serial.printf("[D2] Iletilen=%lu | Dusurulen=%lu | Kanal=%u\n",
                  static_cast<unsigned long>(stat_forwarded),
                  static_cast<unsigned long>(stat_dropped),
                  WIFI_CHANNEL);
  }
}