#include "d3_mqtt_bridge.h"
#include "../secrets.h"
#include <Arduino.h>
#include <ArduinoMqttClient.h>
#include <Preferences.h>
#include <WiFi.h>
#include <esp_system.h>
#include <string.h>

static WiFiClient wifi_client;
static MqttClient mqtt_client(wifi_client);
static Preferences d3_nvs;

static uint64_t randomNonZero64() {
  uint64_t v = (static_cast<uint64_t>(esp_random()) << 32) | static_cast<uint64_t>(esp_random());
  return (v == 0) ? 1ULL : v;
}

uint64_t D3MqttBridge::nextMessageId() { return randomNonZero64(); }

bool D3MqttBridge::begin(D3CommandCallback on_command) {
  on_command_ = on_command;

  if (!d3_nvs.begin("d3_gw", false)) return false;
  uint32_t cnt = d3_nvs.getUInt("boot_cnt", 0) + 1;
  if (d3_nvs.putUInt("boot_cnt", cnt) == 0) return false;

  gw_.boot_id = (static_cast<uint64_t>(cnt) << 32) | static_cast<uint64_t>(esp_random());
  if (gw_.boot_id == 0) gw_.boot_id = 1;
  gw_.session_id = randomNonZero64();

  WiFi.mode(WIFI_STA);
  return connectWifi();
}

bool D3MqttBridge::connectWifi() {
  if (WiFi.status() == WL_CONNECTED) return true;
  Serial.printf("[D3] Wi-Fi baglaniliyor: %s\n", WIFI_SSID);
  WiFi.begin(WIFI_SSID, WIFI_PASSWORD);

  uint32_t start = millis();
  while (WiFi.status() != WL_CONNECTED && (millis() - start) < 15000) {
    delay(250);
    Serial.print(".");
  }
  Serial.println();

  if (WiFi.status() == WL_CONNECTED) {
    Serial.printf("[D3] Wi-Fi OK | IP=%s | Kanal=%d\n",
                  WiFi.localIP().toString().c_str(), WiFi.channel());
    return true;
  }
  Serial.println("[D3] Wi-Fi baglantisi basarisiz!");
  return false;
}

bool D3MqttBridge::connectMqtt() {
  gw_.session_id = randomNonZero64();

  mqtt_client.setId("gw-01");
  mqtt_client.setKeepAliveInterval(SafetyConfig::MQTT_KEEPALIVE_SEC * 1000UL);
  if (MQTT_USER && MQTT_USER[0] != '\0') {
    mqtt_client.setUsernamePassword(MQTT_USER, MQTT_PASSWORD);
  }

  char lwt_buf[512];
  size_t lwt_len = 0;
  if (!d3_encode_status_json(gw_, nextMessageId(), false, lwt_buf, sizeof(lwt_buf), lwt_len)) {
    return false;
  }
  mqtt_client.beginWill(TOPIC_STATUS, lwt_len, true, 1);
  mqtt_client.write(reinterpret_cast<const uint8_t*>(lwt_buf), lwt_len);
  mqtt_client.endWill();

  Serial.printf("[D3] MQTT baglaniliyor: %s:%u\n", MQTT_HOST, MQTT_PORT);
  if (!mqtt_client.connect(MQTT_HOST, MQTT_PORT)) {
    Serial.printf("[D3] MQTT hata kodu: %d\n", mqtt_client.connectError());
    return false;
  }

  char on_buf[512];
  size_t on_len = 0;
  if (d3_encode_status_json(gw_, nextMessageId(), true, on_buf, sizeof(on_buf), on_len)) {
    mqtt_client.beginMessage(TOPIC_STATUS, on_len, true, 1);
    mqtt_client.write(reinterpret_cast<const uint8_t*>(on_buf), on_len);
    mqtt_client.endMessage();
  }

  mqtt_client.subscribe(TOPIC_COMMANDS, 1);

  char sess_h[17];
  rf_u64_to_hex16(gw_.session_id, sess_h);
  Serial.printf("[D3] MQTT BAGLANDI | session_id=%s\n", sess_h);
  was_connected_ = true;
  return true;
}

bool D3MqttBridge::isConnected() {
  return (WiFi.status() == WL_CONNECTED) && mqtt_client.connected();
}

bool D3MqttBridge::publishUplink(const RfFrame& frame, bool historical,
                                 uint32_t queue_age_ms, bool has_rssi, int8_t rssi_dbm) {
  if (!isConnected()) return false;

  const char* topic = (frame.type == FrameType::ACK) ? TOPIC_ACKS : TOPIC_TELEMETRY;
  char buf[1024];
  size_t len = 0;
  if (!d3_encode_uplink_json(gw_, nextMessageId(), frame, historical, queue_age_ms,
                             has_rssi, rssi_dbm, buf, sizeof(buf), len)) {
    return false;
  }

  mqtt_client.beginMessage(topic, len, false, 1);
  mqtt_client.write(reinterpret_cast<const uint8_t*>(buf), len);
  return mqtt_client.endMessage() == 1;
}

void D3MqttBridge::handleIncomingMqtt(int message_size) {
  if (message_size <= 0 || message_size > static_cast<int>(SafetyConfig::MAX_MQTT_PAYLOAD_BYTES)) {
    Serial.printf("[D3] Komut reddedildi (boyut=%d)\n", message_size);
    while (mqtt_client.available()) mqtt_client.read();
    return;
  }

  static char rx_buf[SafetyConfig::MAX_MQTT_PAYLOAD_BYTES + 1];
  int idx = 0;
  while (mqtt_client.available() && idx < message_size) {
    rx_buf[idx++] = static_cast<char>(mqtt_client.read());
  }
  rx_buf[idx] = '\0';

  RfFrame cmd_frame;
  const char* err = nullptr;
  if (!d3_decode_command_json(gw_, ++cmd_seq_, rx_buf, static_cast<size_t>(idx), cmd_frame, err)) {
    Serial.printf("[D3] Gecersiz MQTT komutu reddedildi: %s\n", err);
    return;
  }

  if (on_command_) {
    on_command_(cmd_frame);
  }
}

void D3MqttBridge::loop() {
  uint32_t now = millis();

  if (WiFi.status() != WL_CONNECTED) {
    was_connected_ = false;
    if (now - last_reconnect_ms_ >= 5000) {
      last_reconnect_ms_ = now;
      connectWifi();
    }
    return;
  }

  if (!mqtt_client.connected()) {
    if (was_connected_) {
      Serial.println("[D3] MQTT koptu! (Bekleyen komut kuyrugu temizlenir)");
      was_connected_ = false;
    }
    if (now - last_reconnect_ms_ >= 3000) {
      last_reconnect_ms_ = now;
      connectMqtt();
    }
    return;
  }

  mqtt_client.poll();
  int msg_size = mqtt_client.parseMessage();
  if (msg_size > 0) {
    handleIncomingMqtt(msg_size);
  }
}