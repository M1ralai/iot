#include "d3_mqtt_codec.h"
#include <ArduinoJson.h>
#include <stdio.h>
#include <string.h>

namespace {
  const char* qualityToStr(SensorQuality q) {
    switch (q) {
      case SensorQuality::VALID:        return "valid";
      case SensorQuality::UNCALIBRATED: return "uncalibrated";
      case SensorQuality::DISCONNECTED: return "disconnected";
      case SensorQuality::SATURATED:    return "saturated";
      case SensorQuality::SENSOR_FAULT: return "sensor_fault";
      default:                          return nullptr;
    }
  }

  const char* ackStatusToStr(AckStatus s) {
    switch (s) {
      case AckStatus::ACCEPTED:  return "accepted";
      case AckStatus::APPLIED:   return "applied";
      case AckStatus::STOPPED:   return "stopped";
      case AckStatus::COMPLETED: return "completed";
      case AckStatus::REJECTED:  return "rejected";
      case AckStatus::FAULT:     return "fault";
      default:                   return nullptr;
    }
  }

  const char* reasonToStr(ReasonCode r) {
    switch (r) {
      case ReasonCode::OK:            return "ok";
      case ReasonCode::EXPIRED:       return "expired";
      case ReasonCode::BOOT_MISMATCH: return "boot_mismatch";
      case ReasonCode::BUSY:          return "busy";
      case ReasonCode::MANUAL_STOP:   return "manual_stop";
      case ReasonCode::LEASE_EXPIRED: return "lease_expired";
      case ReasonCode::HARD_CAP:      return "hard_cap";
      case ReasonCode::SENSOR_FAULT:  return "sensor_fault";
      case ReasonCode::COOLDOWN:      return "cooldown";
      case ReasonCode::INVALID_FRAME: return "invalid_frame";
      default:                        return nullptr;
    }
  }

  // ^[0-9a-f]{16}$ ve sifir olmamali kurali
  bool parseNonZeroHex16(const char* s, uint64_t& out) {
    if (!s || strlen(s) != 16) return false;
    uint64_t val = 0;
    for (int i = 0; i < 16; ++i) {
      char c = s[i];
      uint8_t nib = 0;
      if (c >= '0' && c <= '9') nib = static_cast<uint8_t>(c - '0');
      else if (c >= 'a' && c <= 'f') nib = static_cast<uint8_t>(10 + (c - 'a'));
      else return false;
      val = (val << 4) | nib;
    }
    if (val == 0) return false;
    out = val;
    return true;
  }

  bool isNonEmptyStr(const char* s) { return s && s[0] != '\0'; }
}

bool d3_encode_status_json(const GatewayIds& gw, uint64_t message_id, bool online,
                           char* out_buf, size_t out_size, size_t& out_len) {
  if (!out_buf || out_size == 0 || gw.boot_id == 0 || gw.session_id == 0 || message_id == 0) {
    return false;
  }

  char boot_h[17], sess_h[17], msg_h[17];
  rf_u64_to_hex16(gw.boot_id, boot_h);
  rf_u64_to_hex16(gw.session_id, sess_h);
  rf_u64_to_hex16(message_id, msg_h);

  JsonDocument doc;
  doc["schema_version"]     = SafetyConfig::MQTT_SCHEMA_VERSION;
  doc["kind"]               = "status";
  doc["gateway_id"]         = "gw-01";
  doc["gateway_boot_id"]    = boot_h;
  doc["gateway_session_id"] = sess_h;
  doc["message_id"]         = msg_h;
  doc["state"]              = online ? "online" : "offline";

  out_len = serializeJson(doc, out_buf, out_size);
  return (out_len > 0 && out_len < out_size && out_len <= SafetyConfig::MAX_MQTT_PAYLOAD_BYTES);
}

bool d3_encode_uplink_json(const GatewayIds& gw, uint64_t message_id, const RfFrame& f,
                           bool historical, uint32_t queue_age_ms,
                           bool has_rssi, int8_t last_hop_rssi_dbm,
                           char* out_buf, size_t out_size, size_t& out_len) {
  if (!out_buf || out_size == 0 || gw.boot_id == 0 || gw.session_id == 0 || message_id == 0) {
    return false;
  }
  if (!rf_validate_frame(f)) return false;
  if (f.hops != 2 || f.ttl != 0) return false;
  if (has_rssi && last_hop_rssi_dbm > 0) return false;

  const char* kind_str = nullptr;
  if (f.type == FrameType::TELEMETRY)      kind_str = "telemetry";
  else if (f.type == FrameType::HEARTBEAT) kind_str = "heartbeat";
  else if (f.type == FrameType::ACK)       kind_str = "ack";
  else return false;

  if (f.type != FrameType::TELEMETRY && historical) return false;

  char gboot_h[17], gsess_h[17], msg_h[17];
  char fboot_h[17], cmd_h[17], run_h[17], tboot_h[17];
  rf_u64_to_hex16(gw.boot_id, gboot_h);
  rf_u64_to_hex16(gw.session_id, gsess_h);
  rf_u64_to_hex16(message_id, msg_h);
  rf_u64_to_hex16(f.boot_id, fboot_h);
  rf_u64_to_hex16(f.command_id, cmd_h);
  rf_u64_to_hex16(f.run_id, run_h);
  rf_u64_to_hex16(f.target_boot_id, tboot_h);

  JsonDocument doc;
  doc["schema_version"]       = SafetyConfig::MQTT_SCHEMA_VERSION;
  doc["kind"]                 = kind_str;
  doc["gateway_id"]           = "gw-01";
  doc["gateway_boot_id"]      = gboot_h;
  doc["gateway_session_id"]   = gsess_h;
  doc["message_id"]           = msg_h;
  doc["node_id"]              = "node-01";
  doc["historical"]           = historical;
  doc["gateway_queue_age_ms"] = queue_age_ms;
  if (has_rssi) doc["last_hop_rssi_dbm"] = last_hop_rssi_dbm;
  else          doc["last_hop_rssi_dbm"] = nullptr;

  JsonObject jf = doc["frame"].to<JsonObject>();
  jf["v"]              = f.v;
  jf["type"]           = kind_str;
  jf["origin"]         = static_cast<uint8_t>(f.origin);
  jf["destination"]    = static_cast<uint8_t>(f.destination);
  jf["hops"]           = f.hops;
  jf["ttl"]            = f.ttl;
  jf["boot_id"]        = fboot_h;
  jf["seq"]            = f.seq;
  jf["command_id"]     = cmd_h;
  jf["run_id"]         = run_h;
  jf["target_boot_id"] = tboot_h;

  JsonObject jp = jf["payload"].to<JsonObject>();
  if (f.type == FrameType::TELEMETRY) {
    jp["adc_raw"] = f.adc_raw;
    if (f.has_moisture_pct) {
      char pct_buf[12];
      snprintf(pct_buf, sizeof(pct_buf), "%u.%02u",
               f.moisture_pct_x100 / 100u, f.moisture_pct_x100 % 100u);
      jp["moisture_pct"] = serialized(pct_buf);
    } else {
      jp["moisture_pct"] = nullptr;
    }
    jp["quality"]              = qualityToStr(f.quality);
    jp["calibration_revision"] = f.calibration_revision;
    jp["sample_age_ms"]        = f.sample_age_ms;
    jp["uptime_ms"]            = f.uptime_ms;
  } else if (f.type == FrameType::HEARTBEAT) {
    char nonce_h[17];
    rf_u64_to_hex16(f.arm_nonce, nonce_h);
    jp["arm_nonce"]            = nonce_h;
    jp["pump_output_on"]       = f.pump_output_on;
    jp["fault_code"]           = f.fault_code;
    jp["calibration_revision"] = f.calibration_revision;
    jp["uptime_ms"]            = f.uptime_ms;
  } else if (f.type == FrameType::ACK) {
    jp["status"]     = ackStatusToStr(f.ack_status);
    jp["reason"]     = reasonToStr(f.ack_reason);
    jp["elapsed_ms"] = f.elapsed_ms;
    jp["uptime_ms"]  = f.uptime_ms;
  }

  out_len = serializeJson(doc, out_buf, out_size);
  return (out_len > 0 && out_len < out_size && out_len <= SafetyConfig::MAX_MQTT_PAYLOAD_BYTES);
}

bool d3_decode_command_json(const GatewayIds& gw, uint32_t next_seq,
                            const char* json_str, size_t json_len,
                            RfFrame& out_frame, const char*& out_error) {
  out_error = "ok";
  if (!json_str || json_len == 0 || json_len > SafetyConfig::MAX_MQTT_PAYLOAD_BYTES) {
    out_error = "payload_size";
    return false;
  }

  JsonDocument doc;
  DeserializationError err = deserializeJson(doc, json_str, json_len);
  if (err || !doc.is<JsonObject>()) {
    out_error = "invalid_json";
    return false;
  }

  JsonObject root = doc.as<JsonObject>();
  // additionalProperties: false -> ust seviyede tam 14 zorunlu alan olmali
  if (root.size() != 14) {
    out_error = "unexpected_root_fields";
    return false;
  }

  if (!root["schema_version"].is<int>() || root["schema_version"].as<int>() != 1) {
    out_error = "schema_version";
    return false;
  }
  const char* kind    = root["kind"]       | "";
  const char* gw_id   = root["gateway_id"] | "";
  const char* node_id = root["node_id"]    | "";
  if (strcmp(gw_id, "gw-01") != 0 || strcmp(node_id, "node-01") != 0) {
    out_error = "gateway_or_node_id";
    return false;
  }

  uint64_t gboot = 0, gsess = 0, msg_id = 0, epoch = 0, cmd_id = 0, run_id = 0, tboot = 0;
  if (!parseNonZeroHex16(root["gateway_boot_id"]    | "", gboot)  ||
      !parseNonZeroHex16(root["gateway_session_id"] | "", gsess)  ||
      !parseNonZeroHex16(root["message_id"]         | "", msg_id) ||
      !parseNonZeroHex16(root["backend_epoch"]      | "", epoch)  ||
      !parseNonZeroHex16(root["command_id"]         | "", cmd_id) ||
      !parseNonZeroHex16(root["run_id"]             | "", run_id) ||
      !parseNonZeroHex16(root["target_boot_id"]     | "", tboot)) {
    out_error = "invalid_hex16_id";
    return false;
  }
  if (gboot != gw.boot_id || gsess != gw.session_id) {
    out_error = "gateway_session_mismatch";
    return false;
  }
  if (!isNonEmptyStr(root["issued_at"] | "") || !isNonEmptyStr(root["expires_at"] | "")) {
    out_error = "missing_timestamps";
    return false;
  }
  if (!root["payload"].is<JsonObject>()) {
    out_error = "missing_payload";
    return false;
  }

  JsonObject p = root["payload"].as<JsonObject>();
  out_frame = RfFrame{};
  out_frame.v              = SafetyConfig::RF_FRAME_VERSION;
  out_frame.origin         = NodeId::D3_GATEWAY;
  out_frame.destination    = NodeId::D1_SENSOR;
  out_frame.hops           = 0;
  out_frame.ttl            = 2;
  out_frame.boot_id        = gw.boot_id;
  out_frame.seq            = next_seq;
  out_frame.command_id     = cmd_id;
  out_frame.run_id         = run_id;
  out_frame.target_boot_id = tboot;

  if (strcmp(kind, "start") == 0) {
    if (p.size() != 3) { out_error = "start_payload_fields"; return false; }
    uint64_t nonce = 0;
    if (!parseNonZeroHex16(p["arm_nonce"] | "", nonce)) { out_error = "arm_nonce"; return false; }
    if (!p["duration_ms"].is<uint32_t>() || !p["permit_budget_ms"].is<uint16_t>()) {
      out_error = "start_types";
      return false;
    }
    out_frame.type             = FrameType::START;
    out_frame.arm_nonce        = nonce;
    out_frame.duration_ms      = p["duration_ms"].as<uint32_t>();
    out_frame.permit_budget_ms = p["permit_budget_ms"].as<uint16_t>();
  } else if (strcmp(kind, "permit") == 0) {
    if (p.size() != 2) { out_error = "permit_payload_fields"; return false; }
    uint64_t nonce = 0;
    if (!parseNonZeroHex16(p["arm_nonce"] | "", nonce)) { out_error = "arm_nonce"; return false; }
    if (!p["permit_budget_ms"].is<uint16_t>()) { out_error = "permit_types"; return false; }
    out_frame.type             = FrameType::PERMIT;
    out_frame.arm_nonce        = nonce;
    out_frame.permit_budget_ms = p["permit_budget_ms"].as<uint16_t>();
  } else if (strcmp(kind, "stop") == 0) {
    if (p.size() != 0) { out_error = "stop_payload_not_empty"; return false; }
    out_frame.type = FrameType::STOP;
  } else {
    out_error = "unsupported_kind";
    return false;
  }

  if (!rf_validate_frame(out_frame)) {
    out_error = "rf_validation_failed";
    return false;
  }
  return true;
}