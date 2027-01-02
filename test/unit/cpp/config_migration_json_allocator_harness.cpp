#include <ArduinoJson.h>
#include <algorithm>
#include <cstdlib>
#include <iostream>
#include <string>
#include <unordered_map>
#include "systems/ConfigMigrationJsonDocument.h"
#include "systems/ConfigMigrationSensorAction.h"

static size_t liveBytes = 0;
static size_t initialBytes = 39080;
static size_t largestLimit = 27636;
static bool wrongCapabilities = false;
static std::unordered_map<void*, size_t> allocations;
static size_t availableBytes() { return initialBytes - liveBytes; }
static bool validCapabilities(uint32_t caps) {
    if (caps == 3) return true;
    wrongCapabilities = true;
    return false;
}
size_t heap_caps_get_free_size(uint32_t caps) { return validCapabilities(caps) ? availableBytes() : 0; }
size_t heap_caps_get_largest_free_block(uint32_t caps) {
    return validCapabilities(caps) ? std::min(availableBytes(), largestLimit) : 0;
}
void* heap_caps_malloc(size_t bytes, uint32_t caps) {
    if (!validCapabilities(caps)) return nullptr;
    void* pointer = std::malloc(bytes);
    if (pointer) {
        allocations[pointer] = bytes;
        liveBytes += bytes;
    }
    return pointer;
}
void* heap_caps_realloc(void* pointer, size_t bytes, uint32_t caps) {
    if (!pointer) return heap_caps_malloc(bytes, caps);
    if (!validCapabilities(caps)) return nullptr;
    const size_t previous = allocations.at(pointer);
    void* replacement = std::realloc(pointer, bytes);
    if (replacement) {
        allocations.erase(pointer);
        allocations[replacement] = bytes;
        liveBytes += bytes - previous;
    }
    return replacement;
}
void heap_caps_free(void* pointer) {
    if (!pointer) return;
    liveBytes -= allocations.at(pointer);
    allocations.erase(pointer);
    std::free(pointer);
}

int main() {
    using FastBee::ConfigMigration::MigrationJsonDocument;
    std::string json = "{\"modbusRtu\":{\"enabled\":false}";
    json += std::string(2601 - json.size() - 1, ' ');
    json += "}";
    if (json.size() != 2601 || initialBytes >= json.size() * 4 + 32768) {
        std::cerr << "fixture does not reproduce the legacy estimate";
        return 1;
    }
    {
        MigrationJsonDocument document;
        auto error = deserializeJson(document, json);
        if (error || document["modbusRtu"]["enabled"] != false || availableBytes() < 32768 || wrongCapabilities) {
            std::cerr << "actual internal-RAM parse rejected or wrong capabilities: " << error.c_str();
            return 1;
        }
    }
    if (liveBytes != 0) {
        std::cerr << "JSON allocation leaked";
        return 1;
    }
    initialBytes = 36500;
    largestLimit = 27636;
    {
        MigrationJsonDocument document;
        const std::string peripherals = R"json({"peripherals":[{"enabled":true,"id":"dht11_1","name":"dht11_1","params":{"sensorType":0,"sampleInterval":10000},"pins":[10],"type":44},{"enabled":false,"id":"led_1","name":"led_1","params":{},"pins":[8],"type":12},{"enabled":true,"id":"oled","name":"oled","params":{"height":40,"interface":2,"width":72},"pins":[5,6],"type":36}]})json";
        auto error = deserializeJson(document, peripherals);
        if (error || availableBytes() < 32768) {
            std::cerr << "peripheral candidate does not retain the runtime reserve: free=" << availableBytes();
            return 1;
        }
    }
    initialBytes = 20000;
    largestLimit = 20000;
    {
        MigrationJsonDocument document;
        if (deserializeJson(document, json) != DeserializationError::NoMemory) {
            std::cerr << "low-memory parse did not fail closed";
            return 1;
        }
    }
    initialBytes = 39080;
    largestLimit = 27636;
    {
        MigrationJsonDocument document;
        std::string oversized = "{\"value\":\"" + std::string(12000, 'x') + "\"}";
        if (deserializeJson(document, oversized) != DeserializationError::NoMemory) {
            std::cerr << "oversized allocation did not fail closed";
            return 1;
        }
    }
    largestLimit = 64;
    {
        MigrationJsonDocument document;
        if (deserializeJson(document, json) != DeserializationError::NoMemory) {
            std::cerr << "largest-block limit did not fail closed";
            return 1;
        }
    }
    if (liveBytes != 0 || wrongCapabilities) {
        std::cerr << "failure path allocation leaked or non-internal allocation";
        return 1;
    }
    initialBytes = 20000;
    largestLimit = 64;
    using FastBee::ConfigMigration::MigrationSensorActionFields;
    const std::string sensorJson = R"json({"periphId":"dht11_1","sensorCategory":"dht11","scaleFactor":1,"offset":0,"decimalPlaces":1,"sensorLabel":"temperature","unit":"°C","dataField":"temperature"})json";
    {
        MigrationSensorActionFields document;
        if (!FastBee::ConfigMigration::parseMigrationSensorAction(
                sensorJson.data(), sensorJson.size(), document) ||
            std::string(document.sensorCategory) != "dht11" || std::string(document.unit) != "°C" ||
            std::string(document.dataField) != "temperature" || document.channelField[0] || liveBytes != 0) {
            std::cerr << "bounded sensor projection used heap or lost fields";
            return 1;
        }
    }
    const std::string escapedJson = R"json({"unit":"\u00B0C","dataField":"first","dataField":"humidity","nested":{"x":[true,false,null,-0.25e+2]}})json";
    {
        MigrationSensorActionFields document;
        if (!FastBee::ConfigMigration::parseMigrationSensorAction(
                escapedJson.data(), escapedJson.size(), document) ||
            std::string(document.unit) != "°C" || std::string(document.dataField) != "humidity") {
            std::cerr << "bounded projection mishandled escapes or duplicate fields";
            return 1;
        }
    }
    const std::string withIgnoredText = "{\"ignored\":\"" + std::string(700, 'x') +
        "\",\"sensorCategory\":\"dht11\",\"dataField\":\"humidity\"}";
    {
        MigrationSensorActionFields document;
        if (!FastBee::ConfigMigration::parseMigrationSensorAction(
                withIgnoredText.data(), withIgnoredText.size(), document) ||
            std::string(document.dataField) != "humidity" || liveBytes != 0) {
            std::cerr << "bounded projection did not skip unselected input";
            return 1;
        }
    }
    for (const char* malformed : {"{\"unit\":\"%\"", "{\"unit\":1,}",
             "{\"unit\":\"\\u00B0\"} trailing", "{\"unit\":\"unterminated}",
             "{\"unit\":\"\\uD800\"}", "{\"unit\":\"\\u0000\"}", "{\"scaleFactor\":01}"}) {
        MigrationSensorActionFields document;
        if (FastBee::ConfigMigration::parseMigrationSensorAction(
                malformed, std::char_traits<char>::length(malformed), document)) {
            std::cerr << "malformed sensor action was accepted";
            return 1;
        }
    }
    const std::string oversized = "{\"unit\":\"" + std::string(600, 'x') + "\"}";
    {
        MigrationSensorActionFields document;
        if (FastBee::ConfigMigration::parseMigrationSensorAction(
                oversized.data(), oversized.size(), document)) {
            std::cerr << "oversized selected field did not fail closed";
            return 1;
        }
    }
    const std::string tooLong = "{\"ignored\":\"" + std::string(1100, 'x') + "\"}";
    {
        MigrationSensorActionFields document;
        if (FastBee::ConfigMigration::parseMigrationSensorAction(
                tooLong.data(), tooLong.size(), document)) {
            std::cerr << "oversized action was accepted";
            return 1;
        }
    }
    if (liveBytes != 0 || wrongCapabilities) {
        std::cerr << "bounded sensor projection allocated non-internal memory";
        return 1;
    }
    std::cout << "actual internal-RAM budget, fragmentation and lifecycle paths passed";
    return 0;
}
