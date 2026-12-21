#include <Arduino.h>
#include <WiFi.h>
#include <ArduinoJson.h>
#include <algorithm>
#include <cassert>
#include <cstring>
#include <string>
#include <vector>

static uint32_t fakeNow = 1000;
static uint32_t fakeMillis() { return fakeNow; }
#define millis fakeMillis

class DNSManager {
public:
    String getActualHostname() const { return String("fastbee-test"); }
    String getCustomDomain() const { return String("fastbee-custom"); }
};

class FBNetworkManager {
public:
    enum class WifiProvisioningState : uint8_t { IDLE, CONNECTING, CONNECTED, FAILED };

    bool beginWifiProvisioning(const String& ssid, const String& password, String& error) {
        ++calls;
        lastSsid = ssid;
        lastPassword = password;
        error = rejection;
        if (!rejection.isEmpty()) return false;
        state = WifiProvisioningState::CONNECTING;
        return true;
    }
    WifiProvisioningState getWifiProvisioningState() const { return state; }
    const String& getWifiProvisioningError() const { return failure; }
    DNSManager* getDNSManager() const { return const_cast<DNSManager*>(&dns); }

    int calls = 0;
    String lastSsid;
    String lastPassword;
    String rejection;
    String failure = "auth_failed";
    WifiProvisioningState state = WifiProvisioningState::IDLE;
    DNSManager dns;
};

class File {
public:
    explicit operator bool() const { return valid; }
    int available() { return valid && position < content.size() ? 1 : 0; }
    int read() { return available() ? static_cast<unsigned char>(content[position++]) : -1; }

    bool valid = false;
    size_t position = 0;
    std::string content = "{\"deviceId\":\"device-test\"}";
};

class LittleFSClass {
public:
    File open(const char*, const char*) { File file; file.valid = true; return file; }
};
static LittleFSClass LittleFS;

#define NETWORK_MANAGER_H
#define DNS_MANAGER_H
#define FASTBEE_TEST_MOCK_LITTLEFS_H
#include "../../../src/network/SerialProvisionParser.cpp"
#include "../../../src/network/SerialProvisioningService.cpp"
#undef millis

static std::string frame(const char* requestId, const char* password = "secret") {
    JsonDocument doc;
    doc["fastbee"] = "serial-provision-v1";
    doc["op"] = "wifi.provision";
    doc["requestId"] = requestId;
    doc["ssid"] = "Office";
    doc["password"] = password;
    std::string result;
    serializeJson(doc, result);
    return result;
}

static void clearIo() {
    Serial.clearInput();
    Serial.clearOutputCapture();
}

int main() {
    WiFi.mode(WIFI_AP);
    WiFi.setConnected(false);

    FBNetworkManager manager;
    SerialProvisioningService service;
    assert(service.begin(manager));
    assert(service.acceptsRequests());
    assert(service.beginWhenStaConnected());

    const std::string initialHello = "{\"fastbee\":\"serial-provision-v1\",\"op\":\"hello\",\"requestId\":\"aaaaaaaaaaaaaaaa\"}\n";
    Serial.injectInput(initialHello);
    service.update();
    assert(manager.calls == 0);
    assert(Serial.outputCapture().find("\"state\":\"ready\"") != std::string::npos);
    assert(Serial.outputCapture().find("device-test") != std::string::npos);
    clearIo();

    Serial.injectInput(initialHello);
    service.update();
    assert(manager.calls == 0);
    assert(Serial.outputCapture().find("\"requestId\":\"aaaaaaaaaaaaaaaa\"") != std::string::npos);
    assert(std::count(Serial.outputCapture().begin(), Serial.outputCapture().end(), '\n') == 1);
    clearIo();

    Serial.injectInput("{\"fastbee\":\"serial-provision-v1\",\"op\":\"hello\",\"requestId\":\"cccccccccccccccc\"}\n");
    service.update();
    assert(manager.calls == 0);
    assert(Serial.outputCapture().find("\"state\":\"ready\"") != std::string::npos);
    assert(Serial.outputCapture().find("\"requestId\":\"cccccccccccccccc\"") != std::string::npos);
    clearIo();

    Serial.injectInput("ordinary boot log without a frame\n");
    service.update();
    assert(Serial.outputCapture().empty());

    const std::string request = frame("0123456789abcdef") + "\n";
    const size_t split = request.size() / 2;
    Serial.injectInput(request.substr(0, split));
    service.update();
    assert(manager.calls == 0);
    Serial.injectInput(request.substr(split) + request + frame("1111111111111111", "other-secret") + "\n");
    service.update();
    assert(manager.calls == 1);
    assert(manager.lastSsid == "Office");
    assert(manager.lastPassword == "secret");
    assert(Serial.outputCapture().find("connecting") != std::string::npos);
    assert(Serial.outputCapture().find("secret") == std::string::npos);
    assert(Serial.outputCapture().find("password") == std::string::npos);

    clearIo();
    WiFi.setConnected(true);
    service.update();
    assert(Serial.outputCapture().find("TIMEOUT") == std::string::npos);
    manager.state = FBNetworkManager::WifiProvisioningState::CONNECTED;
    WiFi.mode(WIFI_AP_STA);
    service.update();
    assert(service.lastResultJson().indexOf("connected") >= 0);
    assert(service.lastResultJson().indexOf("device-test") >= 0);
    assert(service.lastResultJson().indexOf("fastbee-test") >= 0);
    assert(!service.acceptsRequests());
    clearIo();
    Serial.injectInput(frame("dddddddddddddddd") + "\n");
    service.update();
    assert(manager.calls == 1);
    assert(Serial.outputCapture().empty());
    clearIo();
    service.stop();

    WiFi.setConnected(false);
    WiFi.mode(WIFI_AP);
    fakeNow = 0xfffffff0UL;
    FBNetworkManager retryManager;
    SerialProvisioningService retryService;
    retryService.begin(retryManager);
    Serial.injectInput(frame("fedcba9876543210") + "\n");
    retryService.update();
    assert(retryManager.calls == 1);
    clearIo();
    retryManager.state = FBNetworkManager::WifiProvisioningState::FAILED;
    retryService.update();
    assert(retryService.lastResultJson().indexOf("auth_failed") >= 0);
    assert(retryService.acceptsRequests());
    clearIo();
    Serial.injectInput(frame("fedcba9876543210") + "\n");
    retryService.update();
    assert(retryManager.calls == 1);
    assert(Serial.outputCapture().find("auth_failed") != std::string::npos);
    clearIo();
    Serial.injectInput(frame("0000000000000001", "next-secret") + "\n");
    fakeNow = 0x20UL;
    retryService.update();
    assert(retryManager.calls == 2);
    assert(Serial.outputCapture().find("next-secret") == std::string::npos);

    fakeNow = 0x20UL + 600001UL;
    retryManager.state = FBNetworkManager::WifiProvisioningState::IDLE;
    retryService.stop();
    retryService.begin(retryManager);
    fakeNow += 600001UL;
    clearIo();
    Serial.injectInput(frame("eeeeeeeeeeeeeeee") + "\n");
    retryService.update();
    assert(!retryService.acceptsRequests());
    assert(retryManager.calls == 2);
    assert(Serial.outputCapture().empty());
    clearIo();

    WiFi.mode(WIFI_STA);
    WiFi.setConnected(true);
    SerialProvisioningService connectedService;
    assert(!connectedService.beginWhenStaConnected());

    WiFi.setConnected(false);
    manager.state = FBNetworkManager::WifiProvisioningState::IDLE;
    clearIo();
    SerialProvisioningService disconnectedStaService;
    disconnectedStaService.begin(manager);
    assert(disconnectedStaService.acceptsRequests());
    Serial.injectInput("{\"fastbee\":\"serial-provision-v1\",\"op\":\"hello\",\"requestId\":\"bbbbbbbbbbbbbbbb\"}\n");
    disconnectedStaService.update();
    assert(Serial.outputCapture().find("\"state\":\"ready\"") != std::string::npos);

    clearIo();
    WiFi.mode(WIFI_AP);
    WiFi.setConnected(false);
    FBNetworkManager oversizedManager;
    SerialProvisioningService oversizedService;
    oversizedService.begin(oversizedManager);
    std::string oversized = frame("0000000000000002");
    oversized.insert(oversized.size() - 1, ",\"padding\":\"" + std::string(600, 'x') + "\"");
    Serial.injectInput(oversized + "\n" + frame("0000000000000003") + "\n");
    for (int i = 0; i < 10; ++i) oversizedService.update();
    assert(oversizedManager.calls == 1);
    assert(Serial.outputCapture().find("FRAME_TOO_LARGE") != std::string::npos);
    assert(Serial.outputCapture().find("secret") == std::string::npos);

    return 0;
}
