#include <Arduino.h>
#include "d3_mqtt_bridge.h"

D3MqttBridge bridge;
uint32_t last_sim_tel_ms = 0;
uint32_t sim_seq = 0;

static void onCommandReceived(const RfFrame& cmd) {
  char run_h[17];
  rf_u64_to_hex16(cmd.run_id, run_h);
  Serial.printf("[D3] GECERLI KOMUT ALINDI -> type=%u run_id=%s duration=%lums\n",
                static_cast<unsigned>(cmd.type), run_h,
                static_cast<unsigned long>(cmd.duration_ms));
}

void setup() {
  Serial.begin(115200);
  delay(1000);
  Serial.println("\n=== D3 GATEWAY (Wi-Fi + MQTT) ===");
  bridge.begin(onCommandReceived);
}

void loop() {
  bridge.loop();

  uint32_t now = millis();
  if (bridge.isConnected() && (now - last_sim_tel_ms >= SafetyConfig::TELEMETRY_INTERVAL_MS)) {
    last_sim_tel_ms = now;

    RfFrame tel;
    tel.type = FrameType::TELEMETRY;
    tel.origin = NodeId::D1_SENSOR;
    tel.destination = NodeId::D3_GATEWAY;
    tel.hops = 2;
    tel.ttl = 0;
    tel.boot_id = 0x0000000755076858ULL;
    tel.seq = ++sim_seq;
    tel.adc_raw = 2400;
    tel.has_moisture_pct = true;
    tel.moisture_pct_x100 = 3333;
    tel.quality = SensorQuality::VALID;
    tel.calibration_revision = 1;
    tel.sample_age_ms = 100;
    tel.uptime_ms = now;

    bool ok = bridge.publishUplink(tel, false, 15, false, 0);
    Serial.printf("[D3] Telemetry yayinlandi (seq=%lu): %s\n",
                  static_cast<unsigned long>(tel.seq), ok ? "OK" : "HATA");
  }
}