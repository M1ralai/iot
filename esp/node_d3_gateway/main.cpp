#include <Arduino.h>
#include <string.h>
#include "d3_mqtt_codec.h"

static void run_codec_tests() {
  Serial.println("\n=== D3 MQTT JSON KONTRAT TESTI (message.schema.json) ===");
  GatewayIds gw;
  gw.boot_id = 0x1111111111111111ULL;
  gw.session_id = 0x2222222222222222ULL;
  char buf[1024];
  size_t len = 0;

  // Test 1: Status (online) JSON uretimi
  bool t1 = d3_encode_status_json(gw, 0xaaaaaaaaaaaaaaaaULL, true, buf, sizeof(buf), len);
  Serial.printf("Test 1 (Status JSON)      : %s\n", t1 ? "PASS" : "FAIL");
  if (t1) Serial.println(buf);

  // Test 2: Telemetry (2-hop) -> MQTT JSON zarfi
  RfFrame tel{};
  tel.type = FrameType::TELEMETRY;
  tel.origin = NodeId::D1_SENSOR;
  tel.destination = NodeId::D3_GATEWAY;
  tel.hops = 2; tel.ttl = 0;
  tel.boot_id = 0x0000000755076858ULL;
  tel.seq = 15;
  tel.adc_raw = 2400;
  tel.has_moisture_pct = true;
  tel.moisture_pct_x100 = 3333;
  tel.quality = SensorQuality::VALID;
  tel.calibration_revision = 1;
  tel.sample_age_ms = 120;
  tel.uptime_ms = 45000;

  bool t2 = d3_encode_uplink_json(gw, 0xbbbbbbbbbbbbbbbbULL, tel, false, 45,
                                  false, 0, buf, sizeof(buf), len);
  Serial.printf("Test 2 (Telemetry JSON)   : %s\n", t2 ? "PASS" : "FAIL");
  if (t2) Serial.println(buf);

  // Test 3: Gecerli START MQTT komutu -> RfFrame donusumu
  const char* valid_start =
      "{\"schema_version\":1,\"kind\":\"start\",\"gateway_id\":\"gw-01\","
      "\"gateway_boot_id\":\"1111111111111111\",\"gateway_session_id\":\"2222222222222222\","
      "\"message_id\":\"3333333333333333\",\"node_id\":\"node-01\","
      "\"backend_epoch\":\"4444444444444444\",\"command_id\":\"5555555555555555\","
      "\"run_id\":\"6666666666666666\",\"target_boot_id\":\"0000000755076858\","
      "\"issued_at\":\"2026-12-09T18:00:00Z\",\"expires_at\":\"2026-12-09T18:00:05Z\","
      "\"payload\":{\"arm_nonce\":\"7777777777777777\",\"duration_ms\":10000,\"permit_budget_ms\":3000}}";

  RfFrame cmd{};
  const char* err = nullptr;
  bool t3 = d3_decode_command_json(gw, 1, valid_start, strlen(valid_start), cmd, err) &&
            cmd.type == FrameType::START && cmd.duration_ms == 10000;
  Serial.printf("Test 3 (Gecerli START)    : %s (err=%s)\n", t3 ? "PASS" : "FAIL", err);

  // Test 4: Tavan sure asimi (30000 ms > 25000 ms) reddi
  const char* bad_dur =
      "{\"schema_version\":1,\"kind\":\"start\",\"gateway_id\":\"gw-01\","
      "\"gateway_boot_id\":\"1111111111111111\",\"gateway_session_id\":\"2222222222222222\","
      "\"message_id\":\"3333333333333333\",\"node_id\":\"node-01\","
      "\"backend_epoch\":\"4444444444444444\",\"command_id\":\"5555555555555555\","
      "\"run_id\":\"6666666666666666\",\"target_boot_id\":\"0000000755076858\","
      "\"issued_at\":\"2026-12-09T18:00:00Z\",\"expires_at\":\"2026-12-09T18:00:05Z\","
      "\"payload\":{\"arm_nonce\":\"7777777777777777\",\"duration_ms\":30000,\"permit_budget_ms\":3000}}";
  bool t4 = !d3_decode_command_json(gw, 2, bad_dur, strlen(bad_dur), cmd, err);
  Serial.printf("Test 4 (30sn Sure Reddi)  : %s (err=%s)\n", t4 ? "PASS" : "FAIL", err);

  // Test 5: Ekstra bilinmeyen alan reddi (additionalProperties: false)
  const char* extra_field =
      "{\"schema_version\":1,\"kind\":\"stop\",\"gateway_id\":\"gw-01\","
      "\"gateway_boot_id\":\"1111111111111111\",\"gateway_session_id\":\"2222222222222222\","
      "\"message_id\":\"3333333333333333\",\"node_id\":\"node-01\","
      "\"backend_epoch\":\"4444444444444444\",\"command_id\":\"5555555555555555\","
      "\"run_id\":\"6666666666666666\",\"target_boot_id\":\"0000000755076858\","
      "\"issued_at\":\"2026-12-09T18:00:00Z\",\"expires_at\":\"2026-12-09T18:00:05Z\","
      "\"payload\":{\"fazla\":1}}";
  bool t5 = !d3_decode_command_json(gw, 3, extra_field, strlen(extra_field), cmd, err);
  Serial.printf("Test 5 (Ekstra Alan Reddi): %s (err=%s)\n", t5 ? "PASS" : "FAIL", err);
}

void setup() {
  Serial.begin(115200);
  delay(1500);
}

void loop() {
  run_codec_tests();
  delay(6000);
}