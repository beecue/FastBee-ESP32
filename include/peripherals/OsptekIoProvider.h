#pragma once

#if FASTBEE_BOARD_OSPTEK_4PRO
#include "peripherals/DigitalIoProvider.h"
#include "peripherals/OsptekPca9557.h"

namespace FastBee {

// The manager owns this adapter. Only the shared board service touches I2C.
// A failed shutdown keeps both the adapter and any unreleased leases alive.
class OsptekIoProvider final : public DigitalIoProvider {
    using Chip = OsptekPca9557;
public:
    explicit OsptekIoProvider(uint8_t safeHigh) : _safeHigh(safeHigh) {}
    uint16_t channelMask() const override {
        return Chip::DIN | ((_safeHigh & ~Chip::DOUT) ? 0 : Chip::DOUT);
    }
    bool begin(uint16_t outputs, uint16_t startupHigh, uint16_t intervalMs,
               uint32_t now, uint16_t inputs = 0) override {
        if (_closing || _inputsLeased || intervalMs < 20 || intervalMs > 1000 ||
            !valid(outputs, startupHigh, inputs)) return false;
        String error;
        auto& chip = Chip::instance();
        _interval = intervalMs;
        _inputsLeased = chip.acquire(this, Chip::Role::Inputs, error);
        if (!_inputsLeased || !chip.initialize(this) ||
            !configure(outputs, startupHigh, now, inputs)) {
            shutdown(startupHigh);
            return false;
        }
        return true;
    }
    bool configure(uint16_t outputs, uint16_t startupHigh, uint32_t now,
                   uint16_t inputs = 0) override {
        if (_closing || !_inputsLeased || !valid(outputs, startupHigh, inputs)) return false;
        auto& chip = Chip::instance();
        if (!outputs && _outputsLeased) {
            if (!chip.release(&_outputsLeased)) return outputFault();
            _outputsLeased = false;
            _outputFault = false;
        } else if (outputs && !_outputsLeased) {
            String error;
            _outputsLeased = chip.acquire(&_outputsLeased, Chip::Role::Outputs, error, _safeHigh);
            if (!_outputsLeased || !chip.initialize(&_outputsLeased)) return outputFault();
            _shadow = _safeHigh;
        } else if (outputs) {
            if (_outputFault) return false;
            const uint8_t retired = _outputs & ~outputs;
            if (retired && !chip.write(&_outputsLeased, retired, retired & _safeHigh)) return outputFault();
            _shadow = (_shadow & ~retired) | (retired & _safeHigh);
        }
        _outputs = outputs;
        _inputs = inputs;
        _valid = false;
        _lastAttempt = now - _interval;
        return poll(now);
    }
    bool poll(uint32_t now) override {
        if (_closing || !_inputsLeased || _outputFault) return false;
        if (static_cast<uint32_t>(now - _lastAttempt) < _interval) return healthy(now);
        _lastAttempt = now;
        if (!Chip::instance().readInputs(this, _levels)) {
            _valid = false;
            if (_failures < 255) ++_failures;
            return false;
        }
        if (!healthy(now)) ++_generation;
        _sampledAt = now;
        _failures = 0;
        _valid = true;
        return true;
    }
    bool writeChannel(uint8_t channel, bool high, uint32_t now) override {
        if (!healthy(now) || !_outputsLeased || !supportsChannel(channel)) return false;
        const uint8_t bit = 1U << channel;
        if (!(_outputs & bit)) return false;
        if (!Chip::instance().write(&_outputsLeased, bit, high ? bit : 0)) return outputFault();
        _shadow = high ? _shadow | bit : _shadow & ~bit;
        return true;
    }
    bool readChannel(uint8_t channel, bool output, uint32_t now, bool& high) const override {
        if (!healthy(now) || !supportsChannel(channel)) return false;
        const uint8_t bit = 1U << channel;
        if (!((output ? _outputs : _inputs) & bit)) return false;
        high = ((output ? _shadow : _levels) & bit) != 0;
        return true;
    }
    bool healthy(uint32_t now) const override {
        return initialized() && static_cast<uint32_t>(now - _sampledAt) <= 3UL * _interval;
    }
    bool initialized() const override { return !_closing && _valid && !_outputFault; }
    uint32_t generation() const override { return _generation; }
    uint32_t sampledAt() const override { return _sampledAt; }
    uint8_t failures() const override { return _failures; }
    bool closing() const override { return _closing; }
    IoExpanderResult shutdown(uint16_t) override {
        _closing = true;
        auto& chip = Chip::instance();
        // Release restores the verified board level, never a caller-provided mask.
        if (_outputsLeased && !chip.release(&_outputsLeased)) return IoExpanderResult::Busy;
        _outputsLeased = false;
        if (_inputsLeased && !chip.release(this)) return IoExpanderResult::Busy;
        _inputsLeased = false;
        return IoExpanderResult::Ok;
    }
private:
    bool valid(uint16_t outputs, uint16_t startupHigh, uint16_t inputs) const {
        return !(inputs & ~Chip::DIN) && !(outputs & ~Chip::DOUT) &&
            !(outputs & ~channelMask()) && !(startupHigh & ~channelMask()) &&
            !(outputs & (startupHigh ^ _safeHigh));
    }
    bool outputFault() {
        _outputFault = true;
        _failures = 1;
        return false;
    }
    const uint8_t _safeHigh;
    uint8_t _inputs = 0, _outputs = 0, _levels = 0, _shadow = 0, _failures = 0;
    uint16_t _interval = 20;
    uint32_t _lastAttempt = 0, _sampledAt = 0, _generation = 0;
    bool _inputsLeased = false, _outputsLeased = false, _valid = false, _closing = false, _outputFault = false;
};
} // namespace FastBee
#endif
