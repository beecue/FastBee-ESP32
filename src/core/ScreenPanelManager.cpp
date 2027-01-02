#include "core/FeatureFlags.h"
#if FASTBEE_ENABLE_AUDIO
#include "core/AudioService.h"
#if FASTBEE_ENABLE_VOICE_CHAT
#include "core/RuntimeFeatureManager.h"
#endif
#endif
#include "network/FixedJsonField.h"
#if FASTBEE_ENABLE_SCREEN_PANEL

#include "core/ScreenPanelManager.h"
#include "core/ScreenPanelMigration.h"
#if FASTBEE_SCREEN_DESKTOP_EDIT
#include "screen/ScreenPhotoConfig.h"
#include "screen/DesktopEditConfig.h"
#endif
#include "utils/CheckedText.h"

#include <LittleFS.h>
#include <algorithm>
#include <cctype>
#include <cmath>
#include <cstring>
#include <cstdlib>
#include <limits>
#include <memory>
#include <new>
#include <time.h>
#if defined(ARDUINO_ARCH_ESP32)
#include <freertos/task.h>
#endif
#include <WiFi.h>
#include <esp_heap_caps.h>
#include <esp_timer.h>
#include "core/FastBeeFramework.h"
#include "network/NetworkManager.h"
#if FASTBEE_ENABLE_OTA
#include "network/OTAManager.h"
#endif

#include "core/AsyncExecTypes.h"
#include "core/MotorControlService.h"
#include "core/PeriphExecManager.h"
#include "core/PeripheralManager.h"
#include "core/SensorConfigEpoch.h"
#include "core/ScreenOutputIdentity.h"
#include "core/PointHistory.h"
#include "systems/LoggerSystem.h"
#include "systems/SystemRebooter.h"
#include "screen/ScreenRuntime.h"
#include "screen/ScreenBacklight.h"
#include "screen/ScreenThemeVocabulary.h"
#if FASTBEE_ENABLE_CAMERA
#include "screen/ScreenCameraSources.h"
#endif
#if FASTBEE_ENABLE_REMOTE_RESOURCES
#include "protocols/RemoteResourceManager.h"
#endif

namespace {

std::vector<ObservationSnapshot> panelObservationSnapshots(JsonArrayConst pages,
    uint8_t activePage, bool activeOnly) {
    // Copy only sources used by this refresh, never the full cache. Source
    // pointers belong to the parsed layout for the duration of this call.
    std::vector<const char*> sources;
    try {
        auto add = [&](const char* source) {
            if (!source || !source[0] || !strncmp(source, "system.", 7) ||
                !strncmp(source, "remote.", 7) || !strncmp(source, "weather.", 8)) return;
            for (const char* existing : sources) if (!strcmp(existing, source)) return;
            sources.push_back(source);
        };
        uint8_t pageIndex = 0;
        size_t cardCount = 0;
        for (JsonObjectConst page : pages) {
            if (pageIndex >= ScreenPanelSnapshot::MAX_PAGES) break;
            const bool visible = !activeOnly || pageIndex == activePage;
            ++pageIndex;
            if (!visible) {
                // Hidden cards still occupy the shared snapshot arena. Skip
                // their sources without giving the active page extra slots.
                cardCount += page["cards"].as<JsonArrayConst>().size();
                if (cardCount >= ScreenPanelSnapshot::MAX_CARDS) break;
                continue;
            }
            for (JsonObjectConst card : page["cards"].as<JsonArrayConst>()) {
                if (cardCount++ >= ScreenPanelSnapshot::MAX_CARDS) break;
                add(card["sourceRef"] | "");
                size_t seriesCount = 0;
                for (JsonVariantConst series : card["sourceRefs"].as<JsonArrayConst>()) {
                    if (seriesCount++ >= 4) break;
                    add(series.as<const char*>());
                }
            }
            if (activeOnly) break;
        }
        if (sources.empty()) return {};
        return PeriphExecManager::getInstance().getObservationSnapshots(sources);
    } catch (const std::bad_alloc&) {
        return {};
    }
}

class PanelLock {
public:
    explicit PanelLock(SemaphoreHandle_t mutex, TickType_t timeout = pdMS_TO_TICKS(100))
        : _mutex(mutex), _locked(mutex && xSemaphoreTake(mutex, timeout) == pdTRUE) {}
    ~PanelLock() { if (_locked) xSemaphoreGive(_mutex); }
    bool locked() const { return _locked; }

private:
    SemaphoreHandle_t _mutex;
    bool _locked;
};

template <size_t N>
void copyText(char (&destination)[N], const char* source) {
    snprintf(destination, N, "%s", source ? source : "");
}

template <size_t N>
void copyText(char (&destination)[N], const String& source) {
    copyText(destination, source.c_str());
}

template <size_t N>
void copyText(std::array<char, N>& destination, const char* source) {
    snprintf(destination.data(), N, "%s", source ? source : "");
}

template <typename Snapshot>
bool fillPanelSystemSource(const String& sourceRef, Snapshot& target) {
    if (!sourceRef.startsWith("system.")) return false;
    if (sourceRef == "system.uptime") {
        snprintf(target.value, sizeof(target.value), "%llu",
                 static_cast<unsigned long long>(esp_timer_get_time() / 1000000));
        if (!target.unit[0]) copyText(target.unit, "s");
    } else if (sourceRef == "system.freeHeap") {
        snprintf(target.value, sizeof(target.value), "%lu", static_cast<unsigned long>(
            heap_caps_get_free_size(MALLOC_CAP_INTERNAL | MALLOC_CAP_8BIT)));
        if (!target.unit[0]) copyText(target.unit, "B");
    } else if (sourceRef == "system.wifiRssi") {
        if (!target.unit[0]) copyText(target.unit, "dBm");
        if (WiFi.status() != WL_CONNECTED) {
            target.value[0] = '\0';
            target.quality = ScreenValueQuality::OFFLINE;
            target.updatedMs = millis();
            return true;
        }
        snprintf(target.value, sizeof(target.value), "%ld", static_cast<long>(WiFi.RSSI()));
    } else if (sourceRef == "system.network") {
        auto* framework = FastBeeFramework::getInstance();
        auto* manager = framework
            ? static_cast<FBNetworkManager*>(framework->getNetworkManager()) : nullptr;
#if FASTBEE_JC_V3_APP
        if (!manager) {
            copyText(target.value, "离线 · 本机模式");
            target.quality = ScreenValueQuality::OFFLINE;
            return true;
        }
#else
        if (!manager) return false;
#endif
        const auto info = manager->getStatusInfo();
        const char* status = "unknown";
        switch (info.status) {
            case NetworkStatus::CONNECTED: status = "connected"; break;
            case NetworkStatus::DISCONNECTED: status = "disconnected"; break;
            case NetworkStatus::CONNECTING: status = "connecting"; break;
            case NetworkStatus::AP_MODE: status = "ap_mode"; break;
            case NetworkStatus::CONNECTION_FAILED: status = "failed"; break;
            default: break;
        }
        copyText(target.value, status);
    } else {
        return false;
    }
    target.quality = ScreenValueQuality::GOOD;
    target.updatedMs = millis();
    return true;
}

const char* panelAsyncExecErrorName(AsyncExecError error) {
    switch (error) {
        case AsyncExecError::NONE: return "none";
        case AsyncExecError::LOW_MEMORY: return "low_memory";
        case AsyncExecError::DEADLINE_EXCEEDED: return "deadline_exceeded";
        case AsyncExecError::ACTION_FAILED: return "action_failed";
        case AsyncExecError::INCOMPLETE_ACTIONS: return "incomplete_actions";
        case AsyncExecError::CANCELLED_BY_SYSTEM: return "cancelled_by_system";
        case AsyncExecError::WORKER_QUEUE_FULL: return "worker_queue_full";
        case AsyncExecError::UART_SOURCE_UNCONFIRMED: return "uart_source_unconfirmed";
        case AsyncExecError::RULE_REVISION_UNCONFIRMED: return "rule_revision_unconfirmed";
    }
    return "unknown";
}

bool panelAsyncExecStatusIsTerminal(AsyncExecStatus status) {
    return status == AsyncExecStatus::COMPLETED ||
           status == AsyncExecStatus::FAILED ||
           status == AsyncExecStatus::CANCELLED ||
           status == AsyncExecStatus::REJECTED ||
           status == AsyncExecStatus::TIMED_OUT;
}

template <size_t N>
bool onlyKeys(JsonObjectConst object, const char* const (&allowed)[N],
              const String& path, String& error) {
    for (JsonPairConst pair : object) {
        bool found = false;
        for (const char* key : allowed) {
            if (strcmp(pair.key().c_str(), key) == 0) {
                found = true;
                break;
            }
        }
        if (!found) {
            error = path + ": unknown field '" + pair.key().c_str() + "'";
            return false;
        }
    }
    return true;
}

bool panelColor565(JsonVariantConst input, uint16_t& result) {
    const JsonString text = input.as<JsonString>();
    if (text.size() != 7 || text.c_str()[0] != '#') return false;
    uint32_t rgb = 0;
    for (size_t i = 1; i < 7; ++i) {
        const char c = text.c_str()[i];
        rgb <<= 4;
        if (c >= '0' && c <= '9') rgb |= c - '0';
        else if (c >= 'a' && c <= 'f') rgb |= c - 'a' + 10;
        else if (c >= 'A' && c <= 'F') rgb |= c - 'A' + 10;
        else return false;
    }
    result = static_cast<uint16_t>(((rgb >> 8) & 0xf800) | ((rgb >> 5) & 0x07e0) | ((rgb >> 3) & 31));
    return true;
}

bool decodePanelPixelArt(JsonVariantConst input, ScreenPanelPixelArt& out) {
    const JsonString text = input.as<JsonString>();
    if (text.size() != 64) return false;
    for (size_t i = 0; i < 16; ++i) {
        uint16_t bits = 0;
        for (size_t j = 0; j < 4; ++j) {
            const char c = text.c_str()[i * 4 + j];
            bits <<= 4;
            if (c >= '0' && c <= '9') bits |= c - '0';
            else if (c >= 'A' && c <= 'F') bits |= c - 'A' + 10;
            else return false;
        }
        out.rows[i] = bits;
        out.visible |= bits != 0;
    }
    return true;
}

bool normalizePanelArt(JsonObjectConst input, JsonObject dest, const String& path, String& error,
                       bool interactive = false) {
    if (input["pixelArt"].isUnbound()) return true;
    ScreenPanelPixelArt art{};
    if (interactive || !decodePanelPixelArt(input["pixelArt"], art)) {
        error = path + (interactive ? ".pixelArt is not allowed on interactive cards" :
                                      ".pixelArt requires 64 uppercase hex digits");
        return false;
    }
    dest["pixelArt"] = input["pixelArt"];
    return true;
}

bool normalizePanelPalette(JsonObjectConst input, JsonObject dest, const String& path, String& error) {
    if (input["palette"].isUnbound()) return true;
    const JsonObjectConst colors = input["palette"].as<JsonObjectConst>();
    if (colors.isNull()) {
        error = path + ".palette must be an object";
        return false;
    }
    const char* const keys[] = {"background", "card", "text", "accent"};
    if (!onlyKeys(colors, keys, path + ".palette", error)) return false;
    for (JsonPairConst pair : colors) {
        uint16_t color;
        if (!panelColor565(pair.value(), color)) {
            error = path + ".palette." + pair.key().c_str() + " must be #RRGGBB";
            return false;
        }
    }
    dest["palette"] = colors;
    return true;
}

bool validIdentifier(const String& value, size_t maxLength = 40) {
    if (value.isEmpty() || value.length() > maxLength) return false;
    for (size_t i = 0; i < value.length(); ++i) {
        const char c = value.charAt(i);
        if (!((c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') ||
              (c >= '0' && c <= '9') || c == '_' || c == '-')) return false;
    }
    return true;
}

bool validReference(const String& value) {
    if (value.isEmpty() || value.length() > 96) return false;
    for (size_t i = 0; i < value.length(); ++i) {
        const char c = value.charAt(i);
        if (!((c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') ||
              (c >= '0' && c <= '9') || c == '_' || c == '-' ||
              c == '.' || c == ':')) return false;
    }
    return true;
}

bool boundedString(JsonVariantConst value, size_t maxLength, bool required,
                   const String& path, String& error) {
    if (value.isNull()) {
        if (!required) return true;
        error = path + " is required";
        return false;
    }
    if (!value.is<const char*>()) {
        error = path + " must be a string";
        return false;
    }
    const char* text = value.as<const char*>();
    if ((required && !text[0]) || strlen(text) > maxLength) {
        error = path + " has an invalid length";
        return false;
    }
    return true;
}

bool oneOf(const String& value, std::initializer_list<const char*> values) {
    for (const char* candidate : values) if (value == candidate) return true;
    return false;
}

bool readBoundedInt(JsonVariantConst value, int minimum, int maximum,
                    int fallback, int& out, const String& path, String& error) {
    if (value.isNull()) {
        out = fallback;
        return true;
    }
    if (!value.is<int>()) {
        error = path + " must be an integer";
        return false;
    }
    out = value.as<int>();
    if (out < minimum || out > maximum) {
        error = path + " is out of range";
        return false;
    }
    return true;
}

bool rectsOverlap(const ScreenPanelRect& a, const ScreenPanelRect& b) {
    return a.x < b.x + b.w && b.x < a.x + a.w &&
           a.y < b.y + b.h && b.y < a.y + a.h;
}

bool parseKind(const String& value, ScreenCardKind& out) {
    if (value == "data") out = ScreenCardKind::DATA;
    else if (value == "chart") out = ScreenCardKind::CHART;
    else if (value == "control") out = ScreenCardKind::CONTROL;
    else if (value == "system") out = ScreenCardKind::SYSTEM;
    else if (value == "clock") out = ScreenCardKind::CLOCK;
    else if (value == "weather") out = ScreenCardKind::WEATHER;
    else if (value == "page-link") out = ScreenCardKind::PAGE_LINK;
    else return false;
    return true;
}

bool parseVisual(const String& value, ScreenVisualType& out) {
    if (value == "value") out = ScreenVisualType::VALUE;
    else if (value == "status") out = ScreenVisualType::STATUS;
    else if (value == "gauge") out = ScreenVisualType::GAUGE;
    else if (value == "bar") out = ScreenVisualType::BAR;
    else if (value == "line") out = ScreenVisualType::LINE;
    else if (value == "weather") out = ScreenVisualType::WEATHER;
    else if (value == "clock") out = ScreenVisualType::CLOCK;
    else if (value == "navigation") out = ScreenVisualType::NAVIGATION;
    else if (value == "switch") out = ScreenVisualType::SWITCH;
    else if (value == "action") out = ScreenVisualType::ACTION;
    else if (value == "number") out = ScreenVisualType::NUMBER_CONTROL;
    else if (value == "motor") out = ScreenVisualType::MOTOR_CONTROL;
    else if (value == "slider") out = ScreenVisualType::SLIDER;
    else if (value == "select") out = ScreenVisualType::SELECT;
    else return false;
    return true;
}

bool visualMatches(ScreenCardKind kind, ScreenVisualType visual) {
    switch (kind) {
        case ScreenCardKind::DATA:
            return visual == ScreenVisualType::VALUE || visual == ScreenVisualType::STATUS ||
                   visual == ScreenVisualType::GAUGE || visual == ScreenVisualType::BAR;
        case ScreenCardKind::CHART:
            return visual == ScreenVisualType::LINE || visual == ScreenVisualType::BAR;
        case ScreenCardKind::CONTROL:
            return visual == ScreenVisualType::SWITCH || visual == ScreenVisualType::ACTION ||
                   visual == ScreenVisualType::NUMBER_CONTROL || visual == ScreenVisualType::MOTOR_CONTROL;
        case ScreenCardKind::SYSTEM:
            return visual == ScreenVisualType::ACTION || visual == ScreenVisualType::STATUS ||
                   visual == ScreenVisualType::VALUE || visual == ScreenVisualType::SLIDER ||
                   visual == ScreenVisualType::SELECT || visual == ScreenVisualType::SWITCH;
        case ScreenCardKind::CLOCK:
            return visual == ScreenVisualType::CLOCK;
        case ScreenCardKind::WEATHER:
            return visual == ScreenVisualType::WEATHER;
        case ScreenCardKind::PAGE_LINK:
            return visual == ScreenVisualType::NAVIGATION;
    }
    return false;
}

const char* qualityName(ScreenValueQuality quality) {
    switch (quality) {
        case ScreenValueQuality::GOOD: return "good";
        case ScreenValueQuality::STALE: return "stale";
        case ScreenValueQuality::OFFLINE: return "offline";
        case ScreenValueQuality::ERROR: return "error";
        default: return "unknown";
    }
}

ScreenValueQuality qualityFromObservation(ObservationQuality quality) {
    switch (quality) {
        case ObservationQuality::GOOD: return ScreenValueQuality::GOOD;
        case ObservationQuality::STALE: return ScreenValueQuality::STALE;
        case ObservationQuality::OFFLINE: return ScreenValueQuality::OFFLINE;
        case ObservationQuality::ERROR: return ScreenValueQuality::ERROR;
        default: return ScreenValueQuality::UNKNOWN;
    }
}

ScreenValueQuality qualityFromText(const String& quality) {
    if (quality == "good") return ScreenValueQuality::GOOD;
    if (quality == "stale") return ScreenValueQuality::STALE;
    if (quality == "offline") return ScreenValueQuality::OFFLINE;
    if (quality == "error") return ScreenValueQuality::ERROR;
    return ScreenValueQuality::UNKNOWN;
}

String jsonScalar(JsonVariantConst value) {
    if (value.isNull()) return "";
    if (value.is<const char*>()) return value.as<const char*>();
    if (value.is<bool>()) return value.as<bool>() ? "true" : "false";
    String result;
    serializeJson(value, result);
    return result;
}

bool panelSafeRule(const PeriphExecRule& rule) {
    if (!rule.allowPanelControl || rule.actions.empty()) return false;
    for (const auto& action : rule.actions) {
        switch (static_cast<ExecActionType>(action.actionType)) {
            case ExecActionType::ACTION_HIGH:
            case ExecActionType::ACTION_LOW:
            case ExecActionType::ACTION_BLINK:
            case ExecActionType::ACTION_BREATHE:
            case ExecActionType::ACTION_SET_PWM:
            case ExecActionType::ACTION_SET_DAC:
            case ExecActionType::ACTION_NEOPIXEL_EFFECT:
            case ExecActionType::ACTION_STEPPER_CONTROL:
            case ExecActionType::ACTION_HIGH_INVERTED:
            case ExecActionType::ACTION_LOW_INVERTED:
            case ExecActionType::ACTION_MODBUS_COIL_WRITE:
            case ExecActionType::ACTION_MODBUS_REG_WRITE:
            case ExecActionType::ACTION_SENSOR_READ:
            case ExecActionType::ACTION_DISPLAY_NUMBER:
            case ExecActionType::ACTION_DISPLAY_TEXT:
            case ExecActionType::ACTION_DISPLAY_CLEAR:
            case ExecActionType::ACTION_OLED_DISPLAY:
            case ExecActionType::ACTION_GPIO_TOGGLE:
            case ExecActionType::ACTION_REMOTE_CHANNEL:
            case ExecActionType::ACTION_REMOTE_READ:
                break;
            default:
                return false;
        }
    }
    return true;
}

enum class PanelRuleInputKind : uint8_t { TRIGGER, BOOLEAN, NUMBER, UNSUPPORTED };

struct PanelNumericConstraints {
    double minimum = -std::numeric_limits<double>::max();
    double maximum = std::numeric_limits<double>::max();
    bool integerOnly = false;
    bool bounded = false;
};

bool canonicalPanelNumber(const String& text, double& value,
                          uint8_t* fractionalDigits = nullptr) {
    if (text.isEmpty() || text.length() > 24 || text.charAt(0) == '+') return false;
    size_t index = text.charAt(0) == '-' ? 1U : 0U;
    if (index >= text.length()) return false;
    const size_t integerStart = index;
    while (index < text.length() && isdigit(static_cast<unsigned char>(text.charAt(index)))) {
        ++index;
    }
    if (index == integerStart) return false;
    if (index - integerStart > 1U && text.charAt(integerStart) == '0') return false;
    uint8_t decimals = 0;
    if (index < text.length() && text.charAt(index) == '.') {
        ++index;
        const size_t fractionStart = index;
        while (index < text.length() && isdigit(static_cast<unsigned char>(text.charAt(index)))) {
            ++index;
        }
        if (index == fractionStart || index - fractionStart > 6U) return false;
        decimals = static_cast<uint8_t>(index - fractionStart);
    }
    if (index != text.length()) return false;
    char* end = nullptr;
    value = strtod(text.c_str(), &end);
    if (end == text.c_str() || *end || !std::isfinite(value)) return false;
    if (fractionalDigits) *fractionalDigits = decimals;
    return true;
}

bool readFinitePanelNumber(JsonVariantConst value, double& out,
                           const String& path, String& error) {
    if (!value.is<double>()) {
        error = path + " must be numeric";
        return false;
    }
    out = value.as<double>();
    String encoded;
    serializeJson(value, encoded);
    if (!std::isfinite(out) || encoded.length() > 24) {
        error = path + " is not a bounded finite number";
        return false;
    }
    return true;
}

bool panelNumberAligned(double value, double origin, double step) {
    if (!std::isfinite(value) || !std::isfinite(origin) ||
        !std::isfinite(step) || step <= 0.0) return false;
    const double positions = (value - origin) / step;
    if (!std::isfinite(positions)) return false;
    const double nearest = std::round(positions);
    const double tolerance = 1e-7 * std::max(1.0, std::fabs(positions));
    return std::fabs(positions - nearest) <= tolerance;
}

bool panelNumberFitsPrecision(double value, uint8_t precision) {
    const double scale = std::pow(10.0, precision);
    if (!std::isfinite(value) || !std::isfinite(scale) ||
        !std::isfinite(value * scale)) return false;
    const double scaled = value * scale;
    return std::fabs(scaled - std::round(scaled)) <=
           1e-7 * std::max(1.0, std::fabs(scaled));
}

bool fixedModbusAddressTemplate(const String& value) {
    const int separator = value.indexOf(':');
    if (separator <= 0 || value.substring(separator + 1) != "$value") return false;
    const String address = value.substring(0, separator);
    if (address.length() > 5) return false;
    for (size_t i = 0; i < address.length(); ++i) {
        if (!isdigit(static_cast<unsigned char>(address.charAt(i)))) return false;
    }
    return address.toInt() >= 0 && address.toInt() <= 65535;
}

bool numericActionConstraints(const ExecAction& action,
                              JsonArrayConst remoteControls,
                              PanelNumericConstraints& constraints) {
    const auto type = static_cast<ExecActionType>(action.actionType);
    const bool directTemplate = action.actionValue.isEmpty() ||
                                action.actionValue == "$value";
    double minimum = -std::numeric_limits<double>::max();
    double maximum = std::numeric_limits<double>::max();
    bool integerOnly = false;
    bool bounded = true;
    switch (type) {
        case ExecActionType::ACTION_BLINK:
        case ExecActionType::ACTION_BREATHE:
            if (!directTemplate) return false;
            minimum = 50.0;
            maximum = 60000.0;
            integerOnly = true;
            break;
        case ExecActionType::ACTION_SET_PWM:
            if (!directTemplate) return false;
            minimum = 0.0;
            maximum = 65535.0;
            integerOnly = true;
            break;
        case ExecActionType::ACTION_SET_DAC:
            if (!directTemplate) return false;
            minimum = 0.0;
            maximum = 255.0;
            integerOnly = true;
            break;
        case ExecActionType::ACTION_MODBUS_REG_WRITE:
            if (!directTemplate && !fixedModbusAddressTemplate(action.actionValue)) return false;
            minimum = 0.0;
            maximum = 65535.0;
            integerOnly = true;
            break;
        case ExecActionType::ACTION_DISPLAY_NUMBER:
            if (!directTemplate) return false;
            bounded = false;
            break;
        case ExecActionType::ACTION_REMOTE_CHANNEL: {
            if (!directTemplate) return false;
            const String ref = action.targetPeriphId.startsWith("remote.")
                ? action.targetPeriphId : String("remote.") + action.targetPeriphId;
            bool writableNumber = false;
            for (JsonObjectConst control : remoteControls) {
                if (String(control["controlRef"] | "") == ref &&
                    String(control["type"] | "") == "number" &&
                    (control["writable"] | false)) {
                    writableNumber = true;
                    break;
                }
            }
            if (!writableNumber) return false;
            bounded = false;
            break;
        }
        default:
            return false;
    }
    if (bounded) {
        constraints.minimum = std::max(constraints.minimum, minimum);
        constraints.maximum = std::min(constraints.maximum, maximum);
        constraints.bounded = true;
    }
    constraints.integerOnly = constraints.integerOnly || integerOnly;
    return constraints.minimum <= constraints.maximum;
}

PanelRuleInputKind panelRuleInputKind(const PeriphExecRule& rule,
                                     JsonArrayConst remoteControls,
                                     PanelNumericConstraints* numeric = nullptr) {
    PanelRuleInputKind resolved = PanelRuleInputKind::TRIGGER;
    PanelNumericConstraints constraints;
    for (const auto& action : rule.actions) {
        if (!action.useReceivedValue) continue;
        PanelRuleInputKind actionKind = PanelRuleInputKind::UNSUPPORTED;
        if (action.actionType == static_cast<uint8_t>(ExecActionType::ACTION_REMOTE_CHANNEL)) {
            const String ref = action.targetPeriphId.startsWith("remote.")
                ? action.targetPeriphId : String("remote.") + action.targetPeriphId;
            for (JsonObjectConst control : remoteControls) {
                if (String(control["controlRef"] | "") != ref) continue;
                const String type = control["type"] | "";
                if (type == "switch") {
                    actionKind = PanelRuleInputKind::BOOLEAN;
                } else if (type == "number" &&
                           numericActionConstraints(action, remoteControls, constraints)) {
                    actionKind = PanelRuleInputKind::NUMBER;
                }
                break;
            }
        } else if (numericActionConstraints(action, remoteControls, constraints)) {
            actionKind = PanelRuleInputKind::NUMBER;
        }
        if (actionKind == PanelRuleInputKind::UNSUPPORTED ||
            (resolved != PanelRuleInputKind::TRIGGER && resolved != actionKind)) {
            return PanelRuleInputKind::UNSUPPORTED;
        }
        resolved = actionKind;
    }
    if (numeric && resolved == PanelRuleInputKind::NUMBER) *numeric = constraints;
    return resolved;
}

PanelRuleInputKind resolvePanelRuleInputKind(const PeriphExecRule& rule,
                                             PanelNumericConstraints* numeric = nullptr) {
    JsonDocument choices;
#if FASTBEE_ENABLE_REMOTE_RESOURCES
    bool receivesValue = false;
    for (const auto& action : rule.actions) receivesValue |= action.useReceivedValue;
    if (receivesValue) {
        FastBee::RemoteResourceManager::instance().appendChoices(
            choices["sources"].to<JsonArray>(), choices["controls"].to<JsonArray>());
    }
#endif
    return panelRuleInputKind(rule, choices["controls"].as<JsonArrayConst>(), numeric);
}

bool validatePanelControlInput(PanelRuleInputKind inputKind, const String& visual,
                               String& error) {
    if (inputKind == PanelRuleInputKind::UNSUPPORTED) {
        error = "Panel input is not supported; configure a fixed-value execution rule";
        return false;
    }
    if ((inputKind == PanelRuleInputKind::BOOLEAN && visual != "switch") ||
        (inputKind == PanelRuleInputKind::NUMBER && visual != "number") ||
        (inputKind == PanelRuleInputKind::TRIGGER && visual != "action")) {
        error = "Panel control type does not match the rule input; re-save the binding";
        return false;
    }
    return true;
}

bool knownSystemSource(const String& sourceRef) {
#if FASTBEE_ENABLE_CAMERA
    if (FastBee::Screen::CameraSources::find(sourceRef.c_str())) return FastBee::Camera::compiledSlot() != nullptr;
#endif
    return sourceRef == "system.uptime" || sourceRef == "system.freeHeap" ||
           sourceRef == "system.wifiRssi" || sourceRef == "system.network";
}

bool knownLocalSource(const String& sourceRef) {
    ObservationSnapshot observation;
    if (PeriphExecManager::getInstance().getObservation(sourceRef, observation)) {
        return observation.bindingValid;
    }
    const auto rules = PeriphExecManager::getInstance().getAllRules();
    for (const auto& rule : rules) {
        for (const auto& action : rule.actions) {
            if (action.actionType == static_cast<uint8_t>(ExecActionType::ACTION_SENSOR_READ) &&
                (sourceRef == action.targetPeriphId ||
                 sourceRef.startsWith(action.targetPeriphId + "_"))) return true;
            // Modbus mappings register their exact references in the shared
            // observation cache. A poll rule does not authorize arbitrary
            // modbus.* names or references removed during reconfiguration.
        }
    }
    return false;
}

// Resolve only cached/configured metadata. Saving a chart never samples a bus.
bool panelNumericSourceUnit(const String& sourceRef, String& unit) {
#if FASTBEE_ENABLE_CAMERA
    if (const auto* camera = FastBee::Screen::CameraSources::find(sourceRef.c_str())) {
        if (!camera->unit || !FastBee::Camera::compiledSlot()) return false;
        unit = camera->unit;
        return true;
    }
#endif
    if (sourceRef == "system.uptime") { unit = "s"; return true; }
    if (sourceRef == "system.freeHeap") { unit = "B"; return true; }
    if (sourceRef == "system.wifiRssi") { unit = "dBm"; return true; }
    ObservationSnapshot observation;
    if (PeriphExecManager::getInstance().getObservation(sourceRef, observation) &&
        observation.bindingValid && observation.valueType == "number") {
        unit = observation.unit;
        return true;
    }
#if FASTBEE_ENABLE_REMOTE_RESOURCES
    JsonDocument choices;
    JsonArray sources = choices["sources"].to<JsonArray>();
    FastBee::RemoteResourceManager::instance().appendChoices(
        sources, choices["controls"].to<JsonArray>());
    for (JsonObjectConst source : sources) {
        if (String(source["sourceRef"] | "") == sourceRef &&
            String(source["type"] | "") == "number") {
            unit = String(source["unit"] | "");
            return true;
        }
    }
#endif
    return false;
}

void appendPanelClock(JsonObject clock) {
    const time_t now = time(nullptr);
    struct tm local {};
    bool valid = now >= 1609459200;
    if (valid) {
#if defined(_WIN32)
        valid = localtime_s(&local, &now) == 0;
#else
        valid = localtime_r(&now, &local) != nullptr;
#endif
    }
    // A valid device wall clock may come from NTP or another existing time
    // source. Do not claim a fresh NTP exchange or substitute browser time.
    FastBee::setFixedJsonField(clock, "valid", valid);
    FastBee::setFixedJsonField(clock, "quality", valid ? "good" : "unknown");
    if (!valid) return;
    char timeText[8];
    char dateText[16];
    strftime(timeText, sizeof(timeText), "%H:%M", &local);
    strftime(dateText, sizeof(dateText), "%Y-%m-%d", &local);
    FastBee::setFixedJsonField(clock, "time", JsonString(timeText));
    FastBee::setFixedJsonField(clock, "date", JsonString(dateText));
}

bool backupPanelBeforeTouchMigration(const String& sourcePath) {
    const String backup = String(ScreenPanelManager::CONFIG_FILE) + ".touch-v1.bak";
    auto validBackup = [&]() {
        File saved = LittleFS.open(backup, FILE_READ);
        if (!saved || saved.size() > ScreenPanelManager::MAX_CONFIG_BYTES) return false;
        JsonDocument doc;
        const bool valid = !deserializeJson(doc, saved) && doc["storageVersion"] == 1 && doc["config"].is<JsonObjectConst>();
        saved.close(); return valid;
    };
    // Never overwrite the original migration backup with a later revision.
    if (LittleFS.exists(backup)) return validBackup();
    const String temporary = backup + ".tmp";
    if (LittleFS.exists(temporary)) LittleFS.remove(temporary);
    File input = LittleFS.open(sourcePath, FILE_READ);
    File output = LittleFS.open(temporary, FILE_WRITE);
    if (!input || !output) { if (input) input.close(); if (output) output.close(); LittleFS.remove(temporary); return false; }
    const size_t expected = input.size(); size_t copied = 0; uint8_t buffer[128];
    while (input.available()) {
        const size_t count = input.read(buffer, sizeof(buffer));
        if (!count || output.write(buffer, count) != count) break;
        copied += count;
    }
    input.close(); output.flush(); output.close();
    if (copied != expected || !LittleFS.rename(temporary, backup)) { LittleFS.remove(temporary); return false; }
    return validBackup();
}

}  // namespace

ScreenPanelManager& ScreenPanelManager::instance() {
    static ScreenPanelManager manager;
    return manager;
}

void ScreenPanelManager::makeDefaultConfig(JsonDocument& out) {
    out.clear();
    out["schemaVersion"] = 1;
    out["displayRef"] = nullptr;
    JsonObject settings = out["settings"].to<JsonObject>();
    settings["brightnessPercent"] = 70;
    settings["idleSleepSeconds"] = 120;
    settings["touchBeepEnabled"] = true;
    settings["controlConfirmIdleSeconds"] = 60;
    settings["homePageId"] = "home";
    settings["themeId"] = "dark";
    settings["background"]["presetId"] = "solid";
    JsonArray bottomNav = settings["bottomNavPageIds"].to<JsonArray>();
#if FASTBEE_JC_P4_DISPLAY || ((FASTBEE_BOARD_OSPTEK_4PRO || FASTBEE_RGB_REQUIRE_BOUNCE) && \
    FASTBEE_ENABLE_SCREEN_UI && FASTBEE_ENABLE_MODBUS && FASTBEE_ENABLE_REMOTE_RESOURCES)
    // Only a missing layout gets this starter canvas. No display, motor,
    // microphone permission or voice session is bound by the template.
#if FASTBEE_JC_P4_DISPLAY
    constexpr int width = 1024, height = 600, initialBrightness = 55;
    settings["homePageId"] = "desk";
    settings["brightnessPercent"] = initialBrightness;
    settings["touchBeepEnabled"] = false;
    settings["allowSystemRestart"] = false;
    JsonObject theme = settings["palette"].to<JsonObject>();
    theme["background"] = "#0A1420";
    theme["card"] = "#17293B";
    theme["accent"] = "#63DBCA";
    theme["text"] = "#F1F8FD";
#else
    constexpr int width = 480, height = 480;
    settings["homePageId"] = "overview";
#endif
    JsonArray pages = out["pages"].to<JsonArray>();
    auto addPage = [&](const char* id, const char* title) {
        bottomNav.add(id);
        JsonObject page = pages.add<JsonObject>();
        page["id"] = id;
        page["title"] = title;
        page["layoutId"] = "mixed-grid";
        page["layoutMode"] = "canvas";
        page["logicalWidth"] = width;
        page["logicalHeight"] = height;
        page["rotation"] = 0;
#if FASTBEE_JC_P4_DISPLAY
        // A single-page export must also be readable on a different theme.
        page["palette"].set(theme);
#endif
        return page["cards"].to<JsonArray>();
    };
    auto addCard = [](JsonArray cards, const char* id, const char* kind, const char* visual,
                      const char* title, int x, int y, int w, int h) {
        JsonObject card = cards.add<JsonObject>();
        card["id"] = id;
        card["kind"] = kind;
        card["visualType"] = visual;
        card["title"] = title;
        card["precision"] = 0;
        card["historyMode"] = "none";
        card["requireConfirmation"] = false;
        JsonObject rect = card["rect"].to<JsonObject>();
        rect["x"] = x;
        rect["y"] = y;
        rect["w"] = w;
        rect["h"] = h;
        return card;
    };
#if FASTBEE_JC_P4_DISPLAY
    // Use only local sources. Keep the two brightness/timeout views bound to
    // the same ScreenRuntime settings and its touch-wake availability checks.
    auto color = [](JsonObject card, const char* background, const char* accent) {
        JsonObject palette = card["palette"].to<JsonObject>();
        palette["card"] = background;
        palette["accent"] = accent;
    };
    auto network = [&](JsonArray page, const char* id, int x, int y, int w, int h) {
        JsonObject card = addCard(page, id, "data", "status", "网络状态", x, y, w, h);
        card["sourceRef"] = "system.network";
        color(card, "#11383D", "#6AE8D3");
    };
    auto displayControls = [&](JsonArray page, const char* lightId, const char* sleepId,
                               int y, int heightPx, int sliderWidth) {
        JsonObject light = addCard(page, lightId, "system", "slider", "屏幕亮度", 16, y, sliderWidth, heightPx);
        light["systemActionId"] = "brightness";
        light["actionValue"] = initialBrightness;
        color(light, "#322B29", "#F6C483");
        JsonObject sleep = addCard(page, sleepId, "system", "action", "立即息屏",
                                   sliderWidth + 32, y, width - sliderWidth - 48, heightPx);
        sleep["systemActionId"] = "sleep";
        color(sleep, "#192D48", "#93BFFF");
    };
    auto signal = [](JsonObject card) {
        card["unit"] = "dBm";
        card["sourceRef"] = "system.wifiRssi";
        card["highAt"] = -60;
        card["highColor"] = "#64E9CE";
    };
    JsonArray desk = addPage("desk", "日常首页");
    color(addCard(desk, "desk-time", "clock", "clock", "本地时间", 16, 16, 536, 352),
          "#12333E", "#64E9CE");
    network(desk, "desk-network", 568, 16, 440, 168);
    JsonObject rssi = addCard(desk, "desk-rssi", "data", "value", "无线信号", 568, 200, 440, 168);
    signal(rssi);
    color(rssi, "#16283B", "#8EBFFF");
    displayControls(desk, "desk-brightness", "desk-sleep", 384, 200, 624);

    JsonArray health = addPage("health", "运行状态");
    JsonObject gauge = addCard(health, "health-signal", "data", "gauge", "信号强度", 16, 16, 352, 336);
    signal(gauge);
    gauge["rangeMin"] = -100;
    gauge["rangeMax"] = -30;
    color(gauge, "#192D48", "#93BFFF");
    JsonObject trend = addCard(health, "health-trend", "chart", "line", "信号趋势", 384, 16, 624, 336);
    trend["unit"] = "dBm";
    trend["sourceRef"] = "system.wifiRssi";
    trend["historyMode"] = "recent10";
    color(trend, "#11383D", "#6AE8D3");
    network(health, "health-network", 16, 368, 320, 216);
    JsonObject up = addCard(health, "health-uptime", "data", "value", "运行时间", 352, 368, 320, 216);
    up["sourceRef"] = "system.uptime";
    up["unit"] = "s";
    up["iconId"] = "clock";
    color(up, "#16283B", "#8EBFFF");
    JsonObject heap = addCard(health, "health-heap", "data", "value", "内部可用内存", 688, 368, 320, 216);
    heap["sourceRef"] = "system.freeHeap";
    heap["unit"] = "B";
    color(heap, "#322B29", "#F6C483");

    JsonArray display = addPage("display", "屏幕设置");
    displayControls(display, "display-brightness", "display-sleep", 16, 272, 600);
    JsonObject timeout = addCard(display, "display-timeout", "system", "select", "自动息屏", 16, 304, 600, 280);
    timeout["systemActionId"] = "sleep-time";
    color(timeout, "#16283B", "#8EBFFF");
    JsonObject awake = addCard(display, "display-awake", "system", "switch", "保持常亮", 632, 304, 376, 280);
    awake["systemActionId"] = "sleep-time";
    awake["iconId"] = "switch";
    color(awake, "#11383D", "#6AE8D3");
#if FASTBEE_JC_V3_APP
    JsonArray media = addPage("media", "相机与声音");
    JsonObject photo = addCard(media, "media-photo", "system", "action", "拍照与监控", 16, 16, 992, 384);
    photo["systemActionId"] = "jc-snapshot";
    color(photo, "#16283B", "#8EBFFF");
    JsonObject mic = addCard(media, "media-voice", "system", "action", "本地录放", 16, 416, 488, 168);
    mic["systemActionId"] = "local-audio";
    color(mic, "#11383D", "#6AE8D3");
    JsonObject volume = addCard(media, "media-volume", "system", "slider", "外放音量", 520, 416, 488, 168);
    volume["systemActionId"] = "volume";
    color(volume, "#322B29", "#F6C483");

    // Use ordinary canvas links so edits survive the same save/load path
    // as a desktop created in the designer. Do not migrate existing layouts.
    settings["homePageId"] = "apps";
    JsonArray apps = addPage("apps", "应用桌面");
    pages[pages.size() - 1]["background"]["presetId"] = "dusk";
#if FASTBEE_ENABLE_AUDIO && FASTBEE_ENABLE_VOICE_CHAT
    JsonArray voice = addPage("voice", "AI 语音");
    addCard(voice, "voice-chat", "system", "action", "AI 语音", 16, 16, 992, 568)["systemActionId"] = "voice-chat";
    constexpr int firstX = 16;
#else
    constexpr int firstX = 112;
#endif
    auto addApp = [&](const char* id, const char* title, const char* icon, const char* target) {
        const int x = firstX + 200 * static_cast<int>(apps.size());
        auto card = addCard(apps, id, "page-link", "navigation", title, x, 216, 192, 168);
        card["iconId"] = icon;
        card["pageId"] = target;
    };
    addApp("app-desk", "日常首页", "app-home", "desk");
    addApp("app-health", "运行状态", "app-line", "health");
    addApp("app-display", "屏幕设置", "app-settings", "display");
    addApp("app-media", "相机与声音", "app-local-audio", "media");
#if FASTBEE_ENABLE_AUDIO && FASTBEE_ENABLE_VOICE_CHAT
    addApp("app-voice", "AI 语音", "app-local-audio", "voice");
#endif
    // Six pages use the existing More menu. The shortcut list is capped at five.
    bottomNav.clear();
    for (const char* id : {"apps", "desk", "health", "display", "media"}) bottomNav.add(id);
#endif
#else
    JsonArray overview = addPage("overview", "首页");
    addCard(overview, "overview-clock", "clock", "clock", "本地时间", 16, 16, 216, 320);
    JsonObject weather = addCard(overview, "overview-weather", "weather", "weather", "天气", 248, 16, 216, 320);
    // Existing weather configurations may predate the default "local" ID.
    // Use only the declared top-level channel, including a disabled one.
    JsonDocument choices;
    JsonArray sources = choices["sources"].to<JsonArray>();
    FastBee::RemoteResourceManager::instance().appendChoices(sources, JsonArray());
    weather["sourceRef"] = "weather.local";
    for (JsonObjectConst source : sources) {
        if (source["type"] != "weather") continue;
        weather["sourceRef"] = source["sourceRef"];
        break;
    }
    weather["precision"] = 1;
    addCard(overview, "overview-network", "data", "status", "网络状态", 16, 352, 216, 112)
        ["sourceRef"] = "system.network";
    JsonObject signal = addCard(overview, "overview-rssi", "data", "value", "无线信号", 248, 352, 216, 112);
    signal["sourceRef"] = "system.wifiRssi";
    signal["unit"] = "dBm";

#if FASTBEE_ENABLE_AUDIO && FASTBEE_ENABLE_VOICE_CHAT
    JsonArray voice = addPage("voice", "语音");
    addCard(voice, "voice-chat", "system", "action", "AI 语音", 8, 8, 464, 464)["systemActionId"] = "voice-chat";
#else
    JsonArray status = addPage("status", "状态");
    JsonObject uptime = addCard(status, "status-uptime", "data", "value", "运行时间", 16, 16, 216, 168);
    uptime["sourceRef"] = "system.uptime";
    uptime["unit"] = "s";
    JsonObject memory = addCard(status, "status-memory", "data", "value", "可用内存", 248, 16, 216, 168);
    memory["sourceRef"] = "system.freeHeap";
    memory["unit"] = "B";
    JsonObject trend = addCard(status, "status-trend", "chart", "line", "信号趋势", 16, 200, 448, 264);
    trend["sourceRef"] = "system.wifiRssi";
    trend["unit"] = "dBm";
    trend["historyMode"] = "recent10";
#endif
    JsonArray motor = addPage("motor", "电机");
    JsonObject control = addCard(motor, "motor-control", "control", "motor", "步进电机", 8, 8, 464, 464);
    control["controlRef"] = "";
    control["requireConfirmation"] = true;
    control["motorSpeed"] = 10;
    control["motorPulse"] = 100;
    control["motorSpeedStep"] = 1;
    control["motorPulseStep"] = 100;

    JsonArray local = addPage("home", "设置");
#if FASTBEE_ENABLE_AUDIO
    addCard(local, "local-audio", "system", "action", "本地录放，不上传", 16, 16, 448, 116)
        ["systemActionId"] = "local-audio";
    constexpr int settingsTop = 244, settingHeight = 96, actionTop = 348;
#if FASTBEE_BOARD_OSPTEK_4PRO
    JsonObject brightness = addCard(local, "brightness", "system", "slider", "画面亮度", 16, 140, 216, 96);
    addCard(local, "volume", "system", "slider", "临时音量", 248, 140, 216, 96)["systemActionId"] = "volume";
#else
    JsonObject brightness = addCard(local, "brightness", "system", "slider", "画面亮度", 16, 140, 448, 96);
#endif
#else
    constexpr int settingsTop = 176, settingHeight = 136, actionTop = 328;
    JsonObject brightness = addCard(local, "brightness", "system", "slider", "屏幕亮度", 16, 16, 448, 144);
#endif
    brightness["systemActionId"] = "brightness";
    brightness["actionValue"] = 70;
    addCard(local, "sleep-time", "system", "select", "自动息屏", 16, settingsTop, 216, settingHeight)
        ["systemActionId"] = "sleep-time";
    addCard(local, "confirm-idle", "system", "select", "操作确认间隔", 248, settingsTop, 216, settingHeight)
        ["systemActionId"] = "confirm-idle";
    addCard(local, "touch-beep", "system", "switch", "触摸提示音", 16, actionTop, 144, 464 - actionTop)
        ["systemActionId"] = "touch-beep";
    addCard(local, "sleep", "system", "action", "轻触息屏", 168, actionTop, 144, 464 - actionTop)
        ["systemActionId"] = "sleep";
    settings["allowSystemRestart"] = true;
    JsonObject restart = addCard(local, "restart", "system", "action", "重启设备", 320, actionTop, 144, 464 - actionTop);
    restart["systemActionId"] = "restart";
    restart["requireConfirmation"] = true;
#endif
#else
    settings["allowSystemRestart"] = false;
    bottomNav.add("home");
    JsonObject page = out["pages"].to<JsonArray>().add<JsonObject>();
    page["id"] = "home";
    page["title"] = "首页";
    page["layoutId"] = "mixed-grid";
    page["layoutMode"] = "template";
    page["logicalWidth"] = 480;
    page["logicalHeight"] = 480;
    page["rotation"] = 0;
    page["cards"].to<JsonArray>();
#endif
}

namespace {

struct PanelLayoutSize {
    size_t photoBytes = 0;
    size_t pages = 0;
    size_t cards = 0;
    size_t history = 0;
    size_t series = 0;

    size_t bytes() const {
        return photoBytes + pages * sizeof(ScreenPanelPageSnapshot) + cards * sizeof(ScreenPanelCardSnapshot) +
               history * sizeof(ScreenPanelHistoryPoint) + series * sizeof(ScreenPanelBarValue);
    }

    bool measure(JsonArrayConst layout) {
        if (layout.isNull() || !layout.size() || layout.size() > ScreenPanelSnapshot::MAX_PAGES)
            return false;
        pages = layout.size();
        for (JsonObjectConst page : layout) {
            if (page.isNull()) return false;
#if FASTBEE_SCREEN_DESKTOP_EDIT
            if (!page["photo"].isUnbound()) {
                if (photoBytes) return false;
                using FastBee::Screen::ScreenPhoto;
                const auto width = ScreenPhoto::widthForLength(page["photo"].as<JsonString>().size());
                if (!width) return false;
                photoBytes = width * ScreenPhoto::heightForWidth(width) * sizeof(uint16_t);
            }
#endif
            for (JsonObjectConst card : page["cards"].as<JsonArrayConst>()) {
                if (card.isNull() || ++cards > ScreenPanelSnapshot::MAX_CARDS) return false;
                if (!strcmp(card["historyMode"] | "none", "recent10"))
                    history += ScreenPanelSnapshot::MAX_HISTORY;
                const size_t count = card["sourceRefs"].as<JsonArrayConst>().size();
                if (count > 4) return false;
                series += count;
            }
        }
        return true;
    }
};

#if FASTBEE_SCREEN_DESKTOP_EDIT
using FastBee::Screen::readPhoto;
using FastBee::Screen::ScreenPhoto;

unsigned panelPhotoWidth() {
#if CHIP_IS_ESP32P4
    return ScreenPhoto::maxWidth(true, 0);
#else
    // The mounted partition is fixed for this boot. Avoid a filesystem walk
    // on every capability poll, layout validation and readback.
    static const auto width = ScreenPhoto::maxWidth(false, LittleFS.totalBytes());
    return width;
#endif
}
#endif

bool reservePanelLayout(ScreenPanelStorage& storage, size_t bytes) {
    if (!bytes) return false;
#if defined(ARDUINO_ARCH_ESP32)
    constexpr uint32_t internal = MALLOC_CAP_INTERNAL | MALLOC_CAP_8BIT;
    constexpr uint32_t pool = FASTBEE_USE_PSRAM ? (MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT) : internal;
    constexpr size_t reserve = FASTBEE_USE_PSRAM ? 20U * 1024U : 16U * 1024U;
    if (heap_caps_get_largest_free_block(pool) < bytes ||
        heap_caps_get_free_size(pool) < bytes + (FASTBEE_USE_PSRAM ? 8192U : reserve) ||
        heap_caps_get_free_size(internal) < reserve) return false;
    storage.arena.reset(heap_caps_malloc(bytes, pool));
    if (!storage.arena || heap_caps_get_free_size(internal) < reserve ||
        (FASTBEE_USE_PSRAM && heap_caps_get_free_size(pool) < 8192U)) return false;
#else
    storage.arena.reset(malloc(bytes));
    if (!storage.arena) return false;
#endif
    storage.bytes = bytes;
    return true;
}

bool rebuildPanelLayout(ScreenPanelSnapshot& out, JsonArrayConst pages) {
    PanelLayoutSize size;
    ScreenPanelSnapshot next;
    if (!size.measure(pages) || !reservePanelLayout(next.storage, size.bytes())) return false;

    // Descending alignment keeps every slice naturally aligned without gaps.
    static_assert(alignof(ScreenPanelHistoryPoint) >= alignof(ScreenPanelCardSnapshot) &&
                  alignof(ScreenPanelCardSnapshot) >= alignof(ScreenPanelBarValue) &&
                  alignof(ScreenPanelBarValue) >= alignof(ScreenPanelPageSnapshot),
                  "Screen layout alignment changed");
    auto* cursor = static_cast<uint8_t*>(next.storage.arena.get());
    auto* history = size.history ? new (cursor) ScreenPanelHistoryPoint[size.history]{} : nullptr;
    cursor += size.history * sizeof(ScreenPanelHistoryPoint);
    if (size.cards) next.cards = {new (cursor) ScreenPanelCardSnapshot[size.cards]{}, size.cards};
    cursor += size.cards * sizeof(ScreenPanelCardSnapshot);
    auto* series = size.series ? new (cursor) ScreenPanelBarValue[size.series]{} : nullptr;
    cursor += size.series * sizeof(ScreenPanelBarValue);
    next.pages = {new (cursor) ScreenPanelPageSnapshot[size.pages]{}, size.pages};
#if FASTBEE_SCREEN_DESKTOP_EDIT
    cursor += size.pages * sizeof(ScreenPanelPageSnapshot);
    uint8_t pageIndex = 0;
#endif
    size_t index = 0;
    for (JsonObjectConst page : pages) {
#if FASTBEE_SCREEN_DESKTOP_EDIT
        if (!page["photo"].isUnbound()) {
            next.photoWidth = ScreenPhoto::widthForLength(page["photo"].as<JsonString>().size());
            auto* pixels = new (cursor) uint16_t[size.photoBytes / sizeof(uint16_t)];
            if (!readPhoto(page["photo"], pixels)) return false;
            next.photo = pixels;
            next.photoPage = pageIndex;
        }
        ++pageIndex;
#endif
        for (JsonObjectConst card : page["cards"].as<JsonArrayConst>()) {
            auto& entry = next.cards[index++];
            if (!strcmp(card["historyMode"] | "none", "recent10")) {
                entry.history = {history, ScreenPanelSnapshot::MAX_HISTORY};
                history += ScreenPanelSnapshot::MAX_HISTORY;
            }
            const size_t count = card["sourceRefs"].as<JsonArrayConst>().size();
            if (count) {
                entry.series = {series, count};
                series += count;
            }
        }
    }
    out = std::move(next);
    return true;
}

}  // namespace

void ScreenPanelStorage::Free::operator()(void* memory) const {
#if defined(ARDUINO_ARCH_ESP32)
    heap_caps_free(memory);
#else
    free(memory);
#endif
}

bool ScreenPanelManager::initialize() {
    if (_initialized) return true;
    if (!_mutex) _mutex = xSemaphoreCreateMutex();
    if (!_mutex) return false;

    String loaded;
    uint32_t loadedRevision = 1;
    String loadedPath = CONFIG_FILE;
    bool needsMigration = false;
    bool persisted = false;
    bool recovered = false;
    if (!loadInitialLayout(loaded, loadedRevision, persisted, recovered, needsMigration)) return false;
    if (!persisted) {
        JsonDocument defaults;
        makeDefaultConfig(defaults);
        if (defaults.overflowed() || !serializeJson(defaults, loaded)) return false;
    }

    JsonDocument parsed;
    if (deserializeJson(parsed, loaded.c_str(), loaded.length())) return false;
    // Startup only: normal config/state GETs never rewrite the file. Upgrade
    // a copy, validate it, preserve one original backup, then use the existing
    // atomic envelope replacement and .bak recovery path.
    String migrationError;
    if (recovered) migrationError = "Screen layout recovered from backup; review before saving";
    if (persisted && !recovered && needsMigration && loadedRevision < UINT32_MAX) {
        JsonDocument candidate; candidate.set(parsed);
        if (ScreenPanelMigration::upgrade(candidate.as<JsonObject>())) {
            JsonDocument normalized;
            if (validateConfig(candidate.as<JsonVariantConst>(), normalized, migrationError) &&
                backupPanelBeforeTouchMigration(loadedPath) && writeEnvelope(normalized.as<JsonVariantConst>(), loadedRevision + 1)) {
                parsed = std::move(normalized); loaded = ""; serializeJson(parsed, loaded); ++loadedRevision;
            } else if (migrationError.isEmpty()) migrationError = "Screen layout migration deferred: backup or storage unavailable";
        }
    }
#if FASTBEE_ENABLE_SCREEN_UI && defined(ARDUINO_ARCH_ESP32)
    PanelLayoutSize size;
    if (!size.measure(parsed["pages"].as<JsonArrayConst>())) return false;
    _snapshotPayloadBytes.store(size.bytes());
#endif
    _configJson = String();  // Keep metadata only until an active snapshot is requested.
    _revision = loadedRevision;
    FastBee::ScreenOutputIdentity::publish(persisted ? loadedRevision : 0);
    _persisted = persisted;
    _recoveredFromBackup = recovered;
    _displayRef = String(parsed["displayRef"] | "");
    snprintf(_activePageId, sizeof(_activePageId), "%s", parsed["settings"]["homePageId"] | "home");
    _applied = false;
    _restartRequired = false;
    _applicationError = migrationError;
    _initialized = true;
    return true;
}

ScreenPanelManager::LayoutRead ScreenPanelManager::loadConfigFile(
        const String& path, String& configJson, uint32_t& revision, bool* needsMigration) const {
    if (path.isEmpty()) return LayoutRead::UNAVAILABLE;
    if (!LittleFS.exists(path)) return LayoutRead::MISSING;
    File file = LittleFS.open(path, FILE_READ);
    if (!file) return LayoutRead::UNAVAILABLE;
    if (!file.size() || file.size() > MAX_CONFIG_BYTES) {
        file.close();
        return LayoutRead::CORRUPT;
    }
    JsonDocument envelope;
    const DeserializationError parseError = deserializeJson(envelope, file);
    file.close();
    if (parseError == DeserializationError::NoMemory || envelope.overflowed()) return LayoutRead::UNAVAILABLE;
    if (parseError || !envelope.is<JsonObjectConst>() || !envelope["revision"].is<uint32_t>() ||
        !envelope["config"].is<JsonObjectConst>()) return LayoutRead::CORRUPT;
    // A newer storage format or a failed normalization must not be migrated
    // backwards from an older backup, even when that backup is readable.
#if FASTBEE_SCREEN_DESKTOP_EDIT
    if (envelope["storageVersion"] == 2 || envelope["storageVersion"] == 3) {
        uint32_t id;
        if (!readPhoto(envelope["photo"], nullptr, &id)) return LayoutRead::CORRUPT;
        const unsigned width = ScreenPhoto::widthForLength(envelope["photo"].as<JsonString>().size());
        if ((width == ScreenPhoto::WIDTH) != (envelope["storageVersion"] == 2)) return LayoutRead::CORRUPT;
        if (width > panelPhotoWidth()) return LayoutRead::UNAVAILABLE;
        bool found = false;
        for (JsonObject page : envelope["config"]["pages"].as<JsonArray>()) {
            if (page["photo"].isUnbound()) continue;
            if (found || !page["photo"].is<uint32_t>() || page["photo"] != id) return LayoutRead::CORRUPT;
            page["photo"].set(envelope["photo"]);
            if (envelope.overflowed()) return LayoutRead::UNAVAILABLE;
            found = true;
        }
        if (!found) return LayoutRead::CORRUPT;
    } else
#endif
    if (envelope["storageVersion"] != 1) return LayoutRead::UNAVAILABLE;
    else {
        if (!envelope["photo"].isUnbound()) return LayoutRead::CORRUPT;
        for (JsonObjectConst page : envelope["config"]["pages"].as<JsonArrayConst>())
            if (!page["photo"].isUnbound()) return LayoutRead::CORRUPT;
    }
    revision = envelope["revision"].as<uint32_t>();
    if (!revision) return LayoutRead::CORRUPT;
    JsonDocument normalized;
    String validationError;
    if (!validateConfig(envelope["config"].as<JsonVariantConst>(), normalized, validationError) ||
        normalized.overflowed()) return LayoutRead::UNAVAILABLE;
    if (needsMigration) *needsMigration = envelope["touchUiMigration"] != 2;
    const size_t bytes = measureJson(normalized);
    configJson = "";
    if (!bytes || bytes > MAX_CONFIG_BYTES || !configJson.reserve(bytes) ||
        serializeJson(normalized, configJson) != bytes || configJson.length() != bytes)
        return LayoutRead::UNAVAILABLE;
    return LayoutRead::VALID;
}

bool ScreenPanelManager::loadInitialLayout(String& text, uint32_t& revision, bool& persisted,
                                            bool& recovered, bool& needsMigration) const {
    persisted = recovered = false;
    const LayoutRead primary = loadConfigFile(CONFIG_FILE, text, revision, &needsMigration);
    if (primary == LayoutRead::UNAVAILABLE) return false;
    if (primary == LayoutRead::VALID) {
        persisted = true;
        return true;
    }
    const LayoutRead backup = loadConfigFile(String(CONFIG_FILE) + ".bak", text, revision, &needsMigration);
    if (backup == LayoutRead::VALID) {
        persisted = recovered = true;
        return true;
    }
    // Factory defaults are only appropriate when neither version exists.
    return primary == LayoutRead::MISSING && backup == LayoutRead::MISSING;
}

// The caller holds the panel mutex, preventing a save from rotating .bak
// during this read. Empty text means the unsaved factory layout. Never
// replace an unreadable committed revision with defaults or an older backup.
bool ScreenPanelManager::readLayoutLocked(String& text) const {
    if (!_configJson.isEmpty()) {
        text = _configJson;
        return text.length() == _configJson.length();
    }
    if (!_persisted) return true;
    uint32_t loadedRevision = 0;
    const String path = _recoveredFromBackup ? String(CONFIG_FILE) + ".bak" : String(CONFIG_FILE);
    return loadConfigFile(path, text, loadedRevision) == LayoutRead::VALID && loadedRevision == _revision;
}

bool ScreenPanelManager::releaseActiveLayout() {
    if (!_initialized) return true;
    PanelLock lock(_mutex);
    if (!lock.locked()) return false;
    _configJson = String();
    _applied = false;
    return true;
}

void ScreenPanelManager::reportRenderedRevision(uint32_t revision) {
    PanelLock lock(_mutex);
    if (!lock.locked() || _restartRequired || _revision != revision || _applied) return;
    _applied = true;
    _applicationError = "";
}

bool ScreenPanelManager::copyConfig(JsonDocument& out, uint32_t& revision,
                                    bool& persisted) const {
    if (!_initialized) {
        String loaded;
        uint32_t loadedRevision = 1;
        bool needsMigration = false;
        bool recovered = false;
        if (!loadInitialLayout(loaded, loadedRevision, persisted, recovered, needsMigration)) return false;
        if (!persisted) {
            JsonDocument defaults;
            makeDefaultConfig(defaults);
            out.set(defaults);
            revision = 1;
            return !out.overflowed();
        }
        if (deserializeJson(out, loaded.c_str(), loaded.length())) return false;
        revision = loadedRevision;
        return !out.overflowed();
    }
    String text;
    {
        PanelLock lock(_mutex);
        if (!lock.locked()) return false;
        revision = _revision;
        persisted = _persisted;
        if (!_configJson.isEmpty())
            return !deserializeJson(out, _configJson.c_str(), _configJson.length());
        if (!readLayoutLocked(text)) return false;
    }
    if (persisted) return !deserializeJson(out, text.c_str(), text.length());
    makeDefaultConfig(out);  // May query remote choices. Do not hold the panel lock.
    return !out.overflowed();
}

bool ScreenPanelManager::validateConfig(JsonVariantConst submitted,
                                        JsonDocument& normalized,
                                        String& error) {
    error = "";
    normalized.clear();
    if (!submitted.is<JsonObjectConst>()) {
        error = "config must be an object";
        return false;
    }
    JsonObjectConst root = submitted.as<JsonObjectConst>();
    const char* const rootKeys[] = {"schemaVersion", "displayRef", "settings", "pages"};
    if (!onlyKeys(root, rootKeys, "config", error)) return false;
    if (!root["schemaVersion"].is<int>() || root["schemaVersion"].as<int>() != 1) {
        error = "config.schemaVersion must be 1";
        return false;
    }
    normalized["schemaVersion"] = 1;

    if (!root["displayRef"].isNull()) {
        if (!boundedString(root["displayRef"], 40, true, "config.displayRef", error) ||
            !validIdentifier(root["displayRef"].as<String>())) {
            if (error.isEmpty()) error = "config.displayRef is invalid";
            return false;
        }
        normalized["displayRef"] = root["displayRef"];
    } else {
        normalized["displayRef"] = nullptr;
    }

    if (!root["settings"].is<JsonObjectConst>()) {
        error = "config.settings must be an object";
        return false;
    }
    JsonObjectConst settings = root["settings"].as<JsonObjectConst>();
    const char* const settingKeys[] = {"brightnessPercent", "idleSleepSeconds", "homePageId",
                                       "themeId", "background", "palette", "allowSystemRestart",
                                       "touchBeepEnabled", "controlConfirmIdleSeconds",
                                       "bottomNavPageIds", "compactNavigation"};
    if (!onlyKeys(settings, settingKeys, "config.settings", error)) return false;
    int brightness = 70;
    int sleepSeconds = 120;
    int confirmIdleSeconds = 60;
    if (!settings["compactNavigation"].isNull() && !settings["compactNavigation"].is<bool>()) {
        error = "config.settings.compactNavigation must be boolean";
        return false;
    }
    const bool compactNavigation = settings["compactNavigation"] | false;
    if (!readBoundedInt(settings["brightnessPercent"], 0, 100, 70, brightness,
                        "config.settings.brightnessPercent", error) ||
        !readBoundedInt(settings["idleSleepSeconds"], 0, 86400, 120, sleepSeconds,
                        "config.settings.idleSleepSeconds", error) ||
        !readBoundedInt(settings["controlConfirmIdleSeconds"], 15, 600, 60, confirmIdleSeconds,
                        "config.settings.controlConfirmIdleSeconds", error)) return false;
    if (!settings["touchBeepEnabled"].isNull() && !settings["touchBeepEnabled"].is<bool>()) {
        error = "config.settings.touchBeepEnabled must be boolean";
        return false;
    }
    if (!boundedString(settings["homePageId"], 40, true,
                       "config.settings.homePageId", error) ||
        !validIdentifier(settings["homePageId"].as<String>())) {
        if (error.isEmpty()) error = "config.settings.homePageId is invalid";
        return false;
    }
    String theme = settings["themeId"] | "dark";
    if (!settings["themeId"].isNull() && !settings["themeId"].is<const char*>()) {
        error = "config.settings.themeId must be a string";
        return false;
    }
    if (!FastBee::Screen::isKnownScreenThemeId(theme.c_str())) {
        error = "config.settings.themeId is unsupported";
        return false;
    }
    if (!settings["allowSystemRestart"].isNull() &&
        !settings["allowSystemRestart"].is<bool>()) {
        error = "config.settings.allowSystemRestart must be boolean";
        return false;
    }
    String backgroundPreset = "solid";
    if (!settings["background"].isNull()) {
        if (!settings["background"].is<JsonObjectConst>()) {
            error = "config.settings.background must be an object";
            return false;
        }
        JsonObjectConst background = settings["background"].as<JsonObjectConst>();
        const char* const backgroundKeys[] = {"presetId"};
        if (!onlyKeys(background, backgroundKeys, "config.settings.background", error) ||
            !boundedString(background["presetId"], 16, true,
                           "config.settings.background.presetId", error)) return false;
        backgroundPreset = background["presetId"].as<String>();
        if (!FastBee::Screen::isKnownScreenBackgroundPresetId(backgroundPreset.c_str())) {
            error = "config.settings.background.presetId is unsupported";
            return false;
        }
    }

    JsonObject normalizedSettings = normalized["settings"].to<JsonObject>();
    normalizedSettings["brightnessPercent"] = brightness;
    normalizedSettings["idleSleepSeconds"] = sleepSeconds;
    normalizedSettings["touchBeepEnabled"] = settings["touchBeepEnabled"] | true;
    normalizedSettings["controlConfirmIdleSeconds"] = confirmIdleSeconds;
    normalizedSettings["homePageId"] = settings["homePageId"];
    normalizedSettings["themeId"] = theme;
    if (!normalizePanelPalette(settings, normalizedSettings, "config.settings", error)) return false;
    normalizedSettings["background"]["presetId"] = backgroundPreset;
    normalizedSettings["allowSystemRestart"] = settings["allowSystemRestart"] | false;
    // Omit the opt-in on ordinary documents, including legacy round trips.
    if (compactNavigation) normalizedSettings["compactNavigation"] = true;

    if (!root["pages"].is<JsonArrayConst>()) {
        error = "config.pages must be an array";
        return false;
    }
    JsonArrayConst pages = root["pages"].as<JsonArrayConst>();
    if (pages.size() == 0 || pages.size() > ScreenPanelSnapshot::MAX_PAGES) {
        error = "config.pages must contain 1 to 8 pages";
        return false;
    }

    JsonArray normalizedPages = normalized["pages"].to<JsonArray>();
    String pageIds[ScreenPanelSnapshot::MAX_PAGES];
    String cardIds[ScreenPanelSnapshot::MAX_CARDS];
    size_t pageCount = 0;
    size_t cardCount = 0;
#if FASTBEE_SCREEN_DESKTOP_EDIT
    bool hasPhoto = false;
#endif
#if FASTBEE_JC_V3_APP
    bool snapshotButton = false;
#endif
    for (JsonObjectConst page : pages) {
        const String pagePath = String("config.pages[") + pageCount + "]";
        const char* const pageKeys[] = {"id", "title", "layoutId", "layoutMode",
                                        "logicalWidth", "logicalHeight", "rotation",
                                        "themeId", "background", "palette", "pixelArt", "photo", "cards"};
        if (!onlyKeys(page, pageKeys, pagePath, error) ||
            !boundedString(page["id"], 40, true, pagePath + ".id", error) ||
            !boundedString(page["title"], 64, true, pagePath + ".title", error)) return false;
        const String pageId = page["id"].as<String>();
        if (!validIdentifier(pageId)) {
            error = pagePath + ".id is invalid";
            return false;
        }
        for (size_t i = 0; i < pageCount; ++i) {
            if (pageIds[i] == pageId) {
                error = pagePath + ".id is duplicated";
                return false;
            }
        }
        pageIds[pageCount++] = pageId;

        String layoutId = page["layoutId"] | "mixed-grid";
        String layoutMode = page["layoutMode"] | "template";
        if ((!page["layoutId"].isNull() && !page["layoutId"].is<const char*>()) ||
            (!page["layoutMode"].isNull() && !page["layoutMode"].is<const char*>()) ||
            !oneOf(layoutId, {"mixed-grid", "info-home", "tile-grid", "detail"}) ||
            !oneOf(layoutMode, {"template", "canvas"})) {
            error = pagePath + " has an unsupported layout";
            return false;
        }
        int logicalWidth = 480;
        int logicalHeight = 480;
        int rotation = 0;
        if (!readBoundedInt(page["logicalWidth"], 128, 2048, 480, logicalWidth,
                            pagePath + ".logicalWidth", error) ||
            !readBoundedInt(page["logicalHeight"], 128, 2048, 480, logicalHeight,
                            pagePath + ".logicalHeight", error) ||
            !readBoundedInt(page["rotation"], 0, 270, 0, rotation,
                            pagePath + ".rotation", error)) return false;
        if (rotation != 0 && rotation != 90 && rotation != 180 && rotation != 270) {
            error = pagePath + ".rotation must be 0, 90, 180 or 270";
            return false;
        }
        if (!page["cards"].is<JsonArrayConst>()) {
            error = pagePath + ".cards must be an array";
            return false;
        }

        JsonObject normalizedPage = normalizedPages.add<JsonObject>();
        normalizedPage["id"] = pageId;
        normalizedPage["title"] = page["title"];
        normalizedPage["layoutId"] = layoutId;
        normalizedPage["layoutMode"] = layoutMode;
        normalizedPage["logicalWidth"] = logicalWidth;
        normalizedPage["logicalHeight"] = logicalHeight;
        normalizedPage["rotation"] = rotation;
        if (!normalizePanelPalette(page, normalizedPage, pagePath, error)) return false;
        if (!normalizePanelArt(page, normalizedPage, pagePath, error)) return false;
        if (!page["photo"].isUnbound()) {
#if FASTBEE_SCREEN_DESKTOP_EDIT
            if (hasPhoto || !readPhoto(page["photo"]) ||
                ScreenPhoto::widthForLength(page["photo"].as<JsonString>().size()) > panelPhotoWidth()) {
                error = pagePath + ".photo requires one supported RGB background per layout";
                return false;
            }
            normalizedPage["photo"].set(page["photo"]);
            hasPhoto = true;
#else
            error = pagePath + ".photo requires a P4 or S3 screen with PSRAM";
            return false;
#endif
        }
        if (!page["themeId"].isNull()) {
            if (!page["themeId"].is<const char*>() ||
                !FastBee::Screen::isKnownScreenThemeId(page["themeId"].as<String>().c_str())) {
                error = pagePath + ".themeId is unsupported";
                return false;
            }
            normalizedPage["themeId"] = page["themeId"];
        }
        if (!page["background"].isNull()) {
            if (!page["background"].is<JsonObjectConst>()) {
                error = pagePath + ".background must be an object";
                return false;
            }
            JsonObjectConst background = page["background"].as<JsonObjectConst>();
            const char* const backgroundKeys[] = {"presetId"};
            if (!onlyKeys(background, backgroundKeys, pagePath + ".background", error) ||
                !boundedString(background["presetId"], 16, true,
                               pagePath + ".background.presetId", error) ||
                !FastBee::Screen::isKnownScreenBackgroundPresetId(background["presetId"].as<String>().c_str())) {
                if (error.isEmpty()) error = pagePath + ".background.presetId is unsupported";
                return false;
            }
            normalizedPage["background"]["presetId"] = background["presetId"];
        }

        JsonArray normalizedCards = normalizedPage["cards"].to<JsonArray>();
        ScreenPanelRect pageRects[ScreenPanelSnapshot::MAX_CARDS];
        size_t pageRectCount = 0;
        size_t localCardIndex = 0;
        for (JsonObjectConst card : page["cards"].as<JsonArrayConst>()) {
            if (cardCount >= ScreenPanelSnapshot::MAX_CARDS) {
                error = "config contains more than 24 cards";
                return false;
            }
            const String cardPath = pagePath + ".cards[" + localCardIndex + "]";
            const char* const cardKeys[] = {"id", "kind", "visualType", "displayMode", "title",
                                            "palette", "highAt", "highColor", "pixelArt",
                                            "unit", "precision", "sourceRef", "sourceRefs",
                                            "controlRef", "systemActionId", "actionValue", "pageId", "rect",
                                            "iconId", "requireConfirmation", "historyMode",
                                            "rangeMin", "rangeMax", "step", "initialValue",
                                            "bindingFingerprint", "motorSpeed", "motorPulse", "motorSpeedStep", "motorPulseStep"};
            if (!onlyKeys(card, cardKeys, cardPath, error) ||
                !boundedString(card["id"], 40, true, cardPath + ".id", error) ||
                !boundedString(card["kind"], 16, true, cardPath + ".kind", error) ||
                !boundedString(card["title"], 64, true, cardPath + ".title", error)) return false;
            const String cardId = card["id"].as<String>();
            if (!validIdentifier(cardId)) {
                error = cardPath + ".id is invalid";
                return false;
            }
            for (size_t i = 0; i < cardCount; ++i) {
                if (cardIds[i] == cardId) {
                    error = cardPath + ".id is duplicated";
                    return false;
                }
            }
            cardIds[cardCount++] = cardId;

            ScreenCardKind kind;
            if (!parseKind(card["kind"].as<String>(), kind)) {
                error = cardPath + ".kind is unsupported";
                return false;
            }
            if (!card["visualType"].isNull() && !card["displayMode"].isNull()) {
                error = cardPath + " must not contain both visualType and displayMode";
                return false;
            }
            JsonVariantConst visualValue = card["visualType"].isNull()
                ? card["displayMode"] : card["visualType"];
            if (!boundedString(visualValue, 16, true, cardPath + ".visualType", error)) return false;
            ScreenVisualType visual;
            if (!parseVisual(visualValue.as<String>(), visual) || !visualMatches(kind, visual)) {
                error = cardPath + ".visualType is incompatible with kind";
                return false;
            }

            if (!card["rect"].is<JsonObjectConst>()) {
                error = cardPath + ".rect must be an object";
                return false;
            }
            JsonObjectConst rect = card["rect"].as<JsonObjectConst>();
            const char* const rectKeys[] = {"x", "y", "w", "h"};
            if (!onlyKeys(rect, rectKeys, cardPath + ".rect", error)) return false;
            int x = 0, y = 0, w = 0, h = 0;
            if (!readBoundedInt(rect["x"], 0, logicalWidth, 0, x, cardPath + ".rect.x", error) ||
                !readBoundedInt(rect["y"], 0, logicalHeight, 0, y, cardPath + ".rect.y", error) ||
                !readBoundedInt(rect["w"], 1, logicalWidth, 0, w, cardPath + ".rect.w", error) ||
                !readBoundedInt(rect["h"], 1, logicalHeight, 0, h, cardPath + ".rect.h", error)) return false;
            if (x + w > logicalWidth || y + h > logicalHeight) {
                error = cardPath + ".rect exceeds page bounds";
                return false;
            }
            const bool interactive = kind == ScreenCardKind::CONTROL ||
                                     kind == ScreenCardKind::SYSTEM ||
                                     kind == ScreenCardKind::PAGE_LINK;
            if (interactive && (w < 44 || h < 44)) {
                error = cardPath + ".rect is smaller than the minimum touch target";
                return false;
            }
            if (visual == ScreenVisualType::NUMBER_CONTROL && (w < 180 || h < 112)) {
                error = cardPath + ".rect is too small for a numeric control";
                return false;
            }
            if (visual == ScreenVisualType::MOTOR_CONTROL && (w < 280 || h < 300)) {
                error = cardPath + ".rect is too small for motor controls"; return false;
            }
            if (visual == ScreenVisualType::SLIDER && (w < 180 || h < 80)) {
                error = cardPath + ".rect is too small for a slider"; return false;
            }
            ScreenPanelRect parsedRect{static_cast<uint16_t>(x), static_cast<uint16_t>(y),
                                       static_cast<uint16_t>(w), static_cast<uint16_t>(h)};
            for (size_t i = 0; i < pageRectCount; ++i) {
                if (rectsOverlap(parsedRect, pageRects[i])) {
                    error = cardPath + ".rect overlaps another card";
                    return false;
                }
            }
            pageRects[pageRectCount++] = parsedRect;

            if (!card["unit"].isNull() &&
                !boundedString(card["unit"], 16, false, cardPath + ".unit", error)) return false;
            if (!card["iconId"].isNull() &&
                (!boundedString(card["iconId"], 24, false, cardPath + ".iconId", error) ||
                 (!card["iconId"].as<String>().isEmpty() && !validIdentifier(card["iconId"].as<String>(), 24)))) {
                if (error.isEmpty()) error = cardPath + ".iconId is invalid";
                return false;
            }
            int precision = 1;
            if (!readBoundedInt(card["precision"], 0, 6, 1, precision,
                                cardPath + ".precision", error)) return false;
            if (!card["requireConfirmation"].isNull() &&
                !card["requireConfirmation"].is<bool>()) {
                error = cardPath + ".requireConfirmation must be boolean";
                return false;
            }
            const bool confirmation = card["requireConfirmation"] | false;

            // Weather/control templates may be saved before a service or rule
            // is selected. Numeric data/charts still require a real binding.
            const bool needsSource = kind == ScreenCardKind::DATA ||
                                     kind == ScreenCardKind::CHART;
            if (needsSource && (!boundedString(card["sourceRef"], 96, true,
                                               cardPath + ".sourceRef", error) ||
                                !validReference(card["sourceRef"].as<String>()))) {
                if (error.isEmpty()) error = cardPath + ".sourceRef is invalid";
                return false;
            }
            if (!card["sourceRef"].isNull() &&
                (!card["sourceRef"].is<const char*>() ||
                 (!(kind == ScreenCardKind::WEATHER && card["sourceRef"].as<String>().isEmpty()) &&
                  !validReference(card["sourceRef"].as<String>())))) {
                error = cardPath + ".sourceRef is invalid";
                return false;
            }
            if (!card["sourceRefs"].isNull()) {
                if (!card["sourceRefs"].is<JsonArrayConst>() || card["sourceRefs"].size() > 4) {
                    error = cardPath + ".sourceRefs must contain at most 4 references";
                    return false;
                }
                if (card["sourceRefs"].size() && visual != ScreenVisualType::BAR) {
                    error = cardPath + ".sourceRefs is only supported for bars";
                    return false;
                }
                String seenSources[4];
                size_t sourceIndex = 0;
                for (JsonVariantConst source : card["sourceRefs"].as<JsonArrayConst>()) {
                    if (!source.is<const char*>() || !validReference(source.as<String>())) {
                        error = cardPath + ".sourceRefs contains an invalid reference";
                        return false;
                    }
                    const String sourceRef = source.as<String>();
                    if (sourceIndex == 0 && sourceRef != String(card["sourceRef"] | "")) {
                        error = cardPath + ".sourceRefs must start with sourceRef";
                        return false;
                    }
                    for (size_t prior = 0; prior < sourceIndex; ++prior) {
                        if (seenSources[prior] == sourceRef) {
                            error = cardPath + ".sourceRefs must be unique";
                            return false;
                        }
                    }
                    seenSources[sourceIndex++] = sourceRef;
                }
                if (sourceIndex && (h < 36 + 40 * sourceIndex || w < 100)) {
                    error = cardPath + ".rect is too small for the bar sources";
                    return false;
                }
            }
            if (kind == ScreenCardKind::CONTROL &&
                (!boundedString(card["controlRef"], 96, false,
                                cardPath + ".controlRef", error) ||
                 (!String(card["controlRef"] | "").isEmpty() &&
                  !validReference(card["controlRef"].as<String>())))) {
                if (error.isEmpty()) error = cardPath + ".controlRef is invalid";
                return false;
            }
            if (kind == ScreenCardKind::PAGE_LINK &&
                (!boundedString(card["pageId"], 40, true, cardPath + ".pageId", error) ||
                 !validIdentifier(card["pageId"].as<String>()))) {
                if (error.isEmpty()) error = cardPath + ".pageId is invalid";
                return false;
            }
            if (kind == ScreenCardKind::SYSTEM) {
                if (!boundedString(card["systemActionId"], 16, true,
                                   cardPath + ".systemActionId", error)) {
                    return false;
                }
                const String systemActionId = card["systemActionId"].as<String>();
                if (systemActionId == "voice-chat" && (!FASTBEE_ENABLE_VOICE_CHAT ||
                    visual != ScreenVisualType::ACTION || (card["requireConfirmation"] | false))) {
                    error = cardPath + " requires voice chat and a physical button"; return false;
                }
                if (systemActionId == "local-audio" && (!FASTBEE_ENABLE_AUDIO ||
                    visual != ScreenVisualType::ACTION || (card["requireConfirmation"] | false))) {
                    error = cardPath + " requires local audio and an action button"; return false;
                }
                if (systemActionId == "volume") {
#if (FASTBEE_BOARD_OSPTEK_4PRO || FASTBEE_JC_V3_APP) && FASTBEE_ENABLE_AUDIO
                    if (visual != ScreenVisualType::SLIDER || confirmation) {
                        error = cardPath + " requires a local volume slider"; return false;
                    }
#else
                    error = cardPath + " requires OSPTEK audio"; return false;
#endif
                }
#if FASTBEE_JC_V3_APP
                if (systemActionId == "jc-snapshot") {
                    if (snapshotButton || visual != ScreenVisualType::ACTION || confirmation || w < 288 || h < 144) {
                        error = cardPath + " requires one local snapshot button (288 x 144 minimum)"; return false;
                    }
                    snapshotButton = true;
                } else
#endif
                if (!oneOf(systemActionId,
                           {"brightness", "volume", "sleep", "sleep-time", "touch-beep", "local-audio", "voice-chat", "confirm-idle", "buzzer", "restart"})) {
                    error = cardPath + ".systemActionId is unsupported";
                    return false;
                }
                if ((visual == ScreenVisualType::SLIDER && systemActionId != "brightness" && systemActionId != "volume") ||
                    (visual == ScreenVisualType::SELECT && systemActionId != "sleep-time" && systemActionId != "confirm-idle") ||
                    (visual == ScreenVisualType::SWITCH && systemActionId != "touch-beep" && systemActionId != "sleep-time") ||
                    (systemActionId == "touch-beep" && visual != ScreenVisualType::SWITCH) ||
                    (systemActionId == "confirm-idle" && visual != ScreenVisualType::SELECT)) {
                    error = cardPath + " has an incompatible system widget"; return false;
                }
                if (systemActionId == "brightness") {
                    int actionValue = 70;
                    if (!readBoundedInt(card["actionValue"], 0, 100, 70,
                                        actionValue,
                                        cardPath + ".actionValue", error)) {
                        return false;
                    }
                } else if (!card["actionValue"].isNull()) {
                    error = cardPath + ".actionValue is only supported for brightness";
                    return false;
                }
                if (systemActionId == "restart" &&
                    (!(settings["allowSystemRestart"] | false) || !confirmation)) {
                    error = cardPath + " restart requires permission and confirmation";
                    return false;
                }
            } else if (!card["systemActionId"].isNull() ||
                       !card["actionValue"].isNull()) {
                error = cardPath + " system action fields require kind=system";
                return false;
            }

            String historyMode = card["historyMode"] | "none";
            if (!card["historyMode"].isNull() && !card["historyMode"].is<const char*>()) {
                error = cardPath + ".historyMode must be a string";
                return false;
            }
            if (!oneOf(historyMode, {"none", "recent10"}) ||
                (historyMode == "recent10" && visual != ScreenVisualType::LINE)) {
                error = cardPath + ".historyMode is incompatible with visualType";
                return false;
            }

            const bool hasMin = !card["rangeMin"].isNull();
            const bool hasMax = !card["rangeMax"].isNull();
            if (hasMin != hasMax) {
                error = cardPath + " must define rangeMin and rangeMax together";
                return false;
            }
            double rangeMin = 0;
            double rangeMax = 0;
            if (hasMin) {
                if (!readFinitePanelNumber(card["rangeMin"], rangeMin,
                                           cardPath + ".rangeMin", error) ||
                    !readFinitePanelNumber(card["rangeMax"], rangeMax,
                                           cardPath + ".rangeMax", error)) return false;
                if (rangeMin >= rangeMax) {
                    error = cardPath + " range is invalid";
                    return false;
                }
            } else if (visual == ScreenVisualType::GAUGE) {
                error = cardPath + " gauge requires a range";
                return false;
            }

            double numericStep = 0;
            double initialValue = 0;
            if (visual == ScreenVisualType::NUMBER_CONTROL) {
                if (!hasMin || card["step"].isNull() || card["initialValue"].isNull()) {
                    error = cardPath + " numeric control requires range, step and initialValue";
                    return false;
                }
                if (!readFinitePanelNumber(card["step"], numericStep,
                                           cardPath + ".step", error) ||
                    !readFinitePanelNumber(card["initialValue"], initialValue,
                                           cardPath + ".initialValue", error)) return false;
                if (numericStep <= 0.0 || numericStep > rangeMax - rangeMin ||
                    initialValue < rangeMin || initialValue > rangeMax ||
                    !panelNumberFitsPrecision(rangeMin, precision) ||
                    !panelNumberFitsPrecision(rangeMax, precision) ||
                    !panelNumberFitsPrecision(numericStep, precision) ||
                    !panelNumberFitsPrecision(initialValue, precision) ||
                    !panelNumberAligned(initialValue, rangeMin, numericStep)) {
                    error = cardPath + " numeric range, step or initialValue is invalid";
                    return false;
                }
            } else if (!card["step"].isNull() || !card["initialValue"].isNull()) {
                error = cardPath + " step and initialValue require visualType=number";
                return false;
            }

            int motorSpeed = 10, motorPulse = 100, motorSpeedStep = 1, motorPulseStep = 100;
            if (visual == ScreenVisualType::MOTOR_CONTROL) {
                if (!readBoundedInt(card["motorSpeed"], 0, 65535, 10, motorSpeed, cardPath + ".motorSpeed", error) ||
                    !readBoundedInt(card["motorPulse"], 0, 65535, 100, motorPulse, cardPath + ".motorPulse", error) ||
                    !readBoundedInt(card["motorSpeedStep"], 1, 65535, 1, motorSpeedStep, cardPath + ".motorSpeedStep", error) ||
                    !readBoundedInt(card["motorPulseStep"], 1, 65535, 100, motorPulseStep, cardPath + ".motorPulseStep", error)) return false;
            } else if (!card["motorSpeed"].isNull() || !card["motorPulse"].isNull() || !card["motorSpeedStep"].isNull() || !card["motorPulseStep"].isNull()) {
                error = cardPath + " motor fields require motor visual"; return false;
            }
            JsonObject normalizedCard = normalizedCards.add<JsonObject>();
            if (!normalizePanelPalette(card, normalizedCard, cardPath, error)) return false;
            if (!normalizePanelArt(card, normalizedCard, cardPath, error, interactive)) return false;
            if (!card["highAt"].isUnbound() || !card["highColor"].isUnbound()) {
                if (kind != ScreenCardKind::DATA ||
                    (visual != ScreenVisualType::VALUE && visual != ScreenVisualType::GAUGE &&
                     visual != ScreenVisualType::BAR) || card["sourceRefs"].size()) {
                    error = cardPath + " highAt requires a single value, gauge or bar";
                    return false;
                }
                double threshold;
                uint16_t color;
                if (!readFinitePanelNumber(card["highAt"], threshold, cardPath + ".highAt", error)) return false;
                if (!std::isfinite(static_cast<float>(threshold)) || !panelColor565(card["highColor"], color)) {
                    error = cardPath + " requires a finite highAt and #RRGGBB highColor";
                    return false;
                }
                normalizedCard["highAt"] = card["highAt"];
                normalizedCard["highColor"] = card["highColor"];
            }
            if (visual == ScreenVisualType::MOTOR_CONTROL) {
                normalizedCard["motorSpeed"] = motorSpeed; normalizedCard["motorPulse"] = motorPulse;
                normalizedCard["motorSpeedStep"] = motorSpeedStep; normalizedCard["motorPulseStep"] = motorPulseStep;
            }
            normalizedCard["id"] = cardId;
            normalizedCard["kind"] = card["kind"];
            normalizedCard["visualType"] = visualValue;
            normalizedCard["title"] = card["title"];
            if (!card["unit"].isNull()) normalizedCard["unit"] = card["unit"];
            normalizedCard["precision"] = precision;
            if (!card["sourceRef"].isNull()) normalizedCard["sourceRef"] = card["sourceRef"];
            if (!card["sourceRefs"].isNull()) normalizedCard["sourceRefs"] = card["sourceRefs"];
            if (!card["controlRef"].isNull()) normalizedCard["controlRef"] = card["controlRef"];
            if (!card["bindingFingerprint"].isNull()) {
                const char* fingerprint = card["bindingFingerprint"] | "";
                if (strlen(fingerprint) != 8 || strspn(fingerprint, "0123456789abcdefABCDEF") != 8) {
                    error = cardPath + ".bindingFingerprint must be an 8-digit hexadecimal string"; return false;
                }
                normalizedCard["bindingFingerprint"] = card["bindingFingerprint"];
            }
            if (!card["systemActionId"].isNull()) normalizedCard["systemActionId"] = card["systemActionId"];
            if (kind == ScreenCardKind::SYSTEM &&
                String(card["systemActionId"] | "") == "brightness") {
                normalizedCard["actionValue"] = card["actionValue"] | 70;
            }
            if (!card["pageId"].isNull()) normalizedCard["pageId"] = card["pageId"];
            normalizedCard["rect"]["x"] = x;
            normalizedCard["rect"]["y"] = y;
            normalizedCard["rect"]["w"] = w;
            normalizedCard["rect"]["h"] = h;
            if (!card["iconId"].isNull()) normalizedCard["iconId"] = card["iconId"];
            normalizedCard["requireConfirmation"] = confirmation;
            normalizedCard["historyMode"] = historyMode;
            if (hasMin) {
                normalizedCard["rangeMin"] = rangeMin;
                normalizedCard["rangeMax"] = rangeMax;
            }
            if (visual == ScreenVisualType::NUMBER_CONTROL) {
                normalizedCard["step"] = numericStep;
                normalizedCard["initialValue"] = initialValue;
            }
            ++localCardIndex;
        }
    }

    const String homePageId = normalized["settings"]["homePageId"].as<String>();
    bool homeFound = false;
    for (size_t i = 0; i < pageCount; ++i) homeFound = homeFound || pageIds[i] == homePageId;
    if (!homeFound) {
        error = "config.settings.homePageId does not reference a page";
        return false;
    }
    JsonArray normalizedBottomNav = normalized["settings"]["bottomNavPageIds"].to<JsonArray>();
    JsonVariantConst submittedBottomNav = settings["bottomNavPageIds"];
    if (compactNavigation && (!submittedBottomNav.is<JsonArrayConst>() ||
                              !submittedBottomNav.size() || submittedBottomNav[0] != settings["homePageId"] ||
                              (pageCount > ScreenPanelSnapshot::MAX_BOTTOM_NAV_PAGES &&
                               submittedBottomNav.size() >= ScreenPanelSnapshot::MAX_BOTTOM_NAV_PAGES))) {
        error = "compact bottomNavPageIds must start with home and leave space for more pages";
        return false;
    }
    if (submittedBottomNav.isNull() ||
        (submittedBottomNav.is<JsonArrayConst>() && submittedBottomNav.size() == 0)) {
        for (size_t i = 0; i < pageCount &&
             i < ScreenPanelSnapshot::MAX_BOTTOM_NAV_PAGES; ++i) {
            normalizedBottomNav.add(pageIds[i]);
        }
    } else {
        if (!submittedBottomNav.is<JsonArrayConst>() ||
            submittedBottomNav.size() > ScreenPanelSnapshot::MAX_BOTTOM_NAV_PAGES) {
            error = "config.settings.bottomNavPageIds must contain at most 5 pages";
            return false;
        }
        String seenNav[ScreenPanelSnapshot::MAX_BOTTOM_NAV_PAGES];
        size_t navCount = 0;
        for (JsonVariantConst nav : submittedBottomNav.as<JsonArrayConst>()) {
            if (!nav.is<const char*>() || !validIdentifier(nav.as<String>())) {
                error = "config.settings.bottomNavPageIds contains an invalid page id";
                return false;
            }
            const String navId = nav.as<String>();
            bool found = false;
            for (size_t i = 0; i < pageCount; ++i) found = found || pageIds[i] == navId;
            if (!found) {
                error = "config.settings.bottomNavPageIds references an unknown page";
                return false;
            }
            for (size_t i = 0; i < navCount; ++i) {
                if (seenNav[i] == navId) {
                    error = "config.settings.bottomNavPageIds must be unique";
                    return false;
                }
            }
            seenNav[navCount++] = navId;
            normalizedBottomNav.add(navId);
        }
    }
    for (JsonObjectConst page : normalized["pages"].as<JsonArrayConst>()) {
        for (JsonObjectConst card : page["cards"].as<JsonArrayConst>()) {
            if (String(card["kind"] | "") != "page-link") continue;
            bool found = false;
            const String target = card["pageId"].as<String>();
            for (size_t i = 0; i < pageCount; ++i) found = found || pageIds[i] == target;
            if (!found) {
                error = String("page-link '") + (card["id"] | "") + "' has an invalid pageId";
                return false;
            }
        }
    }
    if (normalized.overflowed() || measureJson(normalized) > MAX_CONFIG_BYTES) {
        error = "Normalized panel configuration is too large";
        return false;
    }
    return true;
}

String ScreenPanelManager::ruleFingerprint(const PeriphExecRule& rule) {
    uint32_t hash = 2166136261UL;
    auto add = [&hash](const String& value) {
        for (size_t i = 0; i < value.length(); ++i) {
            hash ^= static_cast<uint8_t>(value.charAt(i));
            hash *= 16777619UL;
        }
        hash ^= 0xFF;
        hash *= 16777619UL;
    };
    add(rule.id);
    add(rule.allowPanelControl ? "1" : "0");
    for (const auto& action : rule.actions) {
        add(String(action.actionType));
        add(action.targetPeriphId);
        add(action.actionValue);
        add(action.useReceivedValue ? "1" : "0");
        add(String(action.syncDelayMs));
    }
    char buffer[9];
    snprintf(buffer, sizeof(buffer), "%08lx", static_cast<unsigned long>(hash));
    return String(buffer);
}

bool ScreenPanelManager::validateMigrationControl(const PeriphExecRule& rule,
                                                  JsonObjectConst card, String& error) {
    if (!rule.enabled || !panelSafeRule(rule)) { error = "MIGRATION_PANEL_RULE_UNSAFE"; return false; }
    PanelNumericConstraints numeric;
    const PanelRuleInputKind kind = resolvePanelRuleInputKind(rule, &numeric);
    if (!validatePanelControlInput(kind, String(card["visualType"] | ""), error)) return false;
    if (kind == PanelRuleInputKind::NUMBER &&
        ((numeric.integerOnly && (card["precision"] | 0) != 0) ||
         (numeric.bounded && (card["rangeMin"].as<double>() < numeric.minimum ||
                              card["rangeMax"].as<double>() > numeric.maximum)))) {
        error = "MIGRATION_PANEL_RANGE_INVALID"; return false;
    }
    const String expected = ruleFingerprint(rule);
    if (expected.length() != 8 || expected != (card["bindingFingerprint"] | "")) {
        error = "MIGRATION_PANEL_BINDING_CHANGED"; return false;
    }
    return true;
}

bool ScreenPanelManager::validateAndBindReferences(JsonDocument& normalized,
                                                   String& error) const {
    const char* displayRef = normalized["displayRef"] | "";
    if (displayRef[0]) {
        PeripheralConfig display;
        if (!PeripheralManager::getInstance().getPeripheralSnapshot(displayRef, display) ||
            !display.enabled || display.type != PeripheralType::SCREEN_DISPLAY) {
            error = "displayRef does not reference a configured display";
            return false;
        }
    }

    for (JsonObject page : normalized["pages"].as<JsonArray>()) {
        for (JsonObject card : page["cards"].as<JsonArray>()) {
            const String kind = card["kind"] | "";
            auto validateSource = [&](const String& sourceRef) -> bool {
                if (knownSystemSource(sourceRef) || knownLocalSource(sourceRef)) return true;
#if FASTBEE_ENABLE_REMOTE_RESOURCES
                JsonDocument value;
                if (FastBee::RemoteResourceManager::instance().getValue(
                        sourceRef, value.to<JsonObject>())) return true;
                // Cold start: accept sources declared by the active
                // configuration even before the first fetch lands.
                if (FastBee::RemoteResourceManager::instance().knowsConfiguredSource(
                        sourceRef)) return true;
#endif
                error = String("Unknown sourceRef '") + sourceRef + "'";
                return false;
            };
            if (!card["sourceRef"].isNull() &&
                !(kind == "weather" && String(card["sourceRef"] | "").isEmpty()) &&
                !validateSource(card["sourceRef"].as<String>())) return false;
            const String visual = card["visualType"] | "";
            if (visual == "gauge" || visual == "line" || visual == "bar") {
                String unit;
                const String requested = card["unit"] | "";
                if (!panelNumericSourceUnit(String(card["sourceRef"] | ""), unit) ||
                    (!requested.isEmpty() && !unit.isEmpty() && requested != unit)) {
                    error = String("Numeric source or unit mismatch for card ") + String(card["id"] | "");
                    return false;
                }
            }
            String seriesUnit;
            size_t seriesIndex = 0;
            for (JsonVariant source : card["sourceRefs"].as<JsonArray>()) {
                if (!validateSource(source.as<String>())) return false;
                String unit;
                if (!panelNumericSourceUnit(source.as<String>(), unit) ||
                    (seriesIndex && unit != seriesUnit)) {
                    error = "Bar sources must be numeric and use the same unit";
                    return false;
                }
                seriesUnit = unit;
                ++seriesIndex;
            }
            if (kind != "control") continue;

            String controlRef = card["controlRef"] | "";
            if (controlRef.isEmpty()) continue;  // Inert unbound template.
#if FASTBEE_ENABLE_CHASSIS && FASTBEE_ENABLE_PCNT && (FASTBEE_ENABLE_MOTOR_CLOSED_LOOP || FASTBEE_ENABLE_ODOMETRY) && FASTBEE_ENABLE_SCREEN_UI
            if (controlRef == "robot.hold") {
                // A saved card is only a draft. Never give the generic action
                // dispatcher a rule alias or an authorization to drive.
                if (visual != "action" || card["title"] != "按住驾驶" || card["requireConfirmation"] != true) {
                    error = "Robot driving requires a confirmed hold-to-drive button";
                    return false;
                }
                card.remove("bindingFingerprint");
                continue;
            }
#endif
            if (String(card["visualType"] | "") == "motor") {
                if (!MotorControlService::instance().validReference(controlRef)) {
                    error = "Motor binding is unavailable or changed"; return false;
                }
                continue;
            }
            if (!controlRef.startsWith("rule.")) {
                error = "controlRef must reference an explicitly panel-enabled execution rule";
                return false;
            }
            const String ruleId = controlRef.substring(5);
            PeriphExecRule rule;
            if (!PeriphExecManager::getInstance().getRuleSnapshot(ruleId, rule)) {
                error = String("Unknown control rule '") + ruleId + "'";
                return false;
            }
            if (!rule.enabled || !panelSafeRule(rule)) {
                error = String("Control rule '") + ruleId + "' is not panel-safe";
                return false;
            }
            PanelNumericConstraints numeric;
            const PanelRuleInputKind inputKind = resolvePanelRuleInputKind(rule, &numeric);
            if (!validatePanelControlInput(inputKind,
                                           String(card["visualType"] | ""), error)) return false;
            if (inputKind == PanelRuleInputKind::NUMBER) {
                const uint8_t precision = card["precision"] | 0;
                const double minimum = card["rangeMin"].as<double>();
                const double maximum = card["rangeMax"].as<double>();
                if ((numeric.integerOnly && precision != 0) ||
                    (numeric.bounded &&
                     (minimum < numeric.minimum || maximum > numeric.maximum))) {
                    error = "Numeric control range or precision is incompatible with its rule";
                    return false;
                }
            }
            const String fingerprint = ruleFingerprint(rule);
            if (!card["bindingFingerprint"].isNull() &&
                String(card["bindingFingerprint"] | "") != fingerprint) {
                error = String("Control binding changed for card ") + String(card["id"] | "");
                return false;
            }
            card["bindingFingerprint"] = fingerprint;
        }
    }
    return true;
}

bool ScreenPanelManager::validateCandidate(JsonVariantConst submitted, JsonDocument& normalized,
                                           String& error) const {
    if (!validateConfig(submitted, normalized, error) ||
        !validateAndBindReferences(normalized, error)) return false;
    // Measure the same wrapper as writeEnvelope without allocating a second layout.
    JsonDocument wrapper;
    wrapper["storageVersion"] = 1;
    wrapper["touchUiMigration"] = 2;
    wrapper["revision"] = revision() + 1;
    wrapper["config"] = nullptr;
    size_t assetBytes = 0;
#if FASTBEE_SCREEN_DESKTOP_EDIT
    for (JsonObjectConst page : normalized["pages"].as<JsonArrayConst>())
        if (!page["photo"].isUnbound()) assetBytes = 19;  // ,"photo": + up to ten decimal digits
#endif
    if (wrapper.overflowed() || normalized.overflowed() ||
        measureJson(wrapper) - 4 + measureJson(normalized) + assetBytes > MAX_CONFIG_BYTES) {
        error = "Screen panel storage capacity exceeded";
        return false;
    }
    return true;
}

ScreenPanelManager::SaveResult ScreenPanelManager::saveConfig(
    JsonVariantConst submitted, uint32_t expectedRevision, String& error) {
    if (!_initialized && !initialize()) {
        error = "Screen panel manager is unavailable";
        return SaveResult::STORAGE_ERROR;
    }

    JsonDocument normalized;
    if (!validateCandidate(submitted, normalized, error)) {
        return SaveResult::INVALID_CONFIG;
    }

    String serialized;
    const size_t serializedSize = measureJson(normalized);
    String nextDisplayRef;
    const JsonString displayRef = normalized["displayRef"].as<JsonString>();
    if (normalized.overflowed() || serializedSize > MAX_CONFIG_BYTES ||
        !serialized.reserve(serializedSize) || serializeJson(normalized, serialized) != serializedSize ||
        serialized.length() != serializedSize ||
        !FastBee::copyCheckedText(nextDisplayRef, displayRef.c_str(), displayRef.size(), MAX_CONFIG_BYTES)) {
        error = "Unable to prepare screen panel configuration";
        return SaveResult::STORAGE_ERROR;
    }
    bool displayChanged = false;
    {
        PanelLock lock(_mutex);
        if (!lock.locked()) {
            error = "Screen panel configuration is busy";
            return SaveResult::BUSY;
        }
        if (expectedRevision != _revision) {
            error = "Screen panel configuration revision conflict";
            return SaveResult::REVISION_CONFLICT;
        }
        if (_revision == UINT32_MAX) {
            error = "Screen panel configuration revision exhausted";
            return SaveResult::REVISION_CONFLICT;
        }
#if FASTBEE_ENABLE_SCREEN_UI && defined(ARDUINO_ARCH_ESP32)
        PanelLayoutSize size;
        ScreenPanelStorage trial;
        if (!size.measure(normalized["pages"].as<JsonArrayConst>()) ||
            !reservePanelLayout(trial, size.bytes())) {
            error = "SCREEN_SNAPSHOT_ALLOCATION_FAILED";
            return SaveResult::STORAGE_ERROR;
        }
#endif
        const uint32_t nextRevision = _revision + 1;
        bool activeFound = false;
        for (JsonObjectConst page : normalized["pages"].as<JsonArrayConst>()) {
            activeFound = activeFound || !strcmp(_activePageId, page["id"] | "");
        }
        const JsonString homePage = normalized["settings"]["homePageId"].as<JsonString>();
        if (!activeFound && (!homePage.c_str() || !homePage.size() || homePage.size() >= sizeof(_activePageId))) {
            error = "Unable to prepare screen panel page";
            return SaveResult::STORAGE_ERROR;
        }
        // Keep the revision check, durable write and in-memory publication in
        // one critical section so concurrent editors cannot both commit the
        // same expected revision.
        if (!writeEnvelope(normalized.as<JsonVariantConst>(), nextRevision)) {
            error = "Failed to persist screen panel configuration";
            return SaveResult::STORAGE_ERROR;
        }
#if FASTBEE_ENABLE_SCREEN_UI && defined(ARDUINO_ARCH_ESP32)
        _snapshotPayloadBytes.store(size.bytes());
#endif
        if (!_configJson.isEmpty()) _configJson = std::move(serialized);
        _revision = nextRevision;
        FastBee::ScreenOutputIdentity::publish(nextRevision);
        _persisted = true;
        _recoveredFromBackup = false;
        displayChanged = _displayRef != nextDisplayRef;
        _displayRef = std::move(nextDisplayRef);
        _applied = false;
        _restartRequired = false;
        _applicationError = "";
        if (!activeFound) memcpy(_activePageId, homePage.c_str(), homePage.size() + 1);
    }
#if FASTBEE_ENABLE_SCREEN_UI
    auto& runtime = FastBee::Screen::ScreenRuntime::instance();
    if (displayChanged) {
        String stopError;
        const bool stopped = runtime.stop(&stopError);
        reportApplication(false, true,
                          stopped ? String("SCREEN_DISPLAY_RESTART_REQUIRED")
                                  : stopError);
    } else if (runtime.running()) {
        runtime.requestRefresh();  // Wait for the renderer to acknowledge this revision.
    }
#endif
    error = "";
    return SaveResult::SAVED;
}

bool ScreenPanelManager::queueSetting(const String& key, uint32_t value, String& error,
                                       const FastBee::Screen::AppSwap* move) {
    const bool valid = (key == "brightnessPercent" && value <= 100) ||
        (key == "idleSleepSeconds" && value <= 86400) ||
        (key == "touchBeepEnabled" && value <= 1) ||
        (key == "controlConfirmIdleSeconds" && value >= 15 && value <= 600);
#if FASTBEE_SCREEN_DESKTOP_EDIT
    using FastBee::Screen::EditResult;
    const bool accepted = move ? key.isEmpty() && move->revision : valid;
#else
    const bool accepted = valid && !move;
#endif
    if (!accepted) {
        error = "Invalid screen setting";
        return false;
    }
#if defined(ARDUINO_ARCH_ESP32)
    struct PendingSettings {
        SemaphoreHandle_t mutex = xSemaphoreCreateMutex();
        TaskHandle_t task = nullptr;
        uint32_t revision = 0, changedAt = 0;
#if FASTBEE_SCREEN_DESKTOP_EDIT
        FastBee::Screen::AppSwap swap{};
#endif
        int brightness = -1, sleep = -1, beep = -1, confirmIdle = -1;
    };
    static PendingSettings pending;
    if (!pending.mutex || xSemaphoreTake(pending.mutex, 0) != pdTRUE) { error = "Screen settings busy"; return false; }
#if FASTBEE_SCREEN_DESKTOP_EDIT
    // Never coalesce edits with pending settings, or advance an edit to a
    // revision it did not preview. Busy keeps the draft for explicit retry.
    if ((move && pending.task) || pending.swap.revision) {
        xSemaphoreGive(pending.mutex);
        error = "Screen settings busy";
        return false;
    }
    if (move) {
        pending.swap = *move;
        pending.revision = move->revision;
        _editResult.store(EditResult::Pending);
    } else
#endif
    {
        if (pending.revision != revision()) {
            pending.brightness = pending.sleep = pending.beep = pending.confirmIdle = -1;
        }
        pending.revision = revision();
        pending.changedAt = millis();
        if (key == "brightnessPercent") pending.brightness = value;
        else if (key == "idleSleepSeconds") pending.sleep = value;
        else if (key == "touchBeepEnabled") pending.beep = value;
        else pending.confirmIdle = value;
    }
    if (!pending.task) {
        auto save = [](void* arg) {
            auto& job = *static_cast<PendingSettings*>(arg);
            for (;;) {
                vTaskDelay(pdMS_TO_TICKS(100));
                if (xSemaphoreTake(job.mutex, pdMS_TO_TICKS(100)) != pdTRUE) continue;
#if FASTBEE_SCREEN_DESKTOP_EDIT
                if (job.swap.revision) {
                    const auto swap = job.swap;
                    xSemaphoreGive(job.mutex);
                    auto& manager = ScreenPanelManager::instance();
                    EditResult result = EditResult::Failed;
                    // Destroy the JSON and String before deleting this FreeRTOS task.
                    {
                        JsonDocument config;
                        uint32_t actual;
                        bool persisted;
                        String reason;
                        if (manager.copyConfig(config, actual, persisted)) {
                            if (actual != swap.revision) result = EditResult::Conflict;
                            else if (FastBee::Screen::applyAppSwap(config, swap)) {
                                const auto status = manager.saveConfig(config.as<JsonVariantConst>(), actual, reason);
                                if (status == SaveResult::SAVED) result = EditResult::Saved;
                                if (status == SaveResult::REVISION_CONFLICT) result = EditResult::Conflict;
                            }
                        }
                    }
                    xSemaphoreTake(job.mutex, portMAX_DELAY);
                    job.swap = {};
                    job.task = nullptr;
                    manager._editResult.store(result);
                    xSemaphoreGive(job.mutex);
                    vTaskDelete(nullptr);
                    return;
                }
#endif
                if (millis() - job.changedAt < 2000U) { xSemaphoreGive(job.mutex); continue; }
                const int brightness = job.brightness, sleep = job.sleep, beep = job.beep, confirmIdle = job.confirmIdle;
                const uint32_t expected = job.revision;
                job.brightness = -1; job.sleep = -1; job.beep = -1; job.confirmIdle = -1;
                xSemaphoreGive(job.mutex);
                const bool saved = [=]() {
                    JsonDocument config; uint32_t actual; bool persisted; String saveError;
                    auto& manager = ScreenPanelManager::instance();
                    bool saved = manager.copyConfig(config, actual, persisted) && actual == expected;
                    if (saved) {
                        if (brightness >= 0) config["settings"]["brightnessPercent"] = brightness;
                        if (sleep >= 0) config["settings"]["idleSleepSeconds"] = sleep;
                        if (beep >= 0) config["settings"]["touchBeepEnabled"] = beep != 0;
                        if (confirmIdle >= 0) config["settings"]["controlConfirmIdleSeconds"] = confirmIdle;
                        saved = manager.saveConfig(config.as<JsonVariantConst>(), expected, saveError) == SaveResult::SAVED;
                    }
                    if (!saved) manager.reportApplication(false, false, saveError.isEmpty() ? "SCREEN_SETTING_REVISION_CONFLICT" : saveError);
                    return saved;
                }();
                xSemaphoreTake(job.mutex, portMAX_DELAY);
                if (job.brightness < 0 && job.sleep < 0 && job.beep < 0 && job.confirmIdle < 0) {
                    job.task = nullptr; xSemaphoreGive(job.mutex); vTaskDelete(nullptr); return;
                }
                // Only advance edits made while our own save was in flight.
                if (saved && job.revision == expected) job.revision = expected + 1;
                xSemaphoreGive(job.mutex);
            }
        };
        if (xTaskCreate(save, "screen_settings", 6144, &pending, 1, &pending.task) != pdPASS) {
#if FASTBEE_SCREEN_DESKTOP_EDIT
            if (move) {
                pending.swap = {};
                _editResult.store(EditResult::Failed);
            }
#endif
            pending.task = nullptr; pending.brightness = -1; pending.sleep = -1; pending.beep = -1; pending.confirmIdle = -1;
            xSemaphoreGive(pending.mutex); error = "Screen settings worker unavailable"; return false;
        }
    }
    xSemaphoreGive(pending.mutex); error = ""; return true;
#else
    (void)key; (void)value; error = "Screen settings worker unavailable"; return false;
#endif
}

bool ScreenPanelManager::writeEnvelope(JsonVariantConst config,
                                       uint32_t revision) const {
    JsonDocument envelope;
    envelope["storageVersion"] = 1;
    envelope["touchUiMigration"] = 2;
    envelope["revision"] = revision;
    envelope["config"].set(config);
#if FASTBEE_SCREEN_DESKTOP_EDIT
    // One atomic rename covers both the resource and its page reference.
    // V1 readers reject V2 before attempting a migration.
    for (JsonObject page : envelope["config"]["pages"].as<JsonArray>()) {
        if (page["photo"].isUnbound()) continue;
        uint32_t id;
        if (!envelope["photo"].isUnbound() || !readPhoto(page["photo"], nullptr, &id)) return false;
        envelope["storageVersion"] = page["photo"].as<JsonString>().size() == ScreenPhoto::LENGTH ? 2 : 3;
        envelope["photo"].set(page["photo"]);
        page["photo"] = id;
    }
#endif
    if (envelope.overflowed() || measureJson(envelope) > MAX_CONFIG_BYTES) return false;

    const String path = CONFIG_FILE;
    const String tmp = path + ".tmp";
    const String backup = path + ".bak";
    if (!LittleFS.exists("/config") && !LittleFS.mkdir("/config")) return false;
    if (LittleFS.exists(tmp)) LittleFS.remove(tmp);
    File file = LittleFS.open(tmp, FILE_WRITE);
    if (!file) return false;
    const size_t expected = measureJson(envelope);
    const size_t written = serializeJson(envelope, file);
    file.flush();
    file.close();
    if (written != expected) {
        LittleFS.remove(tmp);
        return false;
    }
    File verifyFile = LittleFS.open(tmp, FILE_READ);
    JsonDocument verify;
    const bool valid = verifyFile && verifyFile.size() == expected && !deserializeJson(verify, verifyFile) &&
                       verify.as<JsonVariantConst>() == envelope.as<JsonVariantConst>();
    if (verifyFile) verifyFile.close();
    if (!valid) {
        LittleFS.remove(tmp);
        return false;
    }

    const bool hadPrimary = LittleFS.exists(path);
    // Recovery must never rotate a corrupt primary over the only valid .bak.
    // Preserve both originals until the explicit replacement is verified.
    if (hadPrimary && _recoveredFromBackup) {
        const String damaged = path + ".invalid";
        if (damaged.isEmpty() || !LittleFS.exists(backup) || LittleFS.exists(damaged) ||
            !LittleFS.rename(path, damaged)) {
            LittleFS.remove(tmp);
            return false;
        }
        if (LittleFS.rename(tmp, path)) return true;
        LittleFS.rename(damaged, path);
        LittleFS.remove(tmp);
        return false;
    }
    if (hadPrimary && LittleFS.exists(backup) && !LittleFS.remove(backup)) {
        LittleFS.remove(tmp);
        return false;
    }
    if (hadPrimary && !LittleFS.rename(path, backup)) {
        LittleFS.remove(tmp);
        return false;
    }
    if (LittleFS.rename(tmp, path)) return true;
    if (hadPrimary) LittleFS.rename(backup, path);
    LittleFS.remove(tmp);
    return false;
}

static bool supportsTouchFeedback(const FastBee::Screen::ScreenSystemActionCapabilities& caps) {
#if FASTBEE_ENABLE_AUDIO
    if (caps.displayReady && caps.touchReady && FastBee::AudioService::instance().acceptsTones()) return true;
#endif
    return caps.buzzer;
}

void ScreenPanelManager::appendCapabilities(JsonObject out) const {
    FastBee::Screen::ScreenSystemActionCapabilities actionCapabilities{};
#if FASTBEE_ENABLE_SCREEN_UI
    actionCapabilities =
        FastBee::Screen::ScreenRuntime::instance().systemActionCapabilities();
#endif
    FastBee::setFixedJsonField(out, "schemaVersion", 1);
    FastBee::setFixedJsonField(out, "maxPages", ScreenPanelSnapshot::MAX_PAGES);
    FastBee::setFixedJsonField(out, "maxCards", ScreenPanelSnapshot::MAX_CARDS);
    FastBee::setFixedJsonField(out, "maxHistorySamples", ScreenPanelSnapshot::MAX_HISTORY);
    FastBee::setFixedJsonField(out, "maxSourcesPerCard", 4);
    FastBee::setFixedJsonField(out, "templates", true);
#if (FASTBEE_BOARD_OSPTEK_4PRO || FASTBEE_RGB_REQUIRE_BOUNCE) && FASTBEE_ENABLE_SCREEN_UI && FASTBEE_ENABLE_MODBUS && FASTBEE_ENABLE_REMOTE_RESOURCES
#if FASTBEE_ENABLE_AUDIO && FASTBEE_ENABLE_VOICE_CHAT
    FastBee::setFixedJsonField(out, "fourPageTemplate", "voice");
#else
    FastBee::setFixedJsonField(out, "fourPageTemplate", "status");
#endif
#endif
    FastBee::setFixedJsonField(out, "canvas", true);
    FastBee::setFixedJsonField(out, "palette", FASTBEE_ENABLE_SCREEN_UI != 0);
    FastBee::setFixedJsonField(out, "photo", FASTBEE_SCREEN_DESKTOP_EDIT != 0);
#if FASTBEE_SCREEN_DESKTOP_EDIT
    FastBee::setFixedJsonField(out, "photoWidth", panelPhotoWidth());
#endif
    FastBee::setFixedJsonField(out, "desktopEdit", FASTBEE_SCREEN_DESKTOP_EDIT != 0);
    FastBee::setFixedJsonField(out, "compactNavigation", true);
#if FASTBEE_ENABLE_VOICE_CHAT
    FastBee::setFixedJsonField(out, "voiceChatCompiled", true);
#endif
    FastBee::setFixedJsonField(out, "pixelArt", FASTBEE_ENABLE_SCREEN_UI != 0);
    FastBee::setFixedJsonField(out, "motorControls", FASTBEE_ENABLE_MODBUS != 0);
    FastBee::setFixedJsonField(out, "touchSettings", true);
    FastBee::setFixedJsonField(out, "charts", true);
    FastBee::setFixedJsonField(out, "systemRestart", actionCapabilities.restart);
    FastBee::setFixedJsonField(out, "brightness", actionCapabilities.brightness);
    FastBee::setFixedJsonField(out, "brightnessContinuous", actionCapabilities.brightnessContinuous);
#if FASTBEE_BOARD_OSPTEK_4PRO
    FastBee::setFixedJsonField(out, "brightnessSoftware", true);
#endif
    FastBee::setFixedJsonField(out, "minVisibleBrightnessPercent", actionCapabilities.minVisibleBrightnessPercent);
    FastBee::setFixedJsonField(out, "sleep", actionCapabilities.sleep);
    FastBee::setFixedJsonField(out, "touchWake", actionCapabilities.touchWake);
    FastBee::setFixedJsonField(out, "buzzer", actionCapabilities.buzzer);
    const bool touchFeedback = supportsTouchFeedback(actionCapabilities);
    FastBee::setFixedJsonField(out, "touchBeep", touchFeedback);
    FastBee::setFixedJsonField(out, "displayReady", actionCapabilities.displayReady);
    FastBee::setFixedJsonField(out, "touchConfigured", actionCapabilities.touchConfigured);
    FastBee::setFixedJsonField(out, "touchReady", actionCapabilities.touchReady);
    FastBee::setFixedJsonField(out, "touchError", actionCapabilities.touchError);
    FastBee::setFixedJsonField(out, "controlConfirmIdle", FASTBEE_ENABLE_SCREEN_UI != 0);
    FastBee::setFixedJsonField(out, "maxBottomNavPages", ScreenPanelSnapshot::MAX_BOTTOM_NAV_PAGES);
    JsonObject disabledReasons = out["disabledReasons"].to<JsonObject>();
    String interactionReason;
    if (!FASTBEE_ENABLE_SCREEN_UI) interactionReason = "当前固件未启用屏幕运行时";
    else if (!actionCapabilities.displayReady) interactionReason = "显示设备尚未就绪，请检查显示外设";
    else if (!actionCapabilities.touchConfigured) interactionReason = "未配置触摸控制器，请检查显示外设";
    else if (!actionCapabilities.touchReady) {
        interactionReason = "触摸控制器未就绪，正在重试";
        if (actionCapabilities.touchError[0]) interactionReason += String("（") + actionCapabilities.touchError + "）";
    }
    if (!actionCapabilities.brightness) FastBee::setFixedJsonField(disabledReasons, "brightness", interactionReason.isEmpty() ? String("当前硬件不支持亮度调节") : interactionReason);
    if (!actionCapabilities.brightnessContinuous) disabledReasons["brightnessContinuous"] = disabledReasons["brightness"];
    if (actionCapabilities.brightness && !actionCapabilities.brightnessContinuous) FastBee::setFixedJsonField(disabledReasons, "brightnessContinuous", "仅支持背光开关");
    if (!actionCapabilities.sleep) FastBee::setFixedJsonField(disabledReasons, "sleep", interactionReason.isEmpty() ? String("当前硬件不支持自动息屏") : interactionReason);
    if (!actionCapabilities.touchWake) FastBee::setFixedJsonField(disabledReasons, "touchWake", interactionReason);
    if (!actionCapabilities.buzzer) FastBee::setFixedJsonField(disabledReasons, "buzzer", interactionReason.isEmpty() ? String("显示外设未配置可用的蜂鸣器") : interactionReason);
#if FASTBEE_ENABLE_AUDIO
    if (!touchFeedback) FastBee::setFixedJsonField(disabledReasons, "touchBeep",
        interactionReason.isEmpty() ? String("请在功能配置中检查音频提示音的启用和资源状态") : interactionReason);
#endif
    if (!actionCapabilities.restart) FastBee::setFixedJsonField(disabledReasons, "systemRestart", interactionReason);
    if (!(FASTBEE_ENABLE_MODBUS != 0)) FastBee::setFixedJsonField(disabledReasons, "motorControls", "当前固件不支持电机控制");
    JsonArray systemActions = out["systemActions"].to<JsonArray>();
#if FASTBEE_JC_V3_APP
    if (actionCapabilities.displayReady && actionCapabilities.touchReady) systemActions.add("jc-snapshot");
#endif
    if (actionCapabilities.brightness) systemActions.add("brightness");
    if (actionCapabilities.sleep) { systemActions.add("sleep"); systemActions.add("sleep-time"); }
    if (touchFeedback) systemActions.add("touch-beep");
#if (FASTBEE_BOARD_OSPTEK_4PRO || FASTBEE_JC_V3_APP) && FASTBEE_ENABLE_AUDIO
    if (actionCapabilities.displayReady && actionCapabilities.touchReady &&
        FastBee::AudioService::instance().enabled()) systemActions.add("volume");
#endif
#if FASTBEE_ENABLE_AUDIO
    if (actionCapabilities.displayReady && actionCapabilities.touchReady &&
        FastBee::AudioService::instance().acceptsTones()) systemActions.add("local-audio");
#endif
#if FASTBEE_ENABLE_VOICE_CHAT
    if (actionCapabilities.displayReady && actionCapabilities.touchReady &&
        FastBee::RuntimeFeatureManager::instance().shouldEnable("voiceChat") &&
        FastBee::AudioService::instance().enabled()) systemActions.add("voice-chat");
#endif
    if (FASTBEE_ENABLE_SCREEN_UI) systemActions.add("confirm-idle");
    if (actionCapabilities.buzzer) systemActions.add("buzzer");
    if (actionCapabilities.restart) systemActions.add("restart");
    FastBee::setFixedJsonField(out, "requiresUniqueCardIds", true);
    FastBee::setFixedJsonField(out, "allowsOverlap", false);
}

void ScreenPanelManager::appendChoices(JsonArray out) const {
    FastBee::Screen::ScreenSystemActionCapabilities actionCapabilities{};
#if FASTBEE_ENABLE_SCREEN_UI
    actionCapabilities =
        FastBee::Screen::ScreenRuntime::instance().systemActionCapabilities();
#endif
    JsonDocument remoteChoices;
    std::vector<String> seenSources;
    std::vector<String> seenControls;
    seenSources.reserve(32);
    seenControls.reserve(16);

    auto seen = [](const std::vector<String>& values, const String& value) {
        for (const auto& candidate : values) {
            if (candidate == value) return true;
        }
        return false;
    };
    auto addSource = [&](const String& sourceRef, const String& label,
                         const String& type, const String& unit,
                         const char* group, bool available,
                         const String& reason = String()) {
        if (sourceRef.isEmpty() || seen(seenSources, sourceRef)) return;
        seenSources.push_back(sourceRef);
        JsonObject item = out.add<JsonObject>();
        item["id"] = sourceRef;
        item["sourceRef"] = sourceRef;
        item["label"] = label.isEmpty() ? sourceRef : label;
        item["kind"] = type == "weather" ? "weather" : "data";
        item["type"] = type;
        item["unit"] = unit;
        item["group"] = group;
        item["available"] = available;
        if (!reason.isEmpty()) item["reason"] = reason;
    };

    const auto observations = PeriphExecManager::getInstance().getObservationSnapshots();
    for (const auto& observation : observations) {
        if (!observation.bindingValid) continue;
        addSource(observation.sourceRef, observation.label,
                  observation.valueType, observation.unit, "local",
                  observation.quality != ObservationQuality::OFFLINE &&
                      observation.quality != ObservationQuality::ERROR,
                  observation.error);
    }

#if FASTBEE_ENABLE_REMOTE_RESOURCES
    JsonArray remoteSources = remoteChoices["sources"].to<JsonArray>();
    JsonArray ignoredControls = remoteChoices["controls"].to<JsonArray>();
    FastBee::RemoteResourceManager::instance().appendChoices(remoteSources,
                                                             ignoredControls);
    for (JsonObjectConst source : remoteSources) {
        addSource(String(source["sourceRef"] | ""),
                  String(source["label"] | ""),
                  String(source["type"] | "number"),
                  String(source["unit"] | ""),
                  source["group"] | "remote", source["available"] | true,
                  String(source["error"] | ""));
    }
#endif

    const auto rules = PeriphExecManager::getInstance().getAllRules();
    for (const auto& rule : rules) {
        if (!rule.enabled || !panelSafeRule(rule)) continue;
        const String controlRef = String("rule.") + rule.id;
        if (seen(seenControls, controlRef)) continue;
        seenControls.push_back(controlRef);
        PanelNumericConstraints numeric;
        const PanelRuleInputKind inputKind = panelRuleInputKind(
            rule, remoteChoices["controls"].as<JsonArrayConst>(), &numeric);
        JsonObject item = out.add<JsonObject>();
        item["id"] = controlRef;
        item["controlRef"] = controlRef;
        item["label"] = rule.name.isEmpty() ? rule.id : rule.name;
        item["kind"] = "control";
        item["type"] = inputKind == PanelRuleInputKind::BOOLEAN ? "switch" :
                       inputKind == PanelRuleInputKind::NUMBER ? "number" : "action";
        item["group"] = "rule";
        item["available"] = inputKind != PanelRuleInputKind::UNSUPPORTED;
        if (inputKind == PanelRuleInputKind::NUMBER) {
            item["precision"] = numeric.integerOnly ? 0 : 2;
            item["step"] = numeric.integerOnly ? 1 : 0.1;
            if (numeric.bounded) {
                item["rangeMin"] = numeric.minimum;
                item["rangeMax"] = numeric.maximum;
                item["initialValue"] = std::max(numeric.minimum,
                    std::min(numeric.maximum, 0.0));
            } else {
                item["rangeMin"] = 0;
                item["rangeMax"] = 100;
                item["initialValue"] = 0;
            }
        }
        if (inputKind == PanelRuleInputKind::UNSUPPORTED) {
            item["reason"] = "面板暂不支持该规则的输入值，请配置固定值执行动作";
        }
    }

#if FASTBEE_ENABLE_CHASSIS && FASTBEE_ENABLE_PCNT && (FASTBEE_ENABLE_MOTOR_CLOSED_LOOP || FASTBEE_ENABLE_ODOMETRY) && FASTBEE_ENABLE_SCREEN_UI
    {
        JsonObject item = out.add<JsonObject>();
        item["id"] = "robot.hold";
        item["controlRef"] = "robot.hold";
        item["label"] = "按住驾驶";
        item["kind"] = "control";
        item["type"] = "action";
        item["group"] = "robot";
        item["requiresConfirmation"] = true;
    }
#endif
    MotorControlService::instance().appendChoices(out);

    addSource("system.uptime", "运行时间", "number", "s", "system", true);
    addSource("system.freeHeap", "Free heap", "number", "B", "system", true);
    addSource("system.wifiRssi", "Wi-Fi RSSI", "number", "dBm", "system", true);
    addSource("system.network", "Network status", "status", "", "system", true);
#if FASTBEE_ENABLE_CAMERA
    if (FastBee::Camera::compiledSlot()) {
        FastBee::Screen::CameraSources camera;
        for (const auto& source : camera.sources) {
            uint32_t value;
            const auto quality = camera.read(source, esp_timer_get_time() / 1000, value);
            addSource(source.ref, source.label, source.unit ? "number" : "status",
                      source.unit ? source.unit : "", "system", quality == ScreenValueQuality::GOOD);
        }
    }
#endif

    auto addSystemAction = [&](const char* id, const char* label,
                               bool confirmation, bool available,
                               int actionValue = -1, const char* visual = "action") {
        JsonObject item = out.add<JsonObject>();
        item["id"] = String("system.") + id;
        item["label"] = label;
        item["kind"] = "system";
        item["type"] = visual;
        item["visualType"] = visual;
        item["systemActionId"] = id;
        if (actionValue >= 0) item["actionValue"] = actionValue;
        item["requiresConfirmation"] = confirmation;
        item["available"] = available;
        if (!available) {
            item["reason"] =
                "Active display/touch backend does not support this action";
        }
    };

    addSystemAction("brightness", "Set screen brightness", false,
                    actionCapabilities.brightness, 70, "slider");
#if FASTBEE_ENABLE_AUDIO
#if FASTBEE_JC_V3_APP
    addSystemAction("jc-snapshot", "拍照与监控", false, actionCapabilities.displayReady && actionCapabilities.touchReady);
#endif
#if FASTBEE_BOARD_OSPTEK_4PRO || FASTBEE_JC_V3_APP
    addSystemAction("volume", "临时音量", false,
                    actionCapabilities.displayReady && actionCapabilities.touchReady &&
                    FastBee::AudioService::instance().enabled(), -1, "slider");
#endif
    addSystemAction("local-audio", "麦克风本地录放", false,
                    actionCapabilities.displayReady && actionCapabilities.touchReady &&
                    FastBee::AudioService::instance().acceptsTones());
#endif
#if FASTBEE_ENABLE_VOICE_CHAT
    addSystemAction("voice-chat", "AI 语音对话", false,
                    actionCapabilities.displayReady && actionCapabilities.touchReady &&
                    FastBee::RuntimeFeatureManager::instance().shouldEnable("voiceChat") &&
                    FastBee::AudioService::instance().enabled());
#endif
    addSystemAction("sleep-time", "自动息屏", false, actionCapabilities.sleep, -1, "select");
    addSystemAction("touch-beep", "触摸提示音", false, supportsTouchFeedback(actionCapabilities), -1, "switch");
    addSystemAction("confirm-idle", "操作确认间隔", false, FASTBEE_ENABLE_SCREEN_UI != 0, -1, "select");
    addSystemAction("sleep", "Turn screen off", false,
                    actionCapabilities.sleep);

    addSystemAction("restart", "Restart device", true,
                    actionCapabilities.restart);
}

void ScreenPanelManager::appendApplication(JsonObject out) const {
    {
        PanelLock lock(_mutex);
        if (!lock.locked()) return;
        FastBee::setFixedJsonField(out, "persisted", _persisted);
        FastBee::setFixedJsonField(out, "applied", _applied);
        FastBee::setFixedJsonField(out, "restartRequired", _restartRequired);
        FastBee::setFixedJsonField(out, "revision", _revision);
        FastBee::setFixedJsonField(out, "status", !_persisted ? "draft" : _applied ? "applied" :
                        _applicationError.isEmpty() ? "saved" : "apply_failed");
        if (!_applicationError.isEmpty()) FastBee::setFixedJsonField(out, "error", _applicationError);
    }
#if FASTBEE_ENABLE_SCREEN_UI
    auto& runtime = FastBee::Screen::ScreenRuntime::instance();
    JsonObject state = out["runtime"].to<JsonObject>();
    FastBee::setFixedJsonField(state, "running", runtime.running());
    FastBee::setFixedJsonField(state, "sleeping", runtime.sleeping());
    FastBee::setFixedJsonField(state, "allocatedBytes", runtime.allocatedBytes());
    String runtimeError;
    runtime.getLastError(runtimeError);
    if (!runtimeError.isEmpty()) FastBee::setFixedJsonField(state, "error", runtimeError);
    FastBee::setFixedJsonField(state, "internalFreeBytes", heap_caps_get_free_size(MALLOC_CAP_INTERNAL | MALLOC_CAP_8BIT));
    FastBee::setFixedJsonField(state, "internalLargestBytes", heap_caps_get_largest_free_block(MALLOC_CAP_INTERNAL | MALLOC_CAP_8BIT));
    FastBee::setFixedJsonField(state, "psramFreeBytes", heap_caps_get_free_size(MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT));
#endif
}

void ScreenPanelManager::reportApplication(bool applied, bool restartRequired,
                                           const String& error) {
    PanelLock lock(_mutex);
    if (!lock.locked()) return;
    _applied = applied;
    _restartRequired = restartRequired;
    _applicationError = error;
}

void ScreenPanelManager::appendState(JsonObject out) const {
    std::unique_ptr<ScreenPanelSnapshot> snapshot(
        new (std::nothrow) ScreenPanelSnapshot());
    if (!snapshot || !getSnapshot(*snapshot)) {
        FastBee::setFixedJsonField(out, "available", false);
        return;
    }
    FastBee::setFixedJsonField(out, "available", true);
    FastBee::setFixedJsonField(out, "revision", snapshot->revision);
    FastBee::setFixedJsonField(out, "activePageIndex", snapshot->activePageIndex);
    FastBee::setFixedJsonField(out, "brightnessPercent", snapshot->brightnessPercent);
    FastBee::setFixedJsonField(out, "idleSleepSeconds", snapshot->idleSleepSeconds);
    FastBee::setFixedJsonField(out, "touchBeepEnabled", snapshot->touchBeepEnabled);
    FastBee::setFixedJsonField(out, "controlConfirmIdleSeconds", snapshot->controlConfirmIdleSeconds);
    appendPanelClock(out["clock"].to<JsonObject>());
    JsonObject items = out["items"].to<JsonObject>();
    JsonArray cards = out["cards"].to<JsonArray>();
    for (uint8_t i = 0; i < snapshot->cardCount; ++i) {
        const auto& card = snapshot->cards[i];
        JsonObject item = cards.add<JsonObject>();
        // const char[N] is treated as a static literal by ArduinoJson 7.4.
        // This snapshot dies before the response is serialized, so copy text.
        FastBee::setFixedJsonField(item, "id", JsonString(card.id));
        FastBee::setFixedJsonField(item, "sourceRef", JsonString(card.sourceRef));
        FastBee::setFixedJsonField(item, "controlRef", JsonString(card.controlRef));
        FastBee::setFixedJsonField(item, "value", JsonString(card.value));
        FastBee::setFixedJsonField(item, "unit", JsonString(card.unit));
        FastBee::setFixedJsonField(item, "quality", qualityName(card.quality));
        FastBee::setFixedJsonField(item, "error", JsonString(card.error));
        FastBee::setFixedJsonField(item, "updatedMs", card.updatedMs);
        FastBee::setFixedJsonField(item, "pending", card.pending);
        FastBee::setFixedJsonField(item, "operationId", card.operationId);
        FastBee::setFixedJsonField(item, "motorSpeed", card.motorSpeed); FastBee::setFixedJsonField(item, "motorPulse", card.motorPulse);
        FastBee::setFixedJsonField(item, "motorPrecision", card.motorPrecision);
        FastBee::setFixedJsonField(item, "motorKnown", card.motorKnown); FastBee::setFixedJsonField(item, "systemActionId", JsonString(card.systemActionId));
        if (card.visualType == ScreenVisualType::MOTOR_CONTROL) {
            FastBee::setFixedJsonField(item, "motorCommandKnown", card.motorCommandKnown); FastBee::setFixedJsonField(item, "motorCommandSuccess", card.motorCommandSuccess);
            FastBee::setFixedJsonField(item, "motorCommandUpdatedMs", card.motorCommandUpdatedMs);
            FastBee::setFixedJsonField(item, "motorReadError", JsonString(card.motorReadError));
            FastBee::setFixedJsonField(item, "motorSoftLimitEnabled", card.motorSoftLimitEnabled);
            FastBee::setFixedJsonField(item, "motorReferenceKnown", card.motorReferenceKnown);
            FastBee::setFixedJsonField(item, "motorStationaryConfirmed", card.motorStationaryConfirmed);
            FastBee::setFixedJsonField(item, "motorForwardReady", card.motorForwardReady); FastBee::setFixedJsonField(item, "motorReverseReady", card.motorReverseReady);
        }
        FastBee::setFixedJsonField(item, "historyCount", card.historyCount);
        FastBee::setFixedJsonField(item, "historyStale", card.historyStale);
        FastBee::setFixedJsonField(item, "historyError", JsonString(card.historyError));
        FastBee::setFixedJsonField(item, "seriesCount", card.seriesCount);

        const char* stateRef = card.controlRef[0] ? card.controlRef : card.sourceRef;
        if (!stateRef[0]) continue;
        JsonObject state = items[stateRef].to<JsonObject>();
        FastBee::setFixedJsonField(state, "cardId", JsonString(card.id));
        FastBee::setFixedJsonField(state, "motorSpeed", card.motorSpeed); FastBee::setFixedJsonField(state, "motorPulse", card.motorPulse);
        FastBee::setFixedJsonField(state, "motorPrecision", card.motorPrecision);
        FastBee::setFixedJsonField(state, "motorKnown", card.motorKnown);
        if (card.visualType == ScreenVisualType::MOTOR_CONTROL) {
            FastBee::setFixedJsonField(state, "motorCommandKnown", card.motorCommandKnown); FastBee::setFixedJsonField(state, "motorCommandSuccess", card.motorCommandSuccess);
            FastBee::setFixedJsonField(state, "motorCommandUpdatedMs", card.motorCommandUpdatedMs);
            FastBee::setFixedJsonField(state, "motorReadError", JsonString(card.motorReadError));
            FastBee::setFixedJsonField(state, "motorSoftLimitEnabled", card.motorSoftLimitEnabled);
            FastBee::setFixedJsonField(state, "motorReferenceKnown", card.motorReferenceKnown);
            FastBee::setFixedJsonField(state, "motorStationaryConfirmed", card.motorStationaryConfirmed);
            FastBee::setFixedJsonField(state, "motorForwardReady", card.motorForwardReady); FastBee::setFixedJsonField(state, "motorReverseReady", card.motorReverseReady);
        }
        FastBee::setFixedJsonField(state, "value", JsonString(card.value));
        FastBee::setFixedJsonField(state, "unit", JsonString(card.unit));
        FastBee::setFixedJsonField(state, "quality", qualityName(card.quality));
        FastBee::setFixedJsonField(state, "error", JsonString(card.error));
        FastBee::setFixedJsonField(state, "updatedMs", card.updatedMs);
        FastBee::setFixedJsonField(state, "pending", card.pending);
        FastBee::setFixedJsonField(state, "operationId", card.operationId);
        FastBee::setFixedJsonField(state, "historyStale", card.historyStale);
        if (card.historyError[0]) FastBee::setFixedJsonField(state, "historyError", JsonString(card.historyError));
        if (card.kind == ScreenCardKind::WEATHER) FastBee::setFixedJsonField(state, "reason", JsonString(card.weatherReason));
        if (card.weatherCondition[0]) {
            FastBee::setFixedJsonField(state, "condition", JsonString(card.weatherCondition));
            if (card.weatherDescription[0])
                FastBee::setFixedJsonField(state, "description", JsonString(card.weatherDescription));
            FastBee::setFixedJsonField(state, "city", JsonString(card.weatherCity));
            if (card.hasWeatherTemperature) {
                FastBee::setFixedJsonField(state, "temperature", card.weatherTemperature);
            }
        }
        if (card.seriesCount) {
            JsonArray series = state["series"].to<JsonArray>();
            for (uint8_t seriesIndex = 0; seriesIndex < card.seriesCount;
                 ++seriesIndex) {
                const auto& source = card.series[seriesIndex];
                JsonObject seriesItem = series.add<JsonObject>();
                FastBee::setFixedJsonField(seriesItem, "sourceRef", JsonString(source.sourceRef));
                FastBee::setFixedJsonField(seriesItem, "label", JsonString(source.label));
                FastBee::setFixedJsonField(seriesItem, "unit", JsonString(source.unit));
                FastBee::setFixedJsonField(seriesItem, "value", JsonString(source.value));
                FastBee::setFixedJsonField(seriesItem, "quality", qualityName(source.quality));
                FastBee::setFixedJsonField(seriesItem, "updatedMs", source.updatedMs);
            }
            // Per-card series remain distinct when two charts share a primary
            // source but compare different additional sources.
            item["series"] = series;
        }
    }
}

namespace {

#if defined(ARDUINO_ARCH_ESP32) && FASTBEE_USE_PSRAM
class PanelSnapshotJsonAllocator : public ArduinoJson::Allocator {
public:
    void* allocate(size_t bytes) override {
        return heap_caps_malloc(bytes, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
    }
    void deallocate(void* memory) override { heap_caps_free(memory); }
    void* reallocate(void* memory, size_t bytes) override {
        return heap_caps_realloc(memory, bytes, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
    }
};
#endif

void overlayPanelPalette(JsonVariantConst colors, ScreenPanelPalette& out) {
    if (colors.isNull()) return;
    if (panelColor565(colors["background"], out.background)) out.mask |= ScreenPanelPalette::BACKGROUND;
    if (panelColor565(colors["card"], out.card)) out.mask |= ScreenPanelPalette::CARD;
    if (panelColor565(colors["text"], out.text)) out.mask |= ScreenPanelPalette::TEXT;
    if (panelColor565(colors["accent"], out.accent)) out.mask |= ScreenPanelPalette::ACCENT;
}

// RSSI belongs to the visible page. Reuse its existing ten points without
// registering a peripheral history source or persisting signal measurements.
void refreshSignalTrend(const ScreenPanelCardSnapshot& previous, ScreenPanelCardSnapshot& next) {
    if (next.quality != ScreenValueQuality::GOOD || !next.value[0]) return;
    const long dbm = strtol(next.value, nullptr, 10);
    if (dbm >= 0 || dbm < -127) return;
    uint32_t sequence = 1;
    if (previous.historyCount) {
        const auto& last = previous.history[previous.historyCount - 1];
        const uint32_t elapsed = next.updatedMs - last.uptimeMs;
        sequence = last.sequence + 1;
        if (!sequence) sequence = 1;
        // Don't join two sessions separated by a long gap off the page.
        if (elapsed < 10000U) {
            const size_t start = elapsed >= 2000U && previous.historyCount == next.history.size() ? 1 : 0;
            for (size_t i = start; i < previous.historyCount; ++i)
                next.history[next.historyCount++] = previous.history[i];
            if (elapsed < 2000U) return;
        }
    }
    auto& point = next.history[next.historyCount++];
    point.value = dbm;
    point.sequence = sequence;
    point.uptimeMs = next.updatedMs;
}

JsonDocument makePanelSnapshotDocument(bool persistent) {
#if defined(ARDUINO_ARCH_ESP32) && FASTBEE_USE_PSRAM
    static PanelSnapshotJsonAllocator allocator;
    if (persistent) return JsonDocument(&allocator);
#else
    (void)persistent;
#endif
    return JsonDocument();
}

template <typename T>
void updatePanelSnapshotField(T& destination, const T& value) {
    // The destination normally lives in PSRAM. Comparing before copying keeps
    // unchanged cards from generating continuous external-memory writebacks.
    if (memcmp(&destination, &value, sizeof(T)) != 0) {
        memcpy(&destination, &value, sizeof(T));
    }
}

void updatePanelDynamicFields(ScreenPanelCardSnapshot& out,
                              const ScreenPanelCardSnapshot& fresh) {
    updatePanelSnapshotField(out.motorSpeed, fresh.motorSpeed);
    updatePanelSnapshotField(out.motorPrecision, fresh.motorPrecision);
    updatePanelSnapshotField(out.motorPulse, fresh.motorPulse);
    updatePanelSnapshotField(out.motorKnown, fresh.motorKnown);
    updatePanelSnapshotField(out.motorCommandKnown, fresh.motorCommandKnown);
    updatePanelSnapshotField(out.motorCommandSuccess, fresh.motorCommandSuccess);
    updatePanelSnapshotField(out.motorCommandUpdatedMs, fresh.motorCommandUpdatedMs);
    updatePanelSnapshotField(out.motorReadError, fresh.motorReadError);
    updatePanelSnapshotField(out.motorSoftLimitEnabled, fresh.motorSoftLimitEnabled);
    updatePanelSnapshotField(out.motorReferenceKnown, fresh.motorReferenceKnown);
    updatePanelSnapshotField(out.motorStationaryConfirmed, fresh.motorStationaryConfirmed);
    updatePanelSnapshotField(out.motorForwardReady, fresh.motorForwardReady);
    updatePanelSnapshotField(out.motorReverseReady, fresh.motorReverseReady);
    updatePanelSnapshotField(out.unit, fresh.unit);
    updatePanelSnapshotField(out.value, fresh.value);
    updatePanelSnapshotField(out.error, fresh.error);
    updatePanelSnapshotField(out.historyError, fresh.historyError);
    updatePanelSnapshotField(out.weatherCondition, fresh.weatherCondition);
    updatePanelSnapshotField(out.weatherDescription, fresh.weatherDescription);
    updatePanelSnapshotField(out.weatherReason, fresh.weatherReason);
    updatePanelSnapshotField(out.weatherCity, fresh.weatherCity);
    updatePanelSnapshotField(out.quality, fresh.quality);
    updatePanelSnapshotField(out.weatherTemperature, fresh.weatherTemperature);
    updatePanelSnapshotField(out.hasWeatherTemperature, fresh.hasWeatherTemperature);
    updatePanelSnapshotField(out.pending, fresh.pending);
    updatePanelSnapshotField(out.historyStale, fresh.historyStale);
    updatePanelSnapshotField(out.updatedMs, fresh.updatedMs);
    updatePanelSnapshotField(out.operationId, fresh.operationId);
    updatePanelSnapshotField(out.historyCount, fresh.historyCount);
    updatePanelSnapshotField(out.seriesCount, fresh.seriesCount);
    for (size_t i = 0; i < out.history.size(); ++i)
        updatePanelSnapshotField(out.history[i], fresh.history[i]);
    for (size_t i = 0; i < out.series.size(); ++i)
        updatePanelSnapshotField(out.series[i], fresh.series[i]);
}

}  // namespace

ScreenPanelSnapshotCache::ScreenPanelSnapshotCache(bool persistent)
    : _layout(makePanelSnapshotDocument(persistent)) {}

bool ScreenPanelManager::getSnapshot(ScreenPanelSnapshot& out) const {
    // Keep the Web endpoint's existing transient allocation/fallback policy.
    ScreenPanelSnapshotCache cache(false);
    return captureSnapshot(out, cache, false);
}

bool ScreenPanelManager::getActiveSnapshot(ScreenPanelSnapshot& out,
                                          ScreenPanelSnapshotCache& cache) const {
    return captureSnapshot(out, cache, true);
}

struct ScreenPanelManager::SnapshotInput {
    String configJson;
    char activePage[41]{};
    uint32_t revision = 1;
    uint8_t operationLimit = 0;
    std::array<uint32_t, ScreenPanelSnapshot::MAX_CARDS> operationIds{};
    std::array<String, ScreenPanelSnapshot::MAX_CARDS> operationCards{};
    bool restartSaveFailed = false;
    bool rebuild = false;
};

bool ScreenPanelManager::captureSnapshot(ScreenPanelSnapshot& out,
                                         ScreenPanelSnapshotCache& cache,
                                         bool activeOnly) const {
    cache._refreshedCardCount = 0;
    SnapshotInput input;
    {
        PanelLock lock(_mutex);
        if (!lock.locked() || !_initialized) return false;
        input.rebuild = cache._snapshot != &out || cache._revision != _revision;
        if (input.rebuild && !readLayoutLocked(input.configJson)) return false;
        memcpy(input.activePage, _activePageId, sizeof(input.activePage));
        input.revision = _revision;
        for (size_t slot = 0; slot < _operationIds.size(); ++slot) {
            if (!_operationIds[slot]) continue;
            input.operationIds[slot] = _operationIds[slot];
            input.operationCards[slot] = _operationCardIds[slot];
            if (input.operationCards[slot].length() != _operationCardIds[slot].length()) return false;
            input.operationLimit = slot + 1;
        }
        input.restartSaveFailed = _restartSaveFailed;
    }

    if (!getSnapshotImpl(out, cache, activeOnly, input)) {
        // The previous arena still owns its complete frame. Drop any partial
        // parse now so it cannot block the next allocation/recovery attempt.
        if (input.rebuild) cache.invalidate();
        return false;
    }
    if (input.rebuild) {
        if (activeOnly && !input.configJson.isEmpty()) {
            PanelLock lock(_mutex);
            if (lock.locked() && input.revision == _revision && _configJson.isEmpty())
                _configJson = std::move(input.configJson);
        }
        cache._snapshot = &out;
        cache._revision = input.revision;
        ++cache._rebuildCount;
    }
    return true;
}

// Cold layout validation and card/history refresh have large stack frames.
// Keep them disjoint even when the firmware is linked with LTO.
#if defined(__GNUC__)
__attribute__((noinline))
#endif
bool ScreenPanelManager::getSnapshotImpl(ScreenPanelSnapshot& out,
                                        ScreenPanelSnapshotCache& cache,
                                        bool activeOnly, const SnapshotInput& input) const {
    const auto& operationIds = input.operationIds;
    const auto& operationCards = input.operationCards;
    const bool rebuild = input.rebuild;
    if (rebuild) {
        cache.invalidate();
        if (input.configJson.isEmpty()) {
            makeDefaultConfig(cache._layout);
            if (cache._layout.overflowed()) return false;
        } else if (deserializeJson(cache._layout, input.configJson.c_str(), input.configJson.length())) return false;
        if (!rebuildPanelLayout(out, cache._layout["pages"].as<JsonArrayConst>())) return false;
#if FASTBEE_SCREEN_DESKTOP_EDIT
        // Only the manager needs the original bytes for subsequent API reads.
        // Keep just the decoded RGB565 slice in the render cache.
        if (out.photo) cache._layout["pages"][out.photoPage].remove("photo");
#endif
        out.revision = input.revision;
        out.brightnessPercent = cache._layout["settings"]["brightnessPercent"] | 70;
        out.idleSleepSeconds = cache._layout["settings"]["idleSleepSeconds"] | 120;
        out.touchBeepEnabled = cache._layout["settings"]["touchBeepEnabled"] | true;
        out.controlConfirmIdleSeconds = cache._layout["settings"]["controlConfirmIdleSeconds"] | 60;
        copyText(out.homePageId, cache._layout["settings"]["homePageId"] | "home");
        copyText(out.themeId, cache._layout["settings"]["themeId"] | "dark");
        copyText(out.backgroundPresetId,
                 cache._layout["settings"]["background"]["presetId"] | "solid");
        out.bottomNavCount = 0;
        out.compactNavigation = cache._layout["settings"]["compactNavigation"] | false;
        const JsonArrayConst bottomNavIds =
            cache._layout["settings"]["bottomNavPageIds"].as<JsonArrayConst>();
        for (JsonVariantConst nav : bottomNavIds) {
            if (out.bottomNavCount >= ScreenPanelSnapshot::MAX_BOTTOM_NAV_PAGES) break;
            copyText(out.bottomNavPageIds[out.bottomNavCount++], nav | "");
        }
        if (out.bottomNavCount == 0) {
            for (JsonObjectConst page : cache._layout["pages"].as<JsonArrayConst>()) {
                if (out.bottomNavCount >= ScreenPanelSnapshot::MAX_BOTTOM_NAV_PAGES) break;
                copyText(out.bottomNavPageIds[out.bottomNavCount++], page["id"] | "");
            }
        }
        cache._terminalOperations = {};
    }
    const JsonObjectConst config = cache._layout.as<JsonObjectConst>();
    out.activePageIndex = 0;
    uint8_t activeIndex = 0;
    for (JsonObjectConst page : config["pages"].as<JsonArrayConst>()) {
        if (activeIndex >= ScreenPanelSnapshot::MAX_PAGES) break;
        if (!strcmp(input.activePage, page["id"] | "")) {
            out.activePageIndex = activeIndex;
            break;
        }
        ++activeIndex;
    }

    // Action IDs are retained after completion. A persistent screen cache
    // keeps terminal outcomes, so idle screens no longer copy the result list.
    bool needsRecentOperations = false;
    uint8_t operationPageIndex = 0;
    for (JsonObjectConst page : config["pages"].as<JsonArrayConst>()) {
        if (!input.operationLimit) break;
        if (!activeOnly || operationPageIndex == out.activePageIndex) {
            for (JsonObjectConst card : page["cards"].as<JsonArrayConst>()) {
                const char* cardId = card["id"] | "";
                for (size_t slot = 0; slot < input.operationLimit; ++slot) {
                    const uint32_t id = operationIds[slot];
                    if (id && !(id & 0x80000000UL) &&
                        operationCards[slot] == cardId &&
                        cache._terminalOperations[slot].id != id) {
                        needsRecentOperations = true;
                        break;
                    }
                }
                if (needsRecentOperations) break;
            }
        }
        if (needsRecentOperations || (activeOnly && operationPageIndex == out.activePageIndex)) break;
        ++operationPageIndex;
    }
    if (needsRecentOperations) {
        // Cache only terminal outcomes. Release the result vector before
        // fetching observations, histories or remote data for this frame.
        try {
            const auto recentOperations = PeriphExecManager::getInstance().getRecentResults();
            for (size_t slot = 0; slot < input.operationLimit; ++slot) {
                const uint32_t id = operationIds[slot];
                if (!id || (id & 0x80000000UL)) continue;
                auto& terminal = cache._terminalOperations[slot];
                for (const auto& operation : recentOperations) {
                    if (operation.operationId != id || !panelAsyncExecStatusIsTerminal(operation.status)) continue;
                    terminal.id = id;
                    terminal.error = nullptr;
                    if (operation.status != AsyncExecStatus::COMPLETED) {
                        const auto& control = operation.ordinaryControlResult;
                        terminal.error = control.evaluated && control.reason
                            ? control.reason : panelAsyncExecErrorName(operation.errorCode);
                    }
                    break;
                }
            }
        } catch (const std::bad_alloc&) {
            // Unconfirmed operations stay pending until the next refresh.
        }
    }
#if FASTBEE_ENABLE_CAMERA
    FastBee::Screen::CameraSources camera;
#endif
    const auto observations = panelObservationSnapshots(config["pages"].as<JsonArrayConst>(),
        out.activePageIndex, activeOnly);
    auto findObservation = [&](const String& source) -> const ObservationSnapshot* {
        for (const auto& observation : observations) {
            if (observation.sourceRef == source) return &observation;
        }
        return nullptr;
    };
    uint8_t pageIndex = 0;
    uint8_t cardIndex = 0;
    for (JsonObjectConst page : config["pages"].as<JsonArrayConst>()) {
        if (pageIndex >= ScreenPanelSnapshot::MAX_PAGES) break;
        auto& pageOut = out.pages[pageIndex];
        if (!rebuild && activeOnly && pageIndex != out.activePageIndex) {
            // The validated arena already contains this page and its card range.
            cardIndex += pageOut.cardCount;
            ++pageIndex;
            continue;
        }
        if (rebuild) {
            copyText(pageOut.id, page["id"] | "");
            overlayPanelPalette(config["settings"]["palette"], pageOut.palette);
            overlayPanelPalette(page["palette"], pageOut.palette);
            decodePanelPixelArt(page["pixelArt"], pageOut.pixelArt);
            pageOut.canvas = !strcmp(page["layoutMode"] | "template", "canvas");
            copyText(pageOut.title, page["title"] | "");
            copyText(pageOut.layoutId, page["layoutId"] | "mixed-grid");
            copyText(pageOut.themeId,
                     page["themeId"].is<const char*>()
                         ? page["themeId"].as<const char*>() : out.themeId);
            copyText(pageOut.backgroundPresetId,
                     page["background"]["presetId"].is<const char*>()
                         ? page["background"]["presetId"].as<const char*>()
                         : out.backgroundPresetId);
            pageOut.logicalWidth = page["logicalWidth"] | 480;
            pageOut.logicalHeight = page["logicalHeight"] | 480;
            pageOut.rotation = page["rotation"] | 0;
            pageOut.firstCard = cardIndex;
        }

        for (JsonObjectConst card : page["cards"].as<JsonArrayConst>()) {
            if (cardIndex >= ScreenPanelSnapshot::MAX_CARDS) break;
            auto& cardOut = out.cards[cardIndex];
            if (rebuild) {
                copyText(cardOut.id, card["id"] | "");
                overlayPanelPalette(card["palette"], cardOut.palette);
                decodePanelPixelArt(card["pixelArt"], cardOut.pixelArt);
                cardOut.hasHighColor = panelColor565(card["highColor"], cardOut.highColor);
                cardOut.highAt = card["highAt"].as<float>();
                copyText(cardOut.pageId, page["id"] | "");
                copyText(cardOut.targetPageId, card["pageId"] | "");
                copyText(cardOut.title, card["title"] | "");
                copyText(cardOut.unit, card["unit"] | "");
                copyText(cardOut.sourceRef, card["sourceRef"] | "");
                copyText(cardOut.controlRef, card["controlRef"] | "");
                copyText(cardOut.systemActionId, card["systemActionId"] | "");
                cardOut.motorSpeedInput = card["motorSpeed"] | 10;
                cardOut.motorPulseInput = card["motorPulse"] | 100;
                cardOut.motorSpeedStep = card["motorSpeedStep"] | 1;
                cardOut.motorPulseStep = card["motorPulseStep"] | 100;
                copyText(cardOut.iconId, card["iconId"] | "");
                parseKind(String(card["kind"] | "data"), cardOut.kind);
                parseVisual(String(card["visualType"] | "value"), cardOut.visualType);
                cardOut.precision = card["precision"] | 1;
                cardOut.rect.x = card["rect"]["x"] | 0;
                cardOut.rect.y = card["rect"]["y"] | 0;
                cardOut.rect.w = card["rect"]["w"] | 0;
                cardOut.rect.h = card["rect"]["h"] | 0;
                if (cardOut.visualType == ScreenVisualType::SLIDER) {
                    cardOut.numericValue = out.brightnessPercent;
#if (FASTBEE_BOARD_OSPTEK_4PRO || FASTBEE_JC_V3_APP) && FASTBEE_ENABLE_AUDIO
                    if (!strcmp(cardOut.systemActionId, "volume"))
                        cardOut.numericValue = FastBee::AudioService::instance().volume();
#endif
                }
                if (cardOut.visualType == ScreenVisualType::SELECT) cardOut.numericValue =
                    !strcmp(cardOut.systemActionId, "confirm-idle") ? out.controlConfirmIdleSeconds : out.idleSleepSeconds;
                if (!strcmp(cardOut.systemActionId, "touch-beep")) cardOut.numericValue = out.touchBeepEnabled ? 1 : 0;
                cardOut.requiresConfirmation = card["requireConfirmation"] | false;
                cardOut.interactive = (cardOut.kind == ScreenCardKind::CONTROL && cardOut.controlRef[0]) ||
                                      cardOut.kind == ScreenCardKind::SYSTEM ||
                                      cardOut.kind == ScreenCardKind::PAGE_LINK;
                if (!card["rangeMin"].isNull()) {
                    cardOut.hasRange = true;
                    cardOut.rangeMin = card["rangeMin"].as<float>();
                    cardOut.rangeMax = card["rangeMax"].as<float>();
                }
                if (cardOut.visualType == ScreenVisualType::NUMBER_CONTROL) {
                    cardOut.numericStep = card["step"].as<float>();
                    cardOut.numericValue = card["initialValue"].as<float>();
                }
            }

            if (!activeOnly || pageIndex == out.activePageIndex) {
                // A single card-sized temporary stays on the worker's internal
                // stack. Zeroing it resets stale/error/history state without a
                // bulk PSRAM clear; only changed dynamic fields are written back.
                ScreenPanelCardSnapshot fresh{};
                ScreenPanelHistoryPoint historyScratch[ScreenPanelSnapshot::MAX_HISTORY]{};
                ScreenPanelBarValue seriesScratch[4]{};
                fresh.history = {historyScratch, out.cards[cardIndex].history.size()};
                fresh.series = {seriesScratch, out.cards[cardIndex].series.size()};
                auto& cardOut = fresh;
                cardOut.kind = out.cards[cardIndex].kind;
                cardOut.visualType = out.cards[cardIndex].visualType;
                copyText(cardOut.unit, card["unit"] | "");
                if ((cardOut.kind == ScreenCardKind::WEATHER &&
                     !(card["sourceRef"] | "")[0]) ||
                    (cardOut.kind == ScreenCardKind::CONTROL &&
                     !(card["controlRef"] | "")[0])) {
                    copyText(cardOut.error, "binding_unconfigured");
                }
                const String sourceRef = card["sourceRef"] | "";
                bool populated = fillPanelSystemSource(sourceRef, cardOut);
#if FASTBEE_ENABLE_CAMERA
                if (!populated && sourceRef.startsWith("system.camera"))
                    populated = camera.fill(sourceRef.c_str(), cardOut, esp_timer_get_time() / 1000);
#endif
    #if FASTBEE_ENABLE_REMOTE_RESOURCES
                if (sourceRef.startsWith("remote.") || sourceRef.startsWith("weather.")) {
                    JsonDocument value;
                    JsonObject valueObject = value.to<JsonObject>();
                    if (FastBee::RemoteResourceManager::instance().getValue(sourceRef, valueObject)) {
                        cardOut.quality = qualityFromText(String(valueObject["quality"] | "unknown"));
                        cardOut.pending = valueObject["pending"] | false;
                        cardOut.updatedMs = valueObject["updatedMs"] | 0;
                        copyText(cardOut.error, valueObject["error"] | "");
                        if (!valueObject["value"].isNull()) {
                            copyText(cardOut.value, jsonScalar(valueObject["value"]));
                        }
                        if (!valueObject["unit"].isNull()) {
                            copyText(cardOut.unit, valueObject["unit"] | "");
                        }
                        copyText(cardOut.weatherReason, valueObject["reason"] | "none");
                        JsonObjectConst weather = valueObject["weather"].as<JsonObjectConst>();
                        if (!weather.isNull()) {
                            copyText(cardOut.weatherCondition, weather["condition"] | "unknown");
                            const char* description = weather["description"] | "";
                            if (strlen(description) < sizeof(cardOut.weatherDescription))
                                copyText(cardOut.weatherDescription, description);
                            copyText(cardOut.weatherCity, weather["city"] | "");
                            if (weather["temperature"].is<double>()) {
                                cardOut.weatherTemperature = weather["temperature"].as<float>();
                                cardOut.hasWeatherTemperature = true;
                                copyText(cardOut.value, String(cardOut.weatherTemperature, 1));
                            }
                        }
                        populated = true;
                    } else if (cardOut.kind == ScreenCardKind::WEATHER) {
                        copyText(cardOut.weatherReason, "disabled");
                        populated = true;
                    }
                }
    #endif
                if (!populated && !sourceRef.isEmpty()) {
                    if (const auto* sampled = findObservation(sourceRef)) {
                        const auto& observation = *sampled;
                        copyText(cardOut.value, observation.value);
                        if (!cardOut.unit[0]) copyText(cardOut.unit, observation.unit);
                        copyText(cardOut.error, observation.error);
                        cardOut.quality = qualityFromObservation(observation.quality);
                        cardOut.updatedMs = observation.sampleTimestamp;
                        populated = true;
                    }
                }
                if (cardOut.kind == ScreenCardKind::CLOCK) cardOut.quality = ScreenValueQuality::GOOD;
                if (cardOut.kind == ScreenCardKind::SYSTEM && sourceRef.isEmpty()) {
                    cardOut.quality = ScreenValueQuality::GOOD;
                    const String actionId = card["systemActionId"] | "";
                    if (actionId == "touch-beep") copyText(cardOut.value, out.touchBeepEnabled ? "true" : "false");
                    else if (actionId == "confirm-idle") copyText(cardOut.value, String(out.controlConfirmIdleSeconds));
                    else if (actionId == "sleep-time") {
                        if (cardOut.visualType == ScreenVisualType::SWITCH)
                            copyText(cardOut.value, out.idleSleepSeconds == 0 ? "true" : "false");
                        else copyText(cardOut.value, String(out.idleSleepSeconds));
                    }
                }

                if (cardOut.visualType == ScreenVisualType::MOTOR_CONTROL && out.cards[cardIndex].controlRef[0]) {
                    MotorControlState motor;
                    if (MotorControlService::instance().state(String(out.cards[cardIndex].controlRef), motor)) {
                        cardOut.motorKnown = motor.known; cardOut.motorSpeed = motor.speed; cardOut.motorPulse = motor.pulse;
                        cardOut.motorPrecision = motor.precision;
                        cardOut.operationId = motor.operationId;
                        cardOut.motorCommandKnown = motor.commandKnown; cardOut.motorCommandSuccess = motor.commandSuccess;
                        cardOut.motorCommandUpdatedMs = motor.commandUpdatedMs;
                        cardOut.motorSoftLimitEnabled = motor.softLimitEnabled;
                        cardOut.motorReferenceKnown = motor.referenceKnown;
                        cardOut.motorStationaryConfirmed = motor.stationaryConfirmed;
                        cardOut.motorForwardReady = motor.forwardReady; cardOut.motorReverseReady = motor.reverseReady;
                        copyText(cardOut.motorReadError, motor.readError);
                        cardOut.pending = motor.pending; cardOut.updatedMs = motor.updatedMs;
                        cardOut.quality = motor.known ? ScreenValueQuality::GOOD : ScreenValueQuality::UNKNOWN;
                        copyText(cardOut.error, motor.error); copyText(cardOut.value, motor.lastAction);
                    }
                }
                for (JsonVariantConst seriesSource :
                     card["sourceRefs"].as<JsonArrayConst>()) {
                    if (cardOut.seriesCount >= cardOut.series.size()) break;
                    const String seriesRef = seriesSource.as<String>();
                    auto& seriesOut = cardOut.series[cardOut.seriesCount++];
                    copyText(seriesOut.sourceRef, seriesRef);
                    copyText(seriesOut.label, seriesRef);

                    bool seriesPopulated = fillPanelSystemSource(seriesRef, seriesOut);
#if FASTBEE_ENABLE_CAMERA
                    if (!seriesPopulated && seriesRef.startsWith("system.camera"))
                        seriesPopulated = camera.fill(seriesRef.c_str(), seriesOut, esp_timer_get_time() / 1000);
#endif
    #if FASTBEE_ENABLE_REMOTE_RESOURCES
                    if (seriesRef.startsWith("remote.") ||
                        seriesRef.startsWith("weather.")) {
                        JsonDocument value;
                        JsonObject valueObject = value.to<JsonObject>();
                        if (FastBee::RemoteResourceManager::instance().getValue(
                                seriesRef, valueObject)) {
                            copyText(seriesOut.label,
                                     valueObject["label"] | seriesRef.c_str());
                            copyText(seriesOut.value, jsonScalar(valueObject["value"]));
                            copyText(seriesOut.unit, valueObject["unit"] | "");
                            seriesOut.quality = qualityFromText(
                                String(valueObject["quality"] | "unknown"));
                            seriesOut.updatedMs = valueObject["updatedMs"] | 0;
                            seriesPopulated = true;
                        }
                    }
    #endif
                    if (!seriesPopulated) {
                        if (const auto* sampled = findObservation(seriesRef)) {
                            const auto& observation = *sampled;
                            copyText(seriesOut.label, observation.label);
                            copyText(seriesOut.value, observation.value);
                            copyText(seriesOut.unit, observation.unit);
                            seriesOut.quality = qualityFromObservation(observation.quality);
                            seriesOut.updatedMs = observation.sampleTimestamp;
                        }
                    }
                }

                if (sourceRef == "system.wifiRssi" && cardOut.visualType == ScreenVisualType::LINE &&
                    !strcmp(card["historyMode"] | "none", "recent10")) {
                    refreshSignalTrend(out.cards[cardIndex], cardOut);
                }
    #if FASTBEE_ENABLE_POINT_HISTORY
                else if (!sourceRef.isEmpty() && String(card["historyMode"] | "none") == "recent10") {
                    FastBee::PointHistorySeriesSnapshot history;
                    if (FastBee::PointHistory::instance().getSeries(sourceRef, history) &&
                        history.count <= cardOut.history.size()) {
                        cardOut.historyCount = history.count;
                        cardOut.historyStale = history.stale;
                        copyText(cardOut.historyError, history.staleReason);
                        for (uint8_t i = 0; i < history.count; ++i) {
                            cardOut.history[i].value = history.samples[i].value;
                            cardOut.history[i].sequence = history.samples[i].sequence;
                            cardOut.history[i].uptimeMs = history.samples[i].uptimeMs;
                            cardOut.history[i].epochMs = history.samples[i].epochMs;
                            copyText(cardOut.history[i].bootId, history.samples[i].bootId);
                            cardOut.history[i].restored = history.samples[i].restored;
                        }
                    }
                }
    #endif

                for (size_t opIndex = 0; opIndex < input.operationLimit; ++opIndex) {
                    if (!operationIds[opIndex] || operationCards[opIndex] != (card["id"] | "")) continue;
                    cardOut.operationId = operationIds[opIndex];
                    cardOut.pending = true;
                    if ((cardOut.operationId & 0x80000000UL) != 0) {
                        cardOut.pending = SystemRebooter::isScheduled();
                        if (!cardOut.pending) {
                            copyText(cardOut.error,
                                     input.restartSaveFailed
                                         ? String("history_save_failed")
                                         : String("Restart was cancelled"));
                        }
                        break;
                    }
                    const auto& terminal = cache._terminalOperations[opIndex];
                    if (terminal.id == cardOut.operationId) {
                        cardOut.pending = false;
                        if (terminal.error)
                            snprintf(cardOut.error, sizeof(cardOut.error), "%s", terminal.error);
                    }
                    break;
                }
                updatePanelDynamicFields(out.cards[cardIndex], fresh);
                ++cache._refreshedCardCount;
            }
            ++cardIndex;
            if (rebuild) ++pageOut.cardCount;
        }
        ++pageIndex;
    }
    out.pageCount = pageIndex;
    out.cardCount = cardIndex;
    return true;
}

bool ScreenPanelManager::dispatchAction(const char* cardId, ScreenActionKind kind,
                                        bool target, uint32_t& operationId,
                                        String& error) {
    const String value = kind == ScreenActionKind::SET_BOOLEAN
        ? String(target ? "on" : "off") :
        (kind == ScreenActionKind::SYSTEM_RESTART ||
         kind == ScreenActionKind::SYSTEM_ACTION)
            ? String(target ? "true" : "false") : String();
    return dispatchAction(cardId, kind, value, operationId, error);
}

#if FASTBEE_ENABLE_VOICE_CHAT
bool ScreenPanelManager::voiceRuleTarget(const char* ref, char (&binding)[97]) const {
    if (!ref || strncmp(ref, "rule.", 5) || !ref[5]) return false;
    PeriphExecRule rule;
    if (!PeriphExecManager::getInstance().getRuleSnapshot(String(ref + 5), rule) ||
        !rule.enabled || !rule.runtimeRevision || !panelSafeRule(rule) || rule.actions.size() != 1) return false;
    const auto& action = rule.actions.front();
    if (action.useReceivedValue || action.targetPeriphId.isEmpty()) return false;
    switch (static_cast<ExecActionType>(action.actionType)) {
        case ExecActionType::ACTION_HIGH:
        case ExecActionType::ACTION_LOW:
        case ExecActionType::ACTION_HIGH_INVERTED:
        case ExecActionType::ACTION_LOW_INVERTED: break;
        default: return false;
    }
    // Opposite fixed-level rules can share a grant only for the same output.
    const int n = snprintf(binding, sizeof(binding), "output.%s", action.targetPeriphId.c_str());
    return n > 7 && static_cast<size_t>(n) < sizeof(binding);
}
#endif

bool ScreenPanelManager::dispatchAction(const char* cardId, ScreenActionKind kind,
                                        const String& value, uint32_t& operationId,
                                        String& error, const char* expectedControlRef,
                                        uint32_t expectedRevision, bool voiceConfirmed, uint32_t voiceEpoch,
                                        const char* voiceTarget) {
    operationId = 0;
    error = "";
    if (!cardId || !validIdentifier(String(cardId))) {
        error = "Invalid card ID";
        return false;
    }
    JsonDocument config;
    uint32_t revision = 0;
    bool persisted = false;
    if (!copyConfig(config, revision, persisted) || !persisted) {
        error = "Screen panel configuration is not saved";
        return false;
    }

    JsonObjectConst selected;
    uint32_t savedCardOrdinal = 0;
    for (JsonObjectConst page : config["pages"].as<JsonArrayConst>()) {
        for (JsonObjectConst card : page["cards"].as<JsonArrayConst>()) {
            if (++savedCardOrdinal > ScreenPanelSnapshot::MAX_CARDS) {
                error = "CONTROL_CARD_IDENTITY_UNCONFIRMED"; return false;
            }
            if (String(card["id"] | "") == cardId) {
                selected = card;
                break;
            }
        }
        if (selected) break;
    }
    if (!selected) {
        error = "Card is not present in the saved configuration";
        return false;
    }

    if (voiceConfirmed && voiceEpoch && voiceEpoch != FastBee::SensorConfigEpoch::current()) {
        error = "VOICE_CONTROL_BINDING_CHANGED"; return false;
    }
    if (kind == ScreenActionKind::MOTOR_COMMAND) {
        if (voiceConfirmed && (!expectedControlRef || !expectedRevision || !voiceEpoch ||
            !(selected["requireConfirmation"] | false) ||
            (value != "forward" && value != "reverse" && value != "stop"))) {
            error = "VOICE_CONTROL_NOT_ALLOWED"; return false;
        }
        if (String(selected["kind"] | "") != "control" || String(selected["visualType"] | "") != "motor") {
            error = "Card is not a motor control"; return false;
        }
        if (!(selected["controlRef"] | "")[0]) {
            error = "Motor is not bound"; return false;
        }
        // Bind the command to what the user actually saw/confirmed. Comparing
        // against this copied config closes the UI refresh/rebinding window.
        if (expectedControlRef && (!expectedControlRef[0] ||
            strcmp(expectedControlRef, selected["controlRef"] | "") != 0)) {
            error = "Motor binding changed; refresh and confirm again"; return false;
        }
        String action = value; int parameter = 0;
        const int colon = action.indexOf(':');
        if (colon >= 0) {
            String number = action.substring(colon + 1); double parsed = 0;
            if (!canonicalPanelNumber(number, parsed) || parsed < 0 || parsed > 65535 || std::floor(parsed) != parsed) {
                error = "Invalid motor parameter"; return false;
            }
            parameter = static_cast<int>(parsed); action = action.substring(0, colon);
        }
        if (!revision || revision == UINT32_MAX || !savedCardOrdinal ||
            (expectedRevision && expectedRevision != revision)) {
            error = "CONTROL_PANEL_REVISION_UNCONFIRMED"; return false;
        }
        {
            PanelLock admissionLock(_mutex, 0);
            if (!admissionLock.locked() || !_persisted || _revision != revision) {
                error = "CONTROL_PANEL_REVISION_UNCONFIRMED"; return false;
            }
        }
        if (action == "readStatus")
            return MotorControlService::instance().submit(String(selected["controlRef"] | ""),
                action, parameter, String(), operationId, error);
        FastBee::OrdinaryControlContext control;
        auto& pm = PeripheralManager::getInstance();
        const uint64_t actor = (static_cast<uint64_t>(revision) << 32U) | savedCardOrdinal;
        if (!pm.beginOrdinaryControl(FastBee::OrdinaryControl::Source::Screen, actor,
                FastBee::OrdinaryControl::DefaultManualHoldMs, false, 0, "",
                voiceConfirmed && voiceEpoch ? voiceEpoch : FastBee::SensorConfigEpoch::current(), {}, control)) {
            error = "CONTROL_CONTEXT_UNCONFIRMED"; return false;
        }
        bool accepted = false;
        struct Terminal {
            PeripheralManager& pm; const FastBee::OrdinaryControlContext& context; const bool& accepted;
            ~Terminal() { pm.finishOrdinaryControl(context, !accepted); }
        } terminal{pm, control, accepted};
        char requestId[64];
        snprintf(requestId, sizeof(requestId), "panel-%llu", static_cast<unsigned long long>(control.request.operation));
        accepted = MotorControlService::instance().submit(String(selected["controlRef"] | ""),
            action, parameter, String(requestId), operationId, error, &control);
        return accepted;
    }
    const String cardKind = selected["kind"] | "";
    const bool target = value == "true" || value == "on" || value == "1";
    if (cardKind == "system") {
        if (voiceConfirmed || (expectedRevision && expectedRevision != revision)) {
            error = "CONTROL_PANEL_REVISION_UNCONFIRMED"; return false;
        }
        const String systemActionId = selected["systemActionId"] | "";
#if FASTBEE_JC_V3_APP
        if (systemActionId == "jc-snapshot") {
            error = "JC_SNAPSHOT_PHYSICAL_ONLY";
            return false;
        }
#endif
        if (systemActionId != "restart") {
            if (kind != ScreenActionKind::SYSTEM_ACTION) {
                error = "Action kind does not match the saved system card";
                return false;
            }
#if FASTBEE_ENABLE_SCREEN_UI
            if (systemActionId == "touch-beep" || systemActionId == "confirm-idle" || systemActionId == "sleep-time") {
                const auto capabilities = FastBee::Screen::ScreenRuntime::instance().systemActionCapabilities();
                if ((systemActionId == "touch-beep" && !supportsTouchFeedback(capabilities)) ||
                    (systemActionId == "sleep-time" && !capabilities.sleep)) {
                    error = "Active display/touch backend does not support this setting"; return false;
                }
                uint32_t settingValue = 0;
                if (systemActionId == "touch-beep") {
                    if (!oneOf(value, {"true", "false", "on", "off", "1", "0"})) {
                        error = "Touch beep setting requires a boolean value"; return false;
                    }
                    settingValue = target ? 1 : 0;
                } else {
                    double number = 0;
                    if (!canonicalPanelNumber(value, number) || number < 0 || number > 86400 || std::floor(number) != number) {
                        error = "Screen setting requires an integer value"; return false;
                    }
                    settingValue = static_cast<uint32_t>(number);
                }
                return queueSetting(systemActionId == "touch-beep" ? "touchBeepEnabled" :
                    systemActionId == "confirm-idle" ? "controlConfirmIdleSeconds" : "idleSleepSeconds", settingValue, error);
            }
            FastBee::Screen::ScreenSystemAction runtimeAction =
                FastBee::Screen::ScreenSystemAction::NONE;
            uint8_t actionValue = 0;
            if (systemActionId == "brightness") {
                runtimeAction = FastBee::Screen::ScreenSystemAction::SET_BRIGHTNESS;
                actionValue = selected["actionValue"] | 70;
            } else if (systemActionId == "sleep") {
                runtimeAction = FastBee::Screen::ScreenSystemAction::SLEEP;
            } else if (systemActionId == "buzzer") {
                runtimeAction = FastBee::Screen::ScreenSystemAction::BUZZER;
            } else {
                error = "Saved system action is unsupported";
                return false;
            }
            if (!FastBee::Screen::ScreenRuntime::instance().requestSystemAction(
                    runtimeAction, actionValue, error)) {
                return false;
            }
            operationId = 0x80000000UL | (millis() & 0x7fffffffUL);
            if (operationId == 0x80000000UL) ++operationId;
            PanelLock lock(_mutex);
            if (lock.locked()) {
                size_t slot = _operationCardIds.size();
                for (size_t i = 0; i < _operationCardIds.size(); ++i) {
                    if (_operationCardIds[i] == cardId ||
                        _operationCardIds[i].isEmpty()) {
                        slot = i;
                        break;
                    }
                }
                if (slot == _operationCardIds.size()) {
                    slot = operationId % _operationCardIds.size();
                }
                _operationCardIds[slot] = cardId;
                _operationIds[slot] = operationId;
            }
            return true;
#else
            error = "Screen UI is not compiled";
            return false;
#endif
        }
        // A generic action or a stale card ID is never a restart confirmation.
        if (kind != ScreenActionKind::SYSTEM_RESTART || !expectedRevision ||
            !(config["settings"]["allowSystemRestart"] | false) ||
            !(selected["requireConfirmation"] | false)) {
            error = "System restart is not permitted for this card";
            return false;
        }
#if FASTBEE_ENABLE_OTA
        auto* framework = FastBeeFramework::getInstance();
        auto* ota = framework ? framework->getOTAManager() : nullptr;
        if (ota && ota->isOTAInProgress()) {
            error = "OTA is in progress; restart is unavailable";
            return false;
        }
#endif
        {
            PanelLock lock(_mutex);
            if (!lock.locked()) {
                error = "Screen panel operation state is busy";
                return false;
            }
            if (!_persisted || _revision != expectedRevision) {
                error = "CONTROL_PANEL_REVISION_UNCONFIRMED"; return false;
            }
            if (SystemRebooter::isScheduled()) {
                error = "A restart is already scheduled";
                return false;
            }
            if (target && !_restartSaveFailed) {
                error = "Forced restart requires a previous history save failure";
                return false;
            }
            _restartWithoutHistorySave = target;
            _restartSaveFailed = false;
            operationId = 0x80000000UL | (millis() & 0x7fffffffUL);
            if (operationId == 0x80000000UL) ++operationId;
            size_t slot = _operationCardIds.size();
            for (size_t i = 0; i < _operationCardIds.size(); ++i) {
                if (_operationCardIds[i] == cardId ||
                    _operationCardIds[i].isEmpty()) {
                    slot = i;
                    break;
                }
            }
            if (slot == _operationCardIds.size()) {
                slot = operationId % _operationCardIds.size();
            }
            _operationCardIds[slot] = cardId;
            _operationIds[slot] = operationId;
            SystemRebooter::scheduleReboot(
                target ? "Panel restart without history" : "Screen panel restart", 2000,
                RestartReason::USER_COMMAND);
        }
        return true;
    }

    if (cardKind != "control") {
        error = "Card is not executable";
        return false;
    }
    const String visualType = selected["visualType"] | "";
    if ((kind == ScreenActionKind::SET_BOOLEAN && visualType != "switch") ||
        (kind == ScreenActionKind::SET_NUMBER && visualType != "number") ||
        (kind == ScreenActionKind::TRIGGER && visualType != "action") ||
        kind == ScreenActionKind::SYSTEM_RESTART ||
        kind == ScreenActionKind::SYSTEM_ACTION) {
        error = "Action kind does not match the saved card";
        return false;
    }

    const String controlRef = selected["controlRef"] | "";
    if (!revision || revision == UINT32_MAX || !savedCardOrdinal ||
        (expectedRevision && expectedRevision != revision) ||
        (expectedControlRef && std::strcmp(expectedControlRef, controlRef.c_str()))) {
        error = "CONTROL_PANEL_REVISION_UNCONFIRMED"; return false;
    }
    if (controlRef.isEmpty()) {
        error = "binding_unconfigured";
        return false;
    }
    if (!controlRef.startsWith("rule.")) {
        error = "Control binding is invalid";
        return false;
    }
    const String ruleId = controlRef.substring(5);
    PeriphExecRule rule;
    if (!PeriphExecManager::getInstance().getRuleSnapshot(ruleId, rule) ||
        !rule.runtimeRevision || !rule.enabled || !panelSafeRule(rule)) {
        error = "Control rule is missing, disabled or no longer panel-safe";
        return false;
    }
    if (String(selected["bindingFingerprint"] | "") != ruleFingerprint(rule)) {
        error = "Control rule changed; re-save the panel binding";
        return false;
    }
    uint32_t priorOperation = 0;
    if (voiceConfirmed) {
        // A voice title never determines electrical polarity. Only dispatch
        // a user-authored, single, fixed-level action from the saved panel.
        if (kind != ScreenActionKind::TRIGGER || !expectedRevision || !expectedControlRef ||
            rule.actions.size() != 1 || rule.actions.front().useReceivedValue) {
            error = "VOICE_CONTROL_NOT_ALLOWED"; return false;
        }
        switch (static_cast<ExecActionType>(rule.actions.front().actionType)) {
            case ExecActionType::ACTION_HIGH:
            case ExecActionType::ACTION_LOW:
            case ExecActionType::ACTION_HIGH_INVERTED:
            case ExecActionType::ACTION_LOW_INVERTED: break;
            default: error = "VOICE_CONTROL_NOT_ALLOWED"; return false;
        }
        // Match the exact output of the rule snapshot passed to runOnce.
        // Reverting an edit between presentation and touch must not move
        // an authorization to the target of a different rule.
        if (!voiceEpoch || !voiceTarget || strncmp(voiceTarget, "output.", 7) || !voiceTarget[7] ||
            rule.actions.front().targetPeriphId != (voiceTarget + 7)) {
            error = "VOICE_CONTROL_BINDING_CHANGED"; return false;
        }
        // Inactive tabs retain old pending flags. Check the last operation
        // by ID without holding the panel lock during the execution lookup.
        {
            PanelLock lock(_mutex, 0);
            if (!lock.locked()) { error = "CONTROL_CONTEXT_UNCONFIRMED"; return false; }
            for (size_t i = 0; i < _operationCardIds.size(); ++i)
                if (_operationCardIds[i] == cardId) { priorOperation = _operationIds[i]; break; }
        }
        if (priorOperation) {
            bool terminal = false;
            for (const auto& item : PeriphExecManager::getInstance().getRecentResults())
                if (item.operationId == priorOperation) {
                    terminal = panelAsyncExecStatusIsTerminal(item.status);
                    break;
                }
            if (!terminal) { error = "VOICE_CONTROL_PENDING"; return false; }
        }
    }
    PanelNumericConstraints numeric;
    const PanelRuleInputKind inputKind = resolvePanelRuleInputKind(rule, &numeric);
    if (!validatePanelControlInput(inputKind, visualType, error)) {
        return false;
    }

    String receivedValue;
    if (kind == ScreenActionKind::SET_BOOLEAN) {
        if (value != "on" && value != "off") {
            error = "Boolean control value must be on or off";
            return false;
        }
        receivedValue = value;
    } else if (kind == ScreenActionKind::SET_NUMBER) {
        double parsed = 0;
        uint8_t decimals = 0;
        const uint8_t precision = selected["precision"] | 0;
        const double minimum = selected["rangeMin"].as<double>();
        const double maximum = selected["rangeMax"].as<double>();
        const double step = selected["step"].as<double>();
        if (!canonicalPanelNumber(value, parsed, &decimals) || decimals > precision ||
            parsed < minimum || parsed > maximum ||
            !panelNumberAligned(parsed, minimum, step) ||
            (numeric.integerOnly && std::floor(parsed) != parsed) ||
            (numeric.bounded &&
             (parsed < numeric.minimum || parsed > numeric.maximum))) {
            error = "Numeric control value is invalid, out of range or off step";
            return false;
        }
        receivedValue = value;
    } else if (kind == ScreenActionKind::TRIGGER && !value.isEmpty()) {
        error = "Trigger controls do not accept a runtime value";
        return false;
    }

    String rejection;
    AsyncExecResult admitted;
    // Never hold PanelLock across PM/rule admission: PM lifecycle callbacks
    // acquire it in the reverse direction. The published revision also guards
    // delayed output admission and producer callbacks through the actor token.
    {
        PanelLock admissionLock(_mutex, 0);
        if (!admissionLock.locked() || !_persisted || _revision != revision) {
            error = "CONTROL_PANEL_REVISION_UNCONFIRMED"; return false;
        }
        if (voiceConfirmed) {
            uint32_t current = 0;
            for (size_t i = 0; i < _operationCardIds.size(); ++i)
                if (_operationCardIds[i] == cardId) { current = _operationIds[i]; break; }
            if (current != priorOperation) { error = "VOICE_CONTROL_PENDING"; return false; }
        }
    }
    FastBee::OrdinaryControlContext control;
    const uint64_t actor = (static_cast<uint64_t>(revision) << 32U) | savedCardOrdinal;
    auto& pm = PeripheralManager::getInstance();
    if (!pm.beginOrdinaryControl(FastBee::OrdinaryControl::Source::Screen, actor,
            FastBee::OrdinaryControl::DefaultManualHoldMs, false, 0, "",
            voiceConfirmed && voiceEpoch ? voiceEpoch : FastBee::SensorConfigEpoch::current(), {}, control)) {
        error = "CONTROL_CONTEXT_UNCONFIRMED"; return false;
    }
    if (!PeriphExecManager::getInstance().runOnce(ruleId, receivedValue,
                                                   &rejection, &admitted, &control, rule.runtimeRevision)) {
        pm.finishOrdinaryControl(control, true);
        error = rejection.isEmpty() ? String("Control execution was rejected") : rejection;
        return false;
    }
    operationId = admitted.operationId;
    PanelLock resultLock(_mutex, 0);
    if (!resultLock.locked() || _revision != revision) return true; // Already submitted; never replay.
    size_t slot = _operationCardIds.size();
    for (size_t i = 0; i < _operationCardIds.size(); ++i) {
        if (_operationCardIds[i] == cardId || _operationCardIds[i].isEmpty()) {
            slot = i;
            break;
        }
    }
    if (slot == _operationCardIds.size()) slot = operationId % _operationCardIds.size();
    _operationCardIds[slot] = cardId;
    _operationIds[slot] = operationId;
    return true;
}

void ScreenPanelManager::notifyRestartSaveFailure() {
    PanelLock lock(_mutex);
    if (!lock.locked()) return;
    _restartSaveFailed = true;
    _restartWithoutHistorySave = false;
}

bool ScreenPanelManager::consumeRestartWithoutHistorySave() {
    PanelLock lock(_mutex);
    if (!lock.locked() || !_restartWithoutHistorySave) return false;
    _restartWithoutHistorySave = false;
    return true;
}

#if FASTBEE_JC_V3_APP
bool ScreenPanelManager::isDefaultSleepTarget(uint32_t revision, const char* pageId, const char* cardId) const {
    if (!pageId || !cardId) return false;
    PanelLock lock(_mutex, 0);
    if (!lock.locked() || !_initialized || _persisted || _recoveredFromBackup || _restartRequired ||
        revision != 1 || revision != _revision || strcmp(_activePageId, pageId)) return false;
    return (!strcmp(pageId, "desk") && !strcmp(cardId, "desk-sleep")) ||
           (!strcmp(pageId, "display") && !strcmp(cardId, "display-sleep"));
}
#endif

bool ScreenPanelManager::setActivePage(const String& pageId) {
    if (!validIdentifier(pageId)) return false;
    JsonDocument config;
    uint32_t revision = 0;
    bool persisted = false;
    if (!copyConfig(config, revision, persisted)) return false;
    bool found = false;
    for (JsonObjectConst page : config["pages"].as<JsonArrayConst>()) {
        if (pageId == String(page["id"] | "")) {
            found = true;
            break;
        }
    }
    if (!found) return false;
    PanelLock lock(_mutex);
    if (!lock.locked() || !_initialized || revision != _revision) return false;
    memcpy(_activePageId, pageId.c_str(), pageId.length() + 1);
    return true;
}

bool ScreenPanelManager::setActivePage(const ScreenPanelSnapshot& displayed, const char* pageId) {
    // All page IDs were checked when this layout was published. Do not copy
    // the full JSON (including photos) or reopen LittleFS on a local tap.
    if (!pageId || !*pageId || displayed.activePageIndex >= displayed.pageCount ||
        displayed.pageCount > ScreenPanelSnapshot::MAX_PAGES ||
        displayed.pageCount > displayed.pages.size() || !displayed.pages.data()) return false;
    const size_t length = strnlen(pageId, sizeof(_activePageId));
    if (length >= sizeof(_activePageId)) return false;
    const auto& current = displayed.pages[displayed.activePageIndex];
    for (size_t i = 0; i < displayed.pageCount; ++i) {
        const auto& target = displayed.pages[i];
        if (strncmp(target.id, pageId, sizeof(target.id))) continue;
        static_assert(sizeof(target.id) == sizeof(_activePageId), "Screen page ID capacity mismatch");
        PanelLock lock(_mutex);
        if (!lock.locked() || !_initialized || displayed.revision != _revision ||
            strncmp(current.id, _activePageId, sizeof(_activePageId))) return false;
        memcpy(_activePageId, target.id, length + 1);
        return true;
    }
    return false;
}

bool getScreenPanelSnapshot(ScreenPanelSnapshot& out) {
    auto& manager = ScreenPanelManager::instance();
    return manager.initialize() && manager.getSnapshot(out);
}

bool dispatchScreenPanelAction(const char* cardId, ScreenActionKind kind,
                               bool target, uint32_t& operationId,
                               String& error) {
    auto& manager = ScreenPanelManager::instance();
    return manager.initialize() &&
           manager.dispatchAction(cardId, kind, target, operationId, error);
}

bool dispatchScreenPanelAction(const char* cardId, ScreenActionKind kind,
                               const String& value, uint32_t& operationId,
                               String& error) {
    auto& manager = ScreenPanelManager::instance();
    return manager.initialize() &&
           manager.dispatchAction(cardId, kind, value, operationId, error);
}

#endif  // FASTBEE_ENABLE_SCREEN_PANEL
