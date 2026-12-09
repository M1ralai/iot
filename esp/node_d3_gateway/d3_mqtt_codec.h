#pragma once
#include <stddef.h>
#include <stdint.h>
#include "rf_protocol.h"

struct GatewayIds {
  uint64_t boot_id    = 0;
  uint64_t session_id = 0;
};

// D3 -> Go: status (online/offline) JSON uretir
bool d3_encode_status_json(const GatewayIds& gw, uint64_t message_id, bool online,
                           char* out_buf, size_t out_size, size_t& out_len);

// D3 -> Go: telemetry, heartbeat veya ack RfFrame -> MQTT JSON zarfi uretir
bool d3_encode_uplink_json(const GatewayIds& gw, uint64_t message_id, const RfFrame& frame,
                           bool historical, uint32_t queue_age_ms,
                           bool has_rssi, int8_t last_hop_rssi_dbm,
                           char* out_buf, size_t out_size, size_t& out_len);

// Go -> D3: commands/node-01 JSON -> siki dogrulama + RfFrame (START/PERMIT/STOP)
bool d3_decode_command_json(const GatewayIds& gw, uint32_t next_seq,
                            const char* json_str, size_t json_len,
                            RfFrame& out_frame, const char*& out_error);