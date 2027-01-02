#pragma once
#include "core/PeripheralConfig.h"
#if FASTBEE_ENABLE_UART_FRAMES
#include "core/UartPortPolicy.h"
#include "network/FixedJsonField.h"
namespace FastBee { namespace UartFrames {

inline bool admissible(const PeripheralConfig& c) {
    const auto& u = c.params.uart;
    return valid(u.frame) && !isProtocolUartId(c.id.c_str()) && c.pinCount == 2 &&
           c.pins[0] != c.pins[1] && u.dataBits == 8 &&
           u.baudRate >= 9600 && u.baudRate <= 115200;
}

inline void writeParams(JsonObject p, const Settings& s) {
    if (!s.mode) return;
    setFixedJsonField(p, "frameMode", s.mode);
    setFixedJsonField(p, "framePeriod", s.periodSec);
    if (s.mode == Binary) {
        setFixedJsonField(p, "frameHead", s.head);
        setFixedJsonField(p, "frameLength", s.fixedLength);
        setFixedJsonField(p, "frameOffset", s.offset);
        setFixedJsonField(p, "frameLittle", s.littleEndian);
    }
#if FASTBEE_ENABLE_LORA_UART
    else if (s.mode == LoRa) {
        setFixedJsonField(p, "frameNode", s.node);
        setFixedJsonField(p, "frameBatch", s.batch);
    }
#endif
}

inline bool restore(JsonObjectConst obj, PeripheralConfig& c) {
    auto p = obj["params"].as<JsonObjectConst>();
    if (!p["frameMode"].is<uint8_t>() || !p["framePeriod"].is<uint16_t>() ||
        !p["baudRate"].is<uint32_t>() || !p["dataBits"].is<uint8_t>() ||
        !p["stopBits"].is<uint8_t>() || !p["parity"].is<uint8_t>() ||
        !obj["enabled"].is<bool>() || obj["enabled"].as<bool>() ||
        !p["frameEnabled"].is<bool>()) return false;
    Settings s{};
    s.mode = p["frameMode"].as<uint8_t>();
    s.periodSec = p["framePeriod"].as<uint16_t>();
    if (s.mode == Binary) {
        if (!p["frameHead"].is<uint8_t>() || !p["frameLength"].is<uint8_t>() ||
            !p["frameOffset"].is<uint8_t>() || !p["frameLittle"].is<uint8_t>()) return false;
        s.head = p["frameHead"].as<uint8_t>();
        s.fixedLength = p["frameLength"].as<uint8_t>();
        s.offset = p["frameOffset"].as<uint8_t>();
        s.littleEndian = p["frameLittle"].as<uint8_t>();
    }
#if FASTBEE_ENABLE_LORA_UART
    else if (s.mode == LoRa) {
        if (!p["frameNode"].is<uint16_t>() || !p["frameBatch"].is<uint16_t>()) return false;
        s.node = p["frameNode"].as<uint16_t>();
        s.batch = p["frameBatch"].as<uint16_t>();
    }
#endif
    else return false;
    if (!valid(s)) return false;
    c.params.uart.frame = s;
    c.enabled = p["frameEnabled"].as<bool>();
    return admissible(c);
}
} }
#endif
