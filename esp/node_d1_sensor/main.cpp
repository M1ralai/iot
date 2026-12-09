#include <Arduino.h>
#include <WiFi.h>
#include <esp_now.h>
#include <esp_wifi.h>
#include <string.h>
#include "d1_hardware.h"
#include "d1_safety.h"
#include "rf_protocol.h"
#include "../secrets.h"

namespace {
  struct RxPacket {
    uint8_t  data[SafetyConfig::WIRE_FRAME_BYTES];
    uint32_t rx_ms;
  };

  QueueHandle_t rx_queue = nullptr;
  D1Hardware    hw;
  D1Safety      safety;

  uint32_t tx_seq            = 0;
  uint32_t last_hb_ms        = 0;
  uint32_t last_tel_ms       = 0;
  uint32_t last_print_ms     = 0;
  uint64_t bench_run_seq     = 100;
  uint64_t bench_cmd_seq     = 1;

  bool sendFrameToD2(const RfFrame& f) {
    uint8_t wire[SafetyConfig::WIRE_FRAME_BYTES];
    if (!rf_encode(f, wire)) return false;
    return esp_now_send(MAC_D2_RELAY, wire, SafetyConfig::WIRE_FRAME_BYTES) == ESP_OK;
  }

  void sendAck(const AckEvent& a, uint32_t now_ms) {
    if (!a.pending || a.command_id == 0 || a.run_id == 0) return;
    RfFrame f;
    f.type        = FrameType::ACK;
    f.origin      = NodeId::D1_SENSOR;
    f.destination = NodeId::D3_GATEWAY;
    f.hops        = 0;
    f.ttl         = 2;
    f.boot_id     = hw.bootId();
    f.seq         = ++tx_seq;
    f.command_id  = a.command_id;
    f.run_id      = a.run_id;
    f.ack_status  = a.status;
    f.ack_reason  = a.reason;
    f.elapsed_ms  = a.elapsed_ms;
    f.uptime_ms   = now_ms;
    sendFrameToD2(f);
  }

  void sendHeartbeat(uint32_t now_ms) {
    RfFrame f;
    f.type                 = FrameType::HEARTBEAT;
    f.origin               = NodeId::D1_SENSOR;
    f.destination          = NodeId::D3_GATEWAY;
    f.hops                 = 0;
    f.ttl                  = 2;
    f.boot_id              = hw.bootId();
    f.seq                  = ++tx_seq;
    f.arm_nonce            = safety.latestNonce();
    f.pump_output_on       = hw.isPumpOn();
    f.fault_code           = safety.faultCode();
    f.calibration_revision = hw.calibrationRevision();
    f.uptime_ms            = now_ms;
    sendFrameToD2(f);
  }

  void sendTelemetry(uint32_t now_ms) {
    SensorReading r = safety.lastReading();
    RfFrame f;
    f.type                 = FrameType::TELEMETRY;
    f.origin               = NodeId::D1_SENSOR;
    f.destination          = NodeId::D3_GATEWAY;
    f.hops                 = 0;
    f.ttl                  = 2;
    f.boot_id              = hw.bootId();
    f.seq                  = ++tx_seq;
    f.adc_raw              = r.adc_raw;
    f.has_moisture_pct     = r.has_moisture_pct;
    f.moisture_pct_x100    = r.moisture_pct_x100;
    f.quality              = r.quality;
    f.calibration_revision = r.calibration_revision;
    f.sample_age_ms        = now_ms - r.timestamp_ms;
    f.uptime_ms            = now_ms;
    sendFrameToD2(f);
  }

  // Bloke etmeyen ESP-NOW alma callback'i: yalnizca yetkili D2 MAC'i kabul eder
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
    WiFi.mode(WIFI_STA);
    WiFi.disconnect();
    esp_wifi_set_channel(WIFI_CHANNEL, WIFI_SECOND_CHAN_NONE);

    if (esp_now_init() != ESP_OK) {
      Serial.println("[D1] HATA: ESP-NOW baslatilamadi!");
      return;
    }
    esp_now_register_recv_cb(onDataRecv);

    esp_now_peer_info_t peer{};
    memcpy(peer.peer_addr, MAC_D2_RELAY, 6);
    peer.channel = WIFI_CHANNEL;
    peer.encrypt = false;
    esp_now_add_peer(&peer);
  }
}

void setup() {
  Serial.begin(115200);
  delay(1000);

  rx_queue = xQueueCreate(16, sizeof(RxPacket));
  if (!rx_queue || !hw.begin() || !safety.begin(&hw)) {
    Serial.println("[D1] HATA: Donanim/guvenlik baslatilamadi!");
    while (true) delay(1000);
  }

  initEspNow();

  char boot_h[17];
  rf_u64_to_hex16(hw.bootId(), boot_h);
  Serial.printf("\n=== D1 SENSOR & POMPA (ESP-NOW HAZIR) ===\n");
  Serial.printf("MAC=%s | Kanal=%u | boot_id=%s\n",
                WiFi.macAddress().c_str(), WIFI_CHANNEL, boot_h);
}

void loop() {
  uint32_t now = millis();

  // 1) Agdan bagimsiz yerel guvenlik ve sensor dongusu (asla bloke olmaz)
  safety.tick(now);

  // 2) Otonom yerel durdurma (lease_expired, hard_cap, %55 nem vb.) -> ACK gonder
  AckEvent auto_ev;
  if (safety.popAutonomousAck(auto_ev)) {
    Serial.printf("[D1] OTONOM STOP -> status=%u reason=%u elapsed=%ums\n",
                  static_cast<unsigned>(auto_ev.status),
                  static_cast<unsigned>(auto_ev.reason), auto_ev.elapsed_ms);
    sendAck(auto_ev, now);
  }

  // 3) D2'den gelen ESP-NOW komutlarini isle
  RxPacket pkt;
  while (xQueueReceive(rx_queue, &pkt, 0) == pdTRUE) {
    RfFrame f;
    if (!rf_decode(pkt.data, SafetyConfig::WIRE_FRAME_BYTES, f)) continue;
    if (f.origin != NodeId::D3_GATEWAY || f.destination != NodeId::D1_SENSOR) continue;
    if (f.hops != 1 || f.ttl != 1 || !rf_apply_hop(f)) continue;

    AckEvent ack;
    if (f.type == FrameType::START) {
      ack = safety.handleStart(f.command_id, f.run_id, f.target_boot_id,
                               f.arm_nonce, f.duration_ms, f.permit_budget_ms, now);
    } else if (f.type == FrameType::PERMIT) {
      ack = safety.handlePermit(f.command_id, f.run_id, f.target_boot_id,
                                f.arm_nonce, f.permit_budget_ms, now);
    } else if (f.type == FrameType::STOP) {
      ack = safety.handleStop(f.command_id, f.run_id, f.target_boot_id, now);
    }
    sendAck(ack, now);
  }

  // 4) Periyodik Heartbeat (1 sn) ve Telemetry (5 sn)
  if (now - last_hb_ms >= SafetyConfig::HEARTBEAT_INTERVAL_MS) {
    last_hb_ms = now;
    sendHeartbeat(now);
  }
  if (now - last_tel_ms >= SafetyConfig::TELEMETRY_INTERVAL_MS) {
    last_tel_ms = now;
    sendTelemetry(now);
  }

  // 5) Masa testi icin Seri Monitor komutlari
  if (Serial.available()) {
    String cmd = Serial.readStringUntil('\n');
    cmd.trim();
    if (cmd == "start") {
      bench_run_seq++;
      safety.handleStart(bench_cmd_seq++, bench_run_seq, hw.bootId(),
                         safety.latestNonce(), 10000, 3000, now);
    } else if (cmd == "permit") {
      safety.handlePermit(bench_cmd_seq++, bench_run_seq, hw.bootId(),
                          safety.latestNonce(), 3000, now);
    } else if (cmd == "stop") {
      safety.handleStop(bench_cmd_seq++, bench_run_seq, hw.bootId(), now);
    } else if (cmd == "wet") {
      hw.setSimulatedRawAdc(1800);
    } else if (cmd == "dry") {
      hw.setSimulatedRawAdc(2400);
    }
  }

  if (now - last_print_ms >= 3000) {
    last_print_ms = now;
    SensorReading r = safety.lastReading();
    Serial.printf("[D1] Durum=%-12s | Pompa=%-3s | Nem=%%%u.%02u\n",
                  safety.stateName(), hw.isPumpOn() ? "ON" : "OFF",
                  r.moisture_pct_x100 / 100, r.moisture_pct_x100 % 100);
  }
}