#pragma once
#include <Arduino.h>

enum class PeripheralType { ADC, GPIO_ANALOG_INPUT, GPIO_PWM_OUTPUT, PWM_SERVO };
struct PeripheralConfig {
    PeripheralType type;
    bool enabled = true;
    uint8_t pinCount = 1;
    uint8_t pins[1]{};
};

class PeripheralManager {
public:
    static PeripheralManager& getInstance() { static PeripheralManager pm; return pm; }
    bool getMutex() const { return ready; }
    bool configurationImportPending() const { return pending; }
    const PeripheralConfig* getPeripheral(const String& id) const {
        if (id == "adc1") return &adc;
        if (id == "pwm1") return &pwm;
        return nullptr;
    }
    PeripheralConfig adc{PeripheralType::ADC, true, 1, {4}};
    PeripheralConfig pwm{PeripheralType::GPIO_PWM_OUTPUT, true, 1, {5}};
    bool ready = true, pending = false;
};
