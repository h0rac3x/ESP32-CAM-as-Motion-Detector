#include "connectivity.h"

#include <WiFi.h>
#include <WebServer.h>
#include <Preferences.h>
#include <WiFiClientSecure.h>
#include <HTTPClient.h>
#include <ArduinoJson.h>


// task param FreeRTOS Core 0
static const size_t WIFI_TASK_STACK = 6144; 
static const UBaseType_t WIFI_TASK_PRIO = 1;
static const BaseType_t WIFI_CORE = 0;

// AP credentials for initial setup
static const char *AP_SSID = "ESP32CAM-AS-MOTION-DETECTOR";
static const char *AP_PASS = "12345678";

//value max len of the message of the alert
static const size_t MSG_MAX_LEN = 128;

// time interval to fetch a possible new command.
static const uint32_t POLL_INTERVAL_MS = 5000;
//max size of the message recived by telegram API. this avoids working with possible huge messages that could cause a crash.
static const size_t MAX_RX_BYTES = 1500;
//max time to wait for a response from telegram API.
static const uint32_t STREAM_READ_TIMEOUT_MS = 3000;
// buffer to store the http response. static allocation to avoid memory fragmentation and possible crashes.
static char rx_buf[MAX_RX_BYTES + 1];

//state of the polling of the fetch of new commands.
static uint32_t last_poll_ms = 0;
//necessary to get the newest command only one time.
static long next_update_id = 0;
//flag to ingnore the commands sent before tha board was powered on.
static bool offset_initialized = false;
static bool first_alignment_done = false;

// value for cooldown in ms
static const uint32_t COOLDOWN_MS = 8000;

//to set the status of the sensor
static volatile bool sensor_ok = true;

static WebServer server(80);
static Preferences prefs;
static QueueHandle_t alert_queue = nullptr;

static String ssid;
static String pass;

//data for the telegram bot
static String tg_token;
static String tg_chat_id;

// shared flags between Core 0 and Core 1: initially the alarm is turned off
static volatile bool alarm_armed = false;
static volatile uint32_t cooldown_until_ms = 0;
static bool ap_disabled = false;

void connectivity_set_sensor_ok(bool ok) {
  sensor_ok = ok;
}

bool connectivity_is_sensor_ok() {
  return sensor_ok;
}

void print_memory_info(){
  Serial.printf("[MEM] Free internal: %u B | Largest block: %u B | Min ever free: %u B\n",
              heap_caps_get_free_size(MALLOC_CAP_INTERNAL | MALLOC_CAP_8BIT),
              heap_caps_get_largest_free_block(MALLOC_CAP_INTERNAL | MALLOC_CAP_8BIT),
              heap_caps_get_minimum_free_size(MALLOC_CAP_INTERNAL | MALLOC_CAP_8BIT));
}

// prefs lets store data in non volatile memory so they are saved if the device is restarted
static void load_prefs() {
  prefs.begin("camcfg", true);
  ssid = prefs.getString("ssid", "");
  pass = prefs.getString("pass", "");
  tg_token = prefs.getString("tg_token", "");
  tg_chat_id = prefs.getString("tg_chat_id", "");
  prefs.end();
}

static void save_prefs() {
  prefs.begin("camcfg", false);
  prefs.putString("ssid", ssid);
  prefs.putString("pass", pass);
  prefs.putString("tg_token", tg_token);
  prefs.putString("tg_chat_id", tg_chat_id);
  prefs.end();
}

void handle_root() {
  String page =
    "<!DOCTYPE html><html><head><meta name='viewport' content='width=device-width,initial-scale=1'>"
    "<title>Config ESP32-CAM as Motion Detector</title></head><body>"
    "<h3>Wi-Fi and bot configuration</h3>"
    "<form action='/save' method='POST'>"
    "SSID rete:<br><input type='text' name='ssid' value='" + ssid + "'><br><br>"
    "Password:<br><input type='password' name='pass' value='" + pass + "'><br><br>"
    "Bot Token:<br><input name='tg_token' value='" + tg_token + "'><br>"
    "Chat ID:<br><input name='tg_chat_id' value='" + tg_chat_id + "'><br><br>"
    "<button type='submit'>Save and connect</button>"
    "</form></body></html>";

  server.send(200, "text/html", page);
}

static void handle_save() {
  ssid = server.arg("ssid");
  pass = server.arg("pass");
  tg_token = server.arg("tg_token");
  tg_chat_id = server.arg("tg_chat_id");
  save_prefs();

  ap_disabled = false;
  WiFi.mode(WIFI_AP_STA);
  WiFi.softAP(AP_SSID, AP_PASS);
  WiFi.disconnect();
  if (ssid.length() > 0) {
    WiFi.begin(ssid.c_str(), pass.c_str());
  }

  server.send(200, "text/html", "<p>Saved. Connecting...</p>");}

static void send_telegram_now(const char *msg) {
  if (WiFi.status() != WL_CONNECTED || tg_token.length() == 0 || tg_chat_id.length() == 0) {
    Serial.println("[TG] Error: one of Wi-Fi, Token or Chat ID is misssing. Cannot send message.");
    return;
  }

  String encoded(msg);
  encoded.replace(" ", "%20");// URL encode spaces

  WiFiClientSecure client;
  client.setInsecure(); //traffic is encrypted but we dont verify the telegram certificate.
                        // not ideal for top security standards, but the hardware is very limited.
  client.setTimeout(5000);

  HTTPClient https;
  String url = "https://api.telegram.org/bot" + tg_token + "/sendMessage?chat_id=" + tg_chat_id + "&text=" + encoded;
  
  if (https.begin(client, url)) {
    int code = https.GET();

    if(code <0){
      char tls_err_buf[128] = {0};
      int tls_err = client.lastError(tls_err_buf, sizeof(tls_err_buf));
      Serial.printf("[TG] HTTP err: %d (%s) | TLS err: %d (%s)\n",code,https.errorToString(code).c_str(),tls_err,tls_err_buf);
    }


    https.end();
    Serial.printf("[TG] HTTP RESPONSE: %d\n", code);
  } else {
    Serial.println("[TG] Error connecting to HTTPS.");
  }
}


// build a status message.
static String build_status_message() {
  const char *state_str = connectivity_is_alarm_armed() ? "ARMED" : "DISARMED";
  const char *sensor_str = connectivity_is_sensor_ok() ? "OK" : "NEEDS RESTART";
  const unsigned long uptime_s = millis() / 1000UL;
  const size_t free_int = heap_caps_get_free_size(MALLOC_CAP_INTERNAL);
  const size_t largest_blk = heap_caps_get_largest_free_block(MALLOC_CAP_INTERNAL);

  String msg = "Status: ";
  msg += state_str;
  msg += ", Sensor: ";
  msg += sensor_str;
  msg += ", Uptime: ";
  msg += String(uptime_s);
  msg += "s, DRAM: ";
  msg += String(free_int);
  msg += "B, Max block: ";
  msg += String(largest_blk);
  msg += "B";
  return msg;
}

// if a commande is valid, this function will execute it and send a response to the user
static void handle_telegram_command(const char *raw_text) {
  String cmd(raw_text ? raw_text : "");
  cmd.trim();
  cmd.toLowerCase();

  if (cmd == "/start" || cmd == "start") {
    connectivity_set_alarm_armed(true);
    Serial.println("[TG] /start -> Alarm ARMED.");

    Serial.printf("---\n");
    Serial.printf("---\n");
    Serial.printf("check memoria dopo di http end\n");
    print_memory_info();
    Serial.printf("---\n");
    Serial.printf("---\n");


    send_telegram_now("Alarm is armed");
  } else if (cmd == "/stop" || cmd == "stop") {
    connectivity_set_alarm_armed(false);
    Serial.println("[TG] /stop -> Alarm DISARMED.");
    send_telegram_now("Alarm is disarmed");
  } else if (cmd == "/status" || cmd == "status") {
    Serial.println("[TG] /status -> Sending_status...");
    send_telegram_now(build_status_message().c_str());
  } else {
    Serial.printf("[TG] Message_ignored: '%s'\n", cmd.c_str());
  }
}


//polling nonblocking function to fetch new commands.
//it's a long function but is commented and structured to be easy to read and understand.
static void poll_telegram_commands() {
  //check section

  if (WiFi.status() != WL_CONNECTED || tg_token.length() == 0 || tg_chat_id.length() == 0) {
    return;
  }

  const uint32_t now = millis();
  if (last_poll_ms != 0 && static_cast<int32_t>(now - last_poll_ms) < static_cast<int32_t>(POLL_INTERVAL_MS)) {
    return;
  }
  last_poll_ms = now;

  //building and sending the request

  String url = "https://api.telegram.org/bot" + tg_token + "/getUpdates?timeout=0&limit=1";
  if (!offset_initialized) {
    url += "&offset=-1";
  } else {
    url += "&offset=" + String(next_update_id);
  }

  Serial.printf("check memoria prima di http begin\n");
  print_memory_info();

  WiFiClientSecure client;
  client.setInsecure();
  client.setTimeout(5000);

  int http_code = -1;
  size_t total_read = 0;
  bool too_large = false;

  {
    WiFiClientSecure client;
    client.setInsecure();
    client.setTimeout(5000);

    HTTPClient https;
    if (!https.begin(client, url)) {
      Serial.println("[TG] can't send getUpdates.");
      client.stop();
      return;
    }

    http_code = https.GET();
    if (http_code == HTTP_CODE_OK) {
      NetworkClient *stream = https.getStreamPtr();
      const uint32_t read_start = millis();

      while (https.connected() && (millis() - read_start) < STREAM_READ_TIMEOUT_MS) {
        size_t avail = stream->available();
        if (avail > 0) {
          if (total_read >= MAX_RX_BYTES) {
            too_large = true;
            break;
          }

          size_t to_read = avail;
          if (total_read + to_read > MAX_RX_BYTES) {
            to_read = MAX_RX_BYTES - total_read;
          }

          int n = stream->readBytes(rx_buf + total_read, to_read);
          if (n > 0) {
            total_read += static_cast<size_t>(n);
            if (total_read == MAX_RX_BYTES && stream->available() > 0) {
              too_large = true;
              break;
            }
          }
        } else {
          if (!https.connected()) {
            break;
          }
          vTaskDelay(pdMS_TO_TICKS(5));
        }
      }
      rx_buf[total_read] = '\0';
    }

    // ENDS GET CONNECTION AND STOPS TLS CLIENT BEFORE ANYTHING ELSE
    https.end();
    client.stop();
  }
  
  Serial.printf("check memoria dopo di http end\n");
  print_memory_info();



  // Checks if response is positive
  if (http_code != HTTP_CODE_OK) {
    if (http_code < 0) {
      Serial.printf("[TG] Error calling getUpdates: %d\n", http_code);
    }
    return;
  }

  if (too_large) {
    Serial.printf("[TG] Response getUpdates is too large: ignored the responde.\n",
                  static_cast<unsigned>(MAX_RX_BYTES));
    return;
  }

  if (!offset_initialized) {
    offset_initialized = true;
  }

  if (total_read == 0) {
    return;
  }

  // JSON library is used to parse the response.
// Compared to HTTP/TLS requests it is fast, and for small filtered responses
// it should stay within ~2 KB; heap should remain free enough and
// Core 0 is initialized with a 10 KB stack.
  JsonDocument filter;
  filter["result"][0]["update_id"] = true;
  filter["result"][0]["message"]["chat"]["id"] = true;
  filter["result"][0]["message"]["text"] = true;

  JsonDocument doc;
  DeserializationError err = deserializeJson(doc, rx_buf, DeserializationOption::Filter(filter));
  if (err) {
    Serial.printf("[TG] Error parsing JSON: %s\n", err.c_str());
    return;
  }

  if (doc.overflowed()) {
    Serial.println("[TG] Warning: JsonDocument in overflow.");
  }

  JsonArray results = doc["result"].as<JsonArray>();
  if (results.isNull() || results.size() == 0) {
    return;
  }

  JsonObject item = results[0];
  if (item["update_id"].isNull()) {
    return;
  }

  const long uid = item["update_id"].as<long>();
  next_update_id = uid + 1;

  // Ignore the first message if is not synchronized
  if (!first_alignment_done) {
    first_alignment_done = true;
    Serial.printf("[TG] synchronization done: next_update_id = %ld\n", next_update_id);
    return;
  }

  const long incoming_chat_id = item["message"]["chat"]["id"] | 0L;
  const char *raw_text = item["message"]["text"] | "";

  String expected_chat = tg_chat_id;
  expected_chat.trim();

  if (String(incoming_chat_id) != expected_chat) {
    Serial.printf("[TG] Bad command ignored: %ld\n", incoming_chat_id);
    return;
  }

  handle_telegram_command(raw_text);
}

static void core0_task(void *pvParameters) {
  (void)pvParameters;

  load_prefs();

  WiFi.mode(WIFI_AP_STA);
  WiFi.softAP(AP_SSID, AP_PASS);
  server.on("/", HTTP_GET, handle_root);
  server.on("/save", HTTP_POST, handle_save);
  server.begin();

  if (ssid.length() > 0) {
    WiFi.begin(ssid.c_str(), pass.c_str());
  }

  char msg[MSG_MAX_LEN];
  for (;;) {
    server.handleClient();

    if (!ap_disabled && WiFi.status() == WL_CONNECTED) {
      ap_disabled = true;
      WiFi.softAPdisconnect(true);
      WiFi.mode(WIFI_STA);
      Serial.printf("[WIFI] Connected! IP: %s (AP turned off)\n", WiFi.localIP().toString().c_str());
    }

    //Serial.printf("[[[-check memoria prima del fetch dei comandi-]]]\n");
    //print_memory_info();

    //try to fetch new command.
    poll_telegram_commands();

    
    //Serial.printf("[[[-check memoria dopo il fetch dei comandi-]]]\n");
    

    // check if a message is in the queue to send to telegram
    if (alert_queue && xQueueReceive(alert_queue, &msg, pdMS_TO_TICKS(20)) == pdTRUE) { // run every 20ms
      send_telegram_now(msg);
    }
    

  }
}

void connectivity_init() {
  if (!alert_queue) {
    // max 3 messages, max 128 characters
    alert_queue = xQueueCreate(3, MSG_MAX_LEN);
  }
  xTaskCreatePinnedToCore(core0_task, "Core0Net", 10240, nullptr, 1, nullptr, 0); //10kb of stack is a safe margin for all the services, without too much waste of memory.
}

bool connectivity_is_alarm_armed() {
  return alarm_armed;
}

void connectivity_set_alarm_armed(bool armed) {
  alarm_armed = armed;
}

bool connectivity_is_cooldown_ready() {
  return static_cast<int32_t>(millis() - cooldown_until_ms) >= 0;
}

void connectivity_send_alert(){
  const uint32_t now = millis();
  // Activate instantly the cooldown so it doesn't send multiple alerts for the same event
  cooldown_until_ms = now + COOLDOWN_MS;

  char msg[MSG_MAX_LEN];
  snprintf(msg, sizeof(msg), "Movement detected!");

  if (alert_queue) {
    xQueueSend(alert_queue, &msg, 0); // 0 = don't wait if the queue is full
  }
}

