#include <Arduino.h>
#include <WiFi.h>
#include <esp_now.h>
#include <string.h>
#include "d3_mqtt_bridge.h"
#include "../secrets.h"

namespace {
  struct RxPacket {
    uint8_t  data[SafetyConfig::WIRE_FRAME_BYTES];
    uint32_t rx_ms;
  };

  QueueHandle_t rx_queue = nullptr;
  D3MqttBridge  bridge;

  // Go -> MQTT -> D3 -> ESP-NOW (D2'ye)
  void onCommandReceived(const RfFrame& cmd) {
    uint8_t wire[SafetyConfig::WIRE_FRAME_BYTES];
    if (!rf_encode(cmd, wire)) return;

    esp_err_t res = esp_now_send(MAC_D2_RELAY, wire, SafetyConfig::WIRE_FRAME_BYTES);
    char run_h[17];
    rf_u64_to_hex16(cmd.run_id, run_h);
    Serial.printf("[D3] Komut D2'ye iletildi -> type=%u run_id=%s res=%d\n",
                  static_cast<unsigned>(cmd.type), run_h, static_cast<int>(res));
  }

  // D2 -> ESP-NOW -> D3 (bloke etmeyen kuyruk)
  void onDataRecv(const uint8_t* mac, const uint8_t* data, int len) {
    if (!mac || !data || len != SafetyConfig::WIRE_FRAME_BYTES) return;
    if (memcmp(mac, MAC_D2_RELAY, 6) != 0) return;

    RxPacket pkt;
    memcpy(pkt.data, data, SafetyConfig::WIRE_FRAME_BYTES);
    pkt.rx_ms = millis();

    BaseType_t woken = pdFALSE;
    xQueueSendFromISR(rx_queue, &pkt, &woken);
    if (woken) portYIELD_FROM_ISR();
  }

  void initEspNow() {
    if (esp_now_init() != ESP_OK) {
      Serial.println("[D3] HATA: ESP-NOW baslatilamadi!");
      return;
    }
    esp_now_register_recv_cb(onDataRecv);

    esp_now_peer_info_t peer{};
    memcpy(peer.peer_addr, MAC_D2_RELAY, 6);
    peer.channel = 0; // Mevcut Wi-Fi STA kanalini kullan
    peer.encrypt = false;
    esp_now_add_peer(&peer);
  }
}

void setup() {
  Serial.begin(115200);
  delay(1000);
  Serial.println("\n=== D3 GATEWAY (Wi-Fi + MQTT + ESP-NOW) ===");

  rx_queue = xQueueCreate(16, sizeof(RxPacket));
  if (!rx_queue) {
    Serial.println("[D3] HATA: Kuyruk olusturulamadi!");
    while (true) delay(1000);
  }

  bridge.begin(onCommandReceived);
  initEspNow();

  Serial.printf("[D3] MAC=%s | Aktif Wi-Fi Kanali=%d (D1 ve D2'ye bu kanali yaz!)\n",
                WiFi.macAddress().c_str(), WiFi.channel());
}

void loop() {
  bridge.loop();

  RxPacket pkt;
  while (xQueueReceive(rx_queue, &pkt, 0) == pdTRUE) {
    RfFrame f;
    if (!rf_decode(pkt.data, SafetyConfig::WIRE_FRAME_BYTES, f)) continue;
    if (f.origin != NodeId::D1_SENSOR || f.destination != NodeId::D3_GATEWAY) continue;
    if (f.hops != 1 || f.ttl != 1 || !rf_apply_hop(f)) continue; // hops=2, ttl=0 olur

    uint32_t queue_age = millis() - pkt.rx_ms;
    if (bridge.isConnected()) {
      bool ok = bridge.publishUplink(f, false, queue_age, false, 0);
      Serial.printf("[D3] Uplink -> MQTT (type=%u seq=%lu): %s\n",
                    static_cast<unsigned>(f.type),
                    static_cast<unsigned long>(f.seq),
                    ok ? "OK" : "HATA");
    }
  }
}