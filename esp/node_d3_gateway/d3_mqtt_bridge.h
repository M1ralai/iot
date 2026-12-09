#pragma once
#include <stdint.h>
#include "d3_mqtt_codec.h"

typedef void (*D3CommandCallback)(const RfFrame& cmd_frame);

class D3MqttBridge {
 public:
  bool begin(D3CommandCallback on_command);
  void loop();

  bool isConnected();
  bool publishUplink(const RfFrame& frame, bool historical,
                     uint32_t queue_age_ms, bool has_rssi, int8_t rssi_dbm);

  GatewayIds ids() const { return gw_; }

 private:
  uint64_t nextMessageId();
  bool connectWifi();
  bool connectMqtt();
  void handleIncomingMqtt(int message_size);

  static constexpr const char* TOPIC_STATUS    = "irrigation/v1/gw-01/status";
  static constexpr const char* TOPIC_TELEMETRY = "irrigation/v1/gw-01/telemetry";
  static constexpr const char* TOPIC_ACKS      = "irrigation/v1/gw-01/acks";
  static constexpr const char* TOPIC_COMMANDS  = "irrigation/v1/gw-01/commands/node-01";

  GatewayIds        gw_;
  D3CommandCallback on_command_         = nullptr;
  uint32_t          cmd_seq_            = 0;
  uint32_t          last_reconnect_ms_  = 0;
  bool              was_connected_      = false;
};