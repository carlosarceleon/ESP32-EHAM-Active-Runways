#include "services/knmi_metar_client.h"

#include <Arduino.h>
#include <ArduinoJson.h>
#include <HTTPClient.h>
#include <WiFiClientSecure.h>

#include <cstdio>
#include <cstring>

#include "config.h"
#include "services/clock_service.h"
#include "services/metar_parser.h"

namespace services::metar_client {

namespace {

EhamWeather s_weather{};
bool s_state_changed = false;

bool s_have_attempted_once = false;
unsigned long s_last_attempt_ms = 0;
unsigned long s_jitter_ms = 0;
bool s_jitter_computed = false;

struct HttpResult {
  int code = -1;
  String body;
};

HttpResult httpsGet(const char* url, size_t max_bytes) {
  HttpResult result;

  WiFiClientSecure client;
  client.setInsecure();

  HTTPClient http;
  if (!http.begin(client, url)) {
    Serial.println("metar: http.begin failed");
    return result;
  }
  http.setConnectTimeout(static_cast<int>(config::kHttpConnectTimeoutMs));
  http.setTimeout(config::kHttpTotalTimeoutMs);
  http.addHeader("User-Agent", config::kHttpUserAgent);

  result.code = http.GET();
  if (result.code != HTTP_CODE_OK) {
    Serial.printf("metar: HTTP %d for %s\n", result.code, url);
    http.end();
    return result;
  }

  const int content_length = http.getSize();
  if (content_length > static_cast<int>(max_bytes)) {
    Serial.println("metar: response too large");
    http.end();
    result.code = -1;
    return result;
  }

  result.body = http.getString();
  http.end();

  if (result.body.length() == 0 || result.body.length() > max_bytes) {
    Serial.println("metar: empty or oversized body");
    result.code = -1;
    result.body = "";
  }
  return result;
}

bool parseCasperMeteoBody(const String& body, EhamWeather* out) {
  JsonDocument doc;
  const DeserializationError err = deserializeJson(doc, body.c_str(), body.length());
  if (err) {
    Serial.printf("metar: BAS JSON error: %s\n", err.c_str());
    return false;
  }

  const std::time_t now_utc = services::clock::nowUtc();
  const long long now_ms = static_cast<long long>(now_utc) * 1000LL;
  const char* best_raw = nullptr;
  long long best_start_ms = -1;
  const char* past_raw = nullptr;
  long long past_start_ms = -1;

  for (JsonObject slot : doc.as<JsonArray>()) {
    if (strcmp(slot["station"] | "", "EHAM") != 0) continue;
    const char* raw = slot["raw"].as<const char*>();
    const long long start_ms = slot["t_start"].as<long long>();
    const long long end_ms = slot["t_end"].as<long long>();
    if (raw == nullptr || start_ms <= 0 || end_ms < start_ms) continue;

    if (start_ms <= now_ms && now_ms <= end_ms && start_ms > best_start_ms) {
      best_raw = raw;
      best_start_ms = start_ms;
    } else if (end_ms <= now_ms && now_ms - end_ms <= services::metar::kMaxReportAgeSec * 1000LL &&
               start_ms > past_start_ms) {
      past_raw = raw;
      past_start_ms = start_ms;
    }
  }

  const char* selected_raw = best_raw != nullptr ? best_raw : past_raw;
  return selected_raw != nullptr &&
         services::metar::parseTacLine(selected_raw, now_utc, out) == services::metar::ParseResult::Ok;
}

void refreshOnce() {
  if (s_weather.available) {
    s_weather = EhamWeather{};
    s_state_changed = true;
  }

  char from_ms[24];
  snprintf(from_ms, sizeof(from_ms), "%lld", static_cast<long long>(services::clock::nowUtc()) * 1000LL);
  String url = String(config::kMeteoApiUrl) + from_ms + "&upto=" + from_ms + "&initial=true";
  const HttpResult result = httpsGet(url.c_str(), config::kMeteoMaxBodyBytes);
  if (result.code != HTTP_CODE_OK) return;

  EhamWeather parsed{};
  if (!parseCasperMeteoBody(result.body, &parsed)) {
    Serial.println("metar: BAS response did not yield a usable EHAM report");
    return;
  }

  s_weather = parsed;
  s_state_changed = true;
  Serial.println("metar: weather updated from BAS/Casper");
}

unsigned long jitterMs() {
  if (!s_jitter_computed) {
    const uint64_t chip_id = ESP.getEfuseMac();
    s_jitter_ms = static_cast<unsigned long>(chip_id % config::kMetarJitterRangeMs);
    s_jitter_computed = true;
  }
  return s_jitter_ms;
}

}  // namespace

void metarLoop() {
  if (!services::clock::clockIsValid()) return;

  const unsigned long now_ms = millis();
  const unsigned long interval_ms = config::kMetarFetchIntervalMs + jitterMs();
  const bool due =
      !s_have_attempted_once || static_cast<uint32_t>(now_ms - s_last_attempt_ms) >= interval_ms;
  if (!due) return;

  s_have_attempted_once = true;
  s_last_attempt_ms = now_ms;
  refreshOnce();
}

const EhamWeather& currentWeather() { return s_weather; }

bool consumeWeatherChanged() {
  const bool changed = s_state_changed;
  s_state_changed = false;
  return changed;
}

}  // namespace services::metar_client
