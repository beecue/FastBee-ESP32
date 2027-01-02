// Standalone bench sketch for two unconfigured development boards. No production settings.
#include <Arduino.h>
#include <WiFi.h>
#include <esp_wifi.h>
#include <esp_now.h>
#include <esp_random.h>
#include <esp_timer.h>
#include <mbedtls/platform_util.h>
#include "Telemetry.h"

#if !(CONFIG_IDF_TARGET_ESP32 || CONFIG_IDF_TARGET_ESP32S3 || CONFIG_IDF_TARGET_ESP32C3 || CONFIG_IDF_TARGET_ESP32C6)
#error "ESP-NOW bench requires a supported integrated radio"
#endif

using namespace Telemetry;
static uint8_t localMac[6], remoteMac[6];
static bool collector, active;
static uint32_t started, lastPoll;
static bool awaitingFirst = true;
static Receiver receiver;
static portMUX_TYPE mux = portMUX_INITIALIZER_UNLOCKED;
static Frame inbox;
static bool pending;

static void receiveFrame(const esp_now_recv_info_t* info, const uint8_t* bytes, int count) {
    if (!info || !info->src_addr || !info->des_addr || !bytes || count != sizeof(Frame) ||
        memcmp(info->src_addr, remoteMac, 6) || memcmp(info->des_addr, localMac, 6)) return;
    Frame frame;
    memcpy(&frame, bytes, sizeof(frame));
    if (!frame.valid(collector)) return;
    portENTER_CRITICAL(&mux);
    inbox = frame;
    pending = true;
    portEXIT_CRITICAL(&mux);
}

static bool configureLink(const uint8_t* config) {
    if (memcmp(config, "FBP1", 4) || config[4] > 1 || config[5] < 1 || config[5] > 11 ||
        memcmp(config + 6, localMac, 6) || (config[12] & 1) || !memcmp(config + 12, localMac, 6)) return false;
    const uint8_t zero[16]{};
    if (!memcmp(config + 12, zero, 6) || !memcmp(config + 18, zero, 16) ||
        !memcmp(config + 34, zero, 16) || !memcmp(config + 18, config + 34, 16)) return false;
    collector = config[4] == 1;
    memcpy(remoteMac, config + 12, 6);
    if (esp_wifi_set_channel(config[5], WIFI_SECOND_CHAN_NONE) != ESP_OK ||
        esp_now_init() != ESP_OK) return false;
    esp_now_peer_info_t peer{};
    memcpy(peer.peer_addr, remoteMac, 6);
    memcpy(peer.lmk, config + 34, 16);
    peer.channel = config[5];
    peer.ifidx = WIFI_IF_STA;
    peer.encrypt = true;
    const bool ok = esp_now_set_pmk(config + 18) == ESP_OK && esp_now_add_peer(&peer) == ESP_OK &&
                    esp_now_register_recv_cb(receiveFrame) == ESP_OK;
    mbedtls_platform_zeroize(peer.lmk, sizeof(peer.lmk));
    if (!ok) esp_now_deinit();
    return ok;
}

void setup() {
    Serial.begin(115200);
    WiFi.persistent(false);
    if (!WiFi.mode(WIFI_STA) || esp_wifi_get_mac(WIFI_IF_STA, localMac) != ESP_OK) {
        Serial.println("RADIO_ERROR");
        return;
    }
    const uint32_t boot = millis();
    while (millis() - boot < 120000 && !Serial.available()) {
        Serial.printf("FB_READY %02X%02X%02X%02X%02X%02X\n", localMac[0], localMac[1], localMac[2],
                      localMac[3], localMac[4], localMac[5]);
        delay(500);
    }
    uint8_t config[50]{};
    Serial.setTimeout(500);
    active = Serial.available() && Serial.readBytes(config, sizeof(config)) == sizeof(config) && configureLink(config);
    mbedtls_platform_zeroize(config, sizeof(config));
    if (!active) {
        WiFi.mode(WIFI_OFF);
        Serial.println("PAIR_FAILED");
        return;
    }
    started = millis();
    lastPoll = started - Period;
    Serial.println("PAIRED_LOCAL");
}

void loop() {
    if (!active) { delay(100); return; }
    const uint32_t now = millis();
    if (now - started >= 300000 || (Serial.available() && Serial.read() == 'X')) {
        active = false;
        esp_now_unregister_recv_cb();
        const bool closed = esp_now_deinit() == ESP_OK;
        const bool off = WiFi.mode(WIFI_OFF);
        Serial.println(closed && off ? "STOPPED" : "CLEANUP_FAILED");
        return;
    }
    Frame frame;
    portENTER_CRITICAL(&mux);
    const bool received = pending;
    if (received) { frame = inbox; pending = false; }
    portEXIT_CRITICAL(&mux);
    if (collector) {
        if (received && receiver.accept(frame, now)) {
            awaitingFirst = false;
            Serial.printf("UPTIME_S %lu\n", (unsigned long)frame.seconds);
        }
        if (awaitingFirst && now - started >= 3 * Period) {
            awaitingFirst = false;
            Serial.println("NO_REPLY");
        }
        if (receiver.expired(now)) Serial.println("STALE");
        if (now - lastPoll >= Period) {
            lastPoll = receiver.sent = now;
            esp_fill_random(receiver.poll.challenge, sizeof(receiver.poll.challenge));
            receiver.waiting = receiver.poll.valid(false) &&
                esp_now_send(remoteMac, (const uint8_t*)&receiver.poll, sizeof(Frame)) == ESP_OK;
            Serial.println(receiver.waiting ? "POLL_QUEUED" : "SEND_FAILED");
        }
    } else if (received) {
        frame.kind = 1;
        frame.seconds = uint32_t(esp_timer_get_time() / 1000000);
        if (esp_now_send(remoteMac, (const uint8_t*)&frame, sizeof(frame)) != ESP_OK)
            Serial.println("SEND_FAILED");
    }
    delay(10);
}
