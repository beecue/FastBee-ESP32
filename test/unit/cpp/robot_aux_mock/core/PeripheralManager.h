#pragma once
#include "core/PeripheralConfig.h"
#include "core/NativeOutputControl.h"
#include "core/SensorConfigEpoch.h"
#include <cassert>

class PeripheralManager {
    using Context = FastBee::OrdinaryControlContext;
    using Result = FastBee::OrdinaryControlResult;
    using Phase = FastBee::OrdinaryControl::Phase;
public:
    static PeripheralManager& getInstance() { static PeripheralManager pm; return pm; }
    PeripheralConfig peripherals[4]{};
    Result state[4]{};
    PeripheralRuntimeState uart{};
    uint64_t version = 20, next = 0;
    unsigned writes = 0, retired = 0;
    bool importing = false, unlocked = true, rejectTilt = false, failSilent = false, cleanup = true;
    int positions[2] = {-1, -1};
    GPIOState horn = GPIOState::STATE_HIGH;

    bool getMutex() const { return unlocked; }
    bool configurationImportPending() const { return importing; }
    uint64_t getConfigurationReviewVersion() const { return version; }
    int index(const String& id) const {
        for (int i = 0; i < 4; ++i) if (id == peripherals[i].id) return i;
        return -1;
    }
    PeripheralRuntimeState* getRuntimeState(const String& id) {
        return index(id) == 3 ? &uart : nullptr;
    }
    const PeripheralConfig* getPeripheral(const String& id) const {
        int i = index(id);
        return i < 0 ? nullptr : &peripherals[i];
    }
    GPIOState readPin(const String& id) const { assert(index(id) == 2); return horn; }
    bool getOrdinaryControlSnapshot(const String& id, Result& r) const {
        const int i = index(id);
        if (i < 0) return false;
        r = state[i];
        r.reason = "CONTROL_STATUS";
        r.cleanupConfirmed = r.phase == Phase::Idle;
        return true;
    }
    bool beginOrdinaryControl(FastBee::OrdinaryControl::Source source, uint64_t actor,
        uint32_t hold, bool force, uint64_t previous, const String& review, uint32_t epoch,
        const FastBee::UartEventOrigin&, Context& ctx) {
        assert(source == FastBee::OrdinaryControl::Source::Http && actor == 7);
        assert(hold > 1000 && !force && !previous && !review.length() && FastBee::SensorConfigEpoch::matches(epoch));
        ctx.request.actor = {source, actor};
        ctx.request.operation = ++next;
        return true;
    }
    bool write(int i, const Context& ctx, Result& r, bool ok) {
        assert(i >= 0 && ctx.request.operation);
        assert(state[i].phase == Phase::Idle || state[i].operation == ctx.request.operation);
        ++writes;
        r.actor = ctx.request.actor;
        r.operation = ctx.request.operation;
        r.phase = ok ? Phase::Executing : Phase::Fault;
        r.generation = writes;
        r.attempted = r.evaluated = true;
        r.accepted = ok;
        state[i] = r;
        return ok;
    }
    bool writeServoAngle(const String& id, int angle, const Context* ctx, Result* r) {
        const auto i = index(id);
        assert(i == 0 || i == 1);
        positions[i] = angle;
        return write(i, *ctx, *r, !(rejectTilt && i == 1));
    }
    bool submitOrdinaryDigital(const String& id, FastBee::DigitalOutputCommand level, uint32_t period,
                               const Context& ctx, Result& r) {
        assert(index(id) == 2 && !period);
        const bool high = level == FastBee::DigitalOutputCommand::High;
        assert(high || level == FastBee::DigitalOutputCommand::Low);
        if (!high || !failSilent) horn = high ? GPIOState::STATE_HIGH : GPIOState::STATE_LOW;
        return write(2, ctx, r, !(high && failSilent));
    }
    void finishOrdinaryControl(const Context& ctx, bool cancel) {
        assert(cancel && ctx.request.operation);
        ++retired;
        if (cleanup) for (auto& r : state) if (r.operation == ctx.request.operation) r = Result{};
    }
};
