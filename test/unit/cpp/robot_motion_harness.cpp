#include "robot/MotionControl.h"
#include "robot/MotionPid.h"
#ifdef MOTION_REPORT_TEST
#include "MotionReport.h"
#endif
#include <cassert>
#include <cfloat>
#include <cmath>

#if defined(MOTION_EXPECT_DISABLED)
static_assert(!FASTBEE_ENABLE_PID_CONTROL && !FASTBEE_ENABLE_MOTOR_CLOSED_LOOP &&
              !FASTBEE_ENABLE_CHASSIS && !FASTBEE_ENABLE_ODOMETRY);
#endif

#if FASTBEE_ENABLE_PID_CONTROL || FASTBEE_ENABLE_CHASSIS
using namespace FastBee;
using namespace FastBee::Robot;

static bool nearValue(double a, double b, double tolerance = 1e-4)
{
    return std::abs(a - b) < tolerance;
}
#endif

#if FASTBEE_ENABLE_PID_CONTROL
static void testPid()
{
    static_assert(sizeof(MotionPid) < 512);
    MotionPid pid;
    MotionPidConfig cfg{7, 8, 9, 2, 100000, 120000, 2, 10, 1, -10, 10, 3};
    assert(!pid.begin({}));
    MotionPidConfig bad = cfg;
    bad.ki = NAN;
    assert(!pid.begin(bad));
    bad = cfg;
    bad.periodUs = UINT32_MAX;
    assert(!pid.begin(bad));
    bad = cfg;
    bad.minimum = bad.maximum;
    assert(!pid.begin(bad));
    assert(pid.begin(cfg));
    assert(!pid.begin(cfg));
    float out = 42;
    auto now = UINT32_MAX - uint32_t{50000};
    MotionPidSample sample{7, 2, now, 0, true};
    const auto step = [&](float target)
    {
        return pid.step(now, 9, target, sample, out);
    };
    assert(pid.step(now, 10, 1, sample, out) == MotionPidResult::Rejected && out == 0);
    assert(step(1) == MotionPidResult::Output && nearValue(out, 3));
    now += 50000;
    assert(step(1) == MotionPidResult::Waiting && out == 0);
    now += 50000;
    sample.stampUs = now;
    assert(step(2) == MotionPidResult::Output && nearValue(out, 7)); // no derivative kick
    for (int i = 0; i < 100; ++i)
    {
        sample.stampUs = now += cfg.periodUs;
        assert(step(1000) == MotionPidResult::Output && out == 10);
    }
    sample.stampUs = now += cfg.periodUs;
    assert(step(-1) == MotionPidResult::Output && nearValue(out, 0)); // no windup
    sample.stampUs = now += cfg.periodUs;
    sample.value = 5;
    assert(step(5) == MotionPidResult::Output && out == -10); // sudden measurement change
    assert(pid.track(now, 9, 6, sample, 4));
    sample.stampUs = now += cfg.periodUs;
    assert(step(6) == MotionPidResult::Output && nearValue(out, 4));
    assert(!pid.track(now, 9, 6, sample, 11));
    assert(step(6) == MotionPidResult::Rejected);
    sample.stampUs = now += cfg.periodUs;
    assert(step(6) == MotionPidResult::Output && nearValue(out, 3));
    now += cfg.periodUs;
    assert(step(6) == MotionPidResult::Rejected); // repeated observation
    assert(step(6) == MotionPidResult::Rejected); // retry cannot restore an already consumed value
    sample.stampUs = now - cfg.maxAgeUs;
    assert(step(6) == MotionPidResult::Rejected);
    sample.stampUs = now + 1;
    assert(step(6) == MotionPidResult::Rejected);
    sample.stampUs = now;
    sample.value = NAN;
    assert(step(6) == MotionPidResult::Rejected && out == 0);
    sample.value = 0;
    assert(step(INFINITY) == MotionPidResult::Rejected);
    sample.unit = 3;
    assert(step(6) == MotionPidResult::Rejected);
    sample.unit = 2;
    sample.sourceId = 4;
    assert(step(6) == MotionPidResult::Rejected);
    sample.sourceId = 7;
    sample.valid = false;
    assert(step(6) == MotionPidResult::Rejected);
    sample.valid = true;
    assert(step(1) == MotionPidResult::Rejected);
    sample.stampUs = now += cfg.periodUs;
    assert(step(1) == MotionPidResult::Output);
    sample.stampUs = now += 2 * cfg.periodUs;
    assert(step(1) == MotionPidResult::Rejected); // missed deadline, no catch-up
    assert(step(1) == MotionPidResult::Rejected); // no retry with the overdue frame
    pid.end();
    assert(step(1) == MotionPidResult::Rejected);
    assert(pid.begin(cfg));
    assert(step(1) == MotionPidResult::Output && nearValue(out, 3));
    sample.stampUs = now += cfg.periodUs;
    assert(step(FLT_MAX) == MotionPidResult::Rejected && out == 0);
}
#endif

#if FASTBEE_ENABLE_MOTOR_CLOSED_LOOP || FASTBEE_ENABLE_CHASSIS
static_assert(sizeof(MotionControl) <= 4096);
using Permit = OrdinaryControl::Permit;
using Source = OrdinaryControl::Source;
static const Permit local{{Source::Rule, 5}, 6, 1};
static const Permit web{{Source::Http, 7}, 8, 2};

static MotionConfig configuration(uint8_t count = 2)
{
    MotionConfig c;
    c.commandTimeoutUs = 100000;
    c.leaseTimeoutUs = 500000;
    c.maxSampleAgeUs = 5000;
    c.maxPermille = 800;
    c.closedLoop = FASTBEE_ENABLE_MOTOR_CLOSED_LOOP;
    c.layout.count = count;
#if FASTBEE_ENABLE_CHASSIS
    c.layout.differential = true;
    c.layout.diameterM = 0.2f;
    c.layout.trackM = 0.4f;
    c.layout.maxSpeedMps = 1;
    c.layout.maxAccelMps2 = 100;
#endif
#if FASTBEE_ENABLE_ODOMETRY
    c.odometry = true;
#endif
#if FASTBEE_ENABLE_MOTOR_CLOSED_LOOP || FASTBEE_ENABLE_ODOMETRY
    c.stallTimeoutUs = 30000;
    c.stallTargetRpm = 20;
    c.movingRpm = 5;
#endif
    for (uint8_t i = 0; i < count; ++i)
    {
        auto& w = c.layout.wheel[i];
        w.motorId = 10 + i;
        w.driveSign = (i % 2) ? -1 : 1;
        w.maxRpm = 300;
        w.maxRpmPerSecond = 6000;
#if FASTBEE_ENABLE_CHASSIS
        w.left = i % 2 == 0;
        w.gearRatio = 2;
#endif
#if FASTBEE_ENABLE_MOTOR_CLOSED_LOOP || FASTBEE_ENABLE_ODOMETRY
        w.feedbackId = 20 + i;
        w.feedbackSign = w.driveSign;
        w.countsPerRev = 600;
        w.maxMeasuredRpm = 400;
#endif
#if FASTBEE_ENABLE_MOTOR_CLOSED_LOOP
        c.pid[i] = {w.feedbackId, w.motorId, 200, MotionRpmUnit, MotionPeriodUs, 5000, 2, 0, 0, -800, 800, 0};
#endif
    }
    return c;
}

struct TestSink final : MotionSink
{
    int writes = 0;
    int stops = 0;
    bool canStop = true;
    bool canWrite = true;
    int16_t last[MotionMaxWheels]{};
    MotionControl* interrupt = nullptr;

    bool write(const Permit& permit, const int16_t* demand, uint8_t count) override
    {
        assert(permit.generation && count && count <= MotionMaxWheels);
        ++writes;
        for (uint8_t i = 0; i < count; ++i)
        {
            last[i] = demand[i];
            if (!canWrite) return false; // partial group update
        }
        if (interrupt) interrupt->requestEmergency();
        return true;
    }
    bool stop() override
    {
        ++stops;
        if (!canStop) return false;
        for (auto& value : last) value = 0;
        return true;
    }
};

struct Rig
{
    MotionConfig config;
    MotionControl control;
    TestSink sink;
    uint32_t now = UINT32_MAX - 16000; // exercise rollover in the first two frames
    explicit Rig(uint8_t count = 2) : config(configuration(count)) {}

    MotionInputs inputs(int delta = 0) const
    {
        MotionInputs input{};
        input.interlocksOk = input.permitCurrent = true;
        input.stoppedConfirmed = delta == 0;
        for (uint8_t i = 0; i < config.layout.count; ++i)
        {
            const auto& w = config.layout.wheel[i];
            input.wheel[i] = {w.feedbackId, now, MotionPeriodUs, delta * w.feedbackSign, true};
        }
        return input;
    }

    bool tick(int delta = 0)
    {
        now += MotionPeriodUs;
        return control.tick(now, inputs(delta));
    }

    void start(uint32_t timeout = 0)
    {
        assert(control.begin(config, sink, now));
        assert(!control.acquire(local, now));
        assert(tick());
        assert(control.acquire(local, now, timeout));
    }

    bool command(const Permit& permit, uint64_t sequence, float rpm, uint32_t age = 0)
    {
#if FASTBEE_ENABLE_CHASSIS
        if (config.layout.differential)
        {
            const float speed = rpm / MotionChassis::rpmPerMps(config.layout, 0);
            return control.drive(permit, sequence, now - age, now, speed, 0);
        }
#endif
        const float values[] = {rpm, rpm, rpm, rpm};
        return control.submit(permit, sequence, now - age, now, values, config.layout.count);
    }
};

static void testAdmissionAndOwnership()
{
    Rig r;
    auto invalid = r.config;
    invalid.layout.wheel[1].motorId = invalid.layout.wheel[0].motorId;
    assert(!r.control.begin(invalid, r.sink, r.now));
    invalid = r.config;
    invalid.maxPermille = 1001;
    assert(!MotionControl::valid(invalid));
    invalid = r.config;
    invalid.commandTimeoutUs = 0;
    assert(!MotionControl::valid(invalid));
    assert(!r.sink.stops && !r.sink.writes);
#if FASTBEE_ROBOT_PROFILE == 1
    assert(!MotionControl::valid(configuration(4)));
#endif
    r.start();
    const auto& state = r.control.status();
    assert(!r.control.begin(r.config, r.sink, r.now));
    assert(!r.control.acquire(web, r.now));
    Permit wrong = local;
    ++wrong.operation;
    assert(!r.command(wrong, 1, 100));
    wrong = local;
    ++wrong.actor.identity;
    assert(!r.control.revoke(wrong));
    assert(!r.command(local, 1, 100, 1)); // before grant
    assert(r.command(local, 1, -100));
    assert(r.command(local, 3, 100));
    assert(!r.command(local, 2, 10));
    assert(!r.command(local, 3, 0));
    assert(!r.sink.writes && state.sequence == 3 && state.appliedSequence == 0);
    assert(r.tick());
    assert(r.sink.writes == 1 && r.sink.last[0] > 0 && r.sink.last[1] < 0);
    assert(state.appliedSequence == 3 && nearValue(state.limitedRpm[0], 60));
    assert(!state.stoppedConfirmed);
    OrdinaryControl::Request review{};
    review.actor = web.actor;
    review.operation = web.operation;
    review.holdMs = OrdinaryControl::DefaultManualHoldMs;
    review.overrideConfirmed = true;
    review.reviewedGeneration = 7;
    assert(!r.control.retireForTakeover(review));
    review.reviewedGeneration = local.generation;
    auto staleReview = review;
    staleReview.operation = local.operation;
    assert(!r.control.retireForTakeover(staleReview));
    auto automated = review;
    automated.actor.source = Source::Mqtt;
    automated.holdMs = 0;
    assert(!r.control.retireForTakeover(automated));
    assert(r.control.retireForTakeover(review));
    assert(!r.control.retireForTakeover(review)); // competing review arrived after retirement
    assert(!r.control.acquire(web, r.now)); // stop ACK is not observation
    assert(!state.targetActive && !state.permit.generation && !r.sink.last[0]);
    assert(r.tick());
    assert(!r.control.acquire(local, r.now));
    Permit replay = web;
    replay.operation = local.operation;
    assert(!r.control.acquire(replay, r.now));
    assert(r.control.acquire(web, r.now));
    assert(!r.control.revoke(local));
    assert(!r.command(local, 4, 20));
    assert(r.tick() && r.sink.writes == 1); // no replay on new grant
    assert(r.command(web, 1, 80));
    assert(r.control.stop(web, 2));
    assert(!r.command(web, 1, 80));
    assert(!r.command(web, 3, 80)); // fresh stopped frame required
    assert(r.tick() && r.sink.writes == 1);
    assert(state.permit.generation == web.generation && !state.targetActive);
    assert(!r.command(web, 3, 80, MotionPeriodUs)); // delayed target from before stop confirmation
    assert(r.command(web, 3, 80));
    assert(r.tick());
    assert(r.command(web, 4, 0));
    assert(!r.sink.last[0] && state.appliedSequence == 4);
    assert(r.control.revoke(web));
    assert(r.control.end());
}

static void testTimeoutAndFaults()
{
    Rig r;
    r.start(2 * MotionPeriodUs);
    assert(r.command(local, 1, 80));
    assert(r.tick());
    assert(!r.tick());
    const auto& state = r.control.status();
    assert(state.fault == MotionFault::CommandExpired && !state.permit.generation && !r.sink.last[0]);
    assert(!r.command(local, 2, 80) && r.tick());
    assert(r.control.acquire(web, r.now));
    assert(r.command(web, 1, 80));
    r.now += MotionPeriodUs;
    auto frame = r.inputs();
    frame.permitCurrent = false;
    assert(!r.control.tick(r.now, frame));
    assert(state.fault == MotionFault::PermitLost && !state.permit.generation && !state.locked);
    assert(r.tick() && r.sink.writes == 1);
    assert(r.control.end());

    Rig expired;
    expired.config.leaseTimeoutUs = expired.config.commandTimeoutUs = MotionPeriodUs * 2;
    expired.start();
    assert(expired.tick());
    assert(expired.command(local, 1, 60));
    assert(!expired.tick() && expired.control.status().fault == MotionFault::LeaseExpired);
    assert(!expired.sink.writes);

    Rig interlock;
    interlock.start();
    assert(interlock.command(local, 1, 50));
    interlock.now += MotionPeriodUs;
    frame = interlock.inputs();
    frame.interlocksOk = false;
    assert(!interlock.control.tick(interlock.now, frame));
    assert(interlock.control.status().fault == MotionFault::Interlock);
    assert(!interlock.control.reset() && !interlock.sink.writes);
    assert(!interlock.tick());
    assert(interlock.control.reset() && !interlock.command(local, 2, 50));

    Rig late;
    late.start();
    assert(late.command(local, 1, 80));
    late.now += MotionPeriodUs;
    assert(!late.tick());
    assert(late.control.status().fault == MotionFault::Timing && !late.sink.writes);
    const auto& missed = late.control.status().timing;
    assert(missed.cycles == 2 && missed.rejectedIntervals == 1 && missed.maxIntervalUs == 2 * MotionPeriodUs);
    assert(missed.maxDeviationUs == MotionPeriodUs && missed.outsideOneMs == 1);
    assert(!late.tick() && late.control.reset());
    assert(late.tick() && !late.sink.writes);

    Rig jitter;
    jitter.start();
    const auto advance = [&](uint32_t elapsed)
    {
        jitter.now += elapsed;
        auto input = jitter.inputs();
        for (auto& wheel : input.wheel) wheel.elapsedUs = elapsed;
        return jitter.control.tick(jitter.now, input);
    };
    assert(advance(11000) && advance(7999) && advance(11001));
    const auto& timing = jitter.control.status().timing;
    assert(timing.cycles == 4 && timing.rejectedIntervals == 0 && timing.outsideOneMs == 1);
    assert(timing.maxDeviationUs == 1001 && timing.maxIntervalUs == 11001);

    Rig invalid;
    invalid.start();
    assert(invalid.command(local, 1, 80) && invalid.tick());
    assert(!invalid.command(local, 2, NAN));
    assert(invalid.control.status().fault == MotionFault::InvalidTarget && !invalid.sink.last[0]);
}

static void testPriorityAndRecovery()
{
    Rig r;
    r.start();
    const auto& state = r.control.status();
    for (uint64_t i = 1; i <= 1000; ++i) assert(r.command(local, i, 20));
    r.control.requestEmergency();
    assert(!r.tick() && state.estop && state.locked);
    assert(!r.sink.writes && !state.targetActive && !state.permit.generation);
    assert(!r.control.reset());
    assert(!r.tick() && state.stoppedConfirmed);
    assert(r.control.reset() && !r.sink.writes);
    assert(!r.command(local, 1001, 60));
    assert(r.control.acquire(web, r.now));
    r.sink.interrupt = &r.control;
    assert(r.command(web, 1, 60));
    assert(!r.tick() && state.estop && r.sink.writes == 1);
    assert(!r.sink.last[0] && !state.permit.generation);
    assert(r.control.end());
    assert(r.control.begin(r.config, r.sink, r.now));
    assert(!r.tick() && state.estop); // teardown cannot clear emergency lock
    assert(r.control.reset());
    assert(!r.control.acquire(web, r.now)); // generation watermark survives re-entry
    assert(r.control.end());

    Rig busy;
    busy.start();
    busy.sink.canWrite = false;
    busy.sink.canStop = false;
    assert(busy.command(local, 1, 50));
    assert(!busy.tick());
    const auto& failed = busy.control.status();
    assert(failed.fault == MotionFault::Output && failed.outputUnknown && failed.locked);
    assert(!busy.tick() && busy.sink.writes == 1);
    assert(!busy.control.reset() && !busy.control.end());
    assert(!busy.control.begin(busy.config, busy.sink, busy.now));
    busy.sink.canStop = true;
    assert(busy.control.emergencyStop() && !busy.sink.last[0]);
    assert(!busy.tick() && busy.control.reset());
    assert(!failed.outputUnknown && !failed.permit.generation);
    assert(busy.control.end());

    Rig initial;
    initial.sink.canStop = false;
    assert(!initial.control.begin(initial.config, initial.sink, initial.now));
    assert(initial.control.status().locked && !initial.control.end());
    initial.sink.canStop = true;
    assert(initial.control.end());

    Rig cycles;
    for (uint64_t i = 1; i <= 100; ++i)
    {
        const Permit current{{Source::Http, 1}, i, i};
        assert(cycles.control.begin(cycles.config, cycles.sink, cycles.now));
        assert(cycles.tick());
        assert(cycles.control.acquire(current, cycles.now));
        assert(cycles.command(current, 1, 60));
        assert(cycles.tick());
        assert(cycles.control.end() && !cycles.sink.last[0]);
        assert(!cycles.command(current, 2, 60));
    }
    assert(cycles.sink.writes == 100);
}

#if FASTBEE_ENABLE_MOTOR_CLOSED_LOOP
static void testClosedLoop()
{
    Rig single(1);
#if FASTBEE_ENABLE_CHASSIS
    single.config.layout.differential = false;
#endif
#if FASTBEE_ENABLE_ODOMETRY
    single.config.odometry = false;
#endif
    single.start();
    assert(single.command(local, 1, 100) && single.tick());
    assert(single.sink.last[0] == 120);
    assert(single.tick(4) && single.sink.last[0] == 120); // 100 target, 40 measured, proportional gain 2
    assert(single.tick(10) && !single.sink.last[0]);
    assert(single.command(local, 2, -100));
    assert(single.tick(4) && !single.sink.last[0]);
    assert(single.tick(1) && !single.sink.last[0]); // no reversal while coasting
    assert(single.tick(0) && single.sink.last[0] < 0);
    assert(single.tick(-2) && single.sink.last[0] < 0);
    assert(!single.tick(2) && single.control.status().fault == MotionFault::Reversed);
    assert(!single.sink.last[0] && !single.control.reset());
    assert(!single.tick() && single.control.reset());
    assert(single.tick() && !single.sink.last[0]);

    auto invalid = configuration();
    invalid.layout.wheel[1].feedbackId = invalid.layout.wheel[0].feedbackId;
    assert(!MotionControl::valid(invalid));
    invalid = configuration();
    invalid.pid[0].outputId = invalid.layout.wheel[1].motorId;
    assert(!MotionControl::valid(invalid));
    invalid = configuration();
    invalid.pid[1].periodUs = 20000;
    assert(!MotionControl::valid(invalid));
}
#endif

#if FASTBEE_ENABLE_MOTOR_CLOSED_LOOP || FASTBEE_ENABLE_ODOMETRY
static void testFeedbackFaults()
{
    auto invalid = configuration();
    invalid.stallTimeoutUs = 0;
    assert(!MotionControl::valid(invalid));
    invalid = configuration();
    invalid.movingRpm = invalid.stallTargetRpm;
    assert(!MotionControl::valid(invalid));

    Rig stale;
    assert(stale.control.begin(stale.config, stale.sink, stale.now));
    assert(stale.tick());
    stale.now += stale.config.maxSampleAgeUs;
    assert(!stale.control.acquire(local, stale.now)); // stale before the next scheduled cycle
    stale.now += MotionPeriodUs - stale.config.maxSampleAgeUs;
    assert(stale.control.tick(stale.now, stale.inputs()) && stale.control.acquire(local, stale.now));
    stale.now += stale.config.maxSampleAgeUs;
    assert(!stale.command(local, 1, 100));
    assert(stale.control.stop(local, 2)); // no fresh sample required to stop

    Rig stalled;
    stalled.start();
    assert(stalled.command(local, 1, 100) && stalled.tick());
    assert(stalled.tick() && stalled.tick());
    assert(stalled.command(local, 2, 90)); // refreshing the request never resets stall time
    assert(!stalled.tick() && stalled.control.status().fault == MotionFault::Stall);
    assert(stalled.control.status().faultWheel == 0);
    assert(!stalled.sink.last[0] && !stalled.sink.last[1]);

    Rig reversed;
    reversed.start();
    assert(reversed.command(local, 1, 80) && reversed.tick());
    reversed.now += MotionPeriodUs;
    auto reverseFrame = reversed.inputs(1);
    reverseFrame.wheel[1].delta *= -1;
    assert(!reversed.control.tick(reversed.now, reverseFrame));
    assert(reversed.control.status().fault == MotionFault::Reversed);
    assert(reversed.control.status().faultWheel == 1);
    assert(!reversed.sink.last[0] && !reversed.sink.last[1]);

    Rig simultaneous;
    simultaneous.start(MotionPeriodUs * 2);
    assert(simultaneous.command(local, 1, 60) && simultaneous.tick());
    simultaneous.now += MotionPeriodUs;
    auto loss = simultaneous.inputs();
    loss.wheel[1].valid = false;
    const int stops = simultaneous.sink.stops;
    assert(!simultaneous.control.tick(simultaneous.now, loss));
    const auto& locked = simultaneous.control.status();
    assert(locked.locked && locked.fault == MotionFault::Feedback && locked.faultWheel == 1);
    assert(simultaneous.sink.stops == stops + 1 && !locked.permit.generation);
    assert(!simultaneous.tick() && simultaneous.control.reset() && locked.faultWheel == MotionMaxWheels);

    constexpr uint8_t count = FASTBEE_ROBOT_PROFILE == 1 ? 2 : 4;
    for (unsigned fault = 0; fault < 7; ++fault)
    {
        Rig r(count);
        r.start();
        assert(r.command(local, 1, 100) && r.tick());
        assert(r.sink.last[count - 1] < 0);
        r.now += MotionPeriodUs;
        auto frame = r.inputs(1);
        auto& bad = frame.wheel[count - 1];
        switch (fault)
        {
            case 0: bad.valid = false; break;
            case 1: bad.feedbackId = 1234; break;
            case 2: bad.elapsedUs = 0; break;
            case 3: bad.delta = INT64_MIN; break;
            case 4: bad.stampUs -= MotionPeriodUs; break;
            case 5:
                for (auto& s : frame.wheel) s.stampUs -= r.config.maxSampleAgeUs;
                break;
            case 6:
                for (auto& s : frame.wheel) s.stampUs += 1;
                break;
        }
        assert(!r.control.tick(r.now, frame));
        const auto& state = r.control.status();
        assert(!state.feedbackValid && state.fault == MotionFault::Feedback && state.locked);
        for (auto value : r.sink.last) assert(!value);
        assert(!r.tick(1) && !r.control.reset()); // moving, even if feedback recovered
        assert(!r.tick() && r.control.reset());
        assert(!r.command(local, 2, 50) && r.sink.writes == 1);
#if FASTBEE_ENABLE_ODOMETRY
        assert(!r.control.pose().valid && r.control.resetOdometry());
        for (int i = 0; i < 5; ++i) assert(r.tick());
        assert(r.control.pose().valid);
#endif
    }
}
#endif
#endif

#if FASTBEE_ENABLE_CHASSIS
static void testDifferential()
{
    auto l = configuration().layout;
    float rpm[MotionMaxWheels]{};
    float speed = 0;
    float yaw = 0;
    assert(MotionChassis::split(l, 0.5f, 0, rpm));
    assert(nearValue(rpm[0], 95.49296586) && rpm[0] == rpm[1]);
    assert(MotionChassis::split(l, -0.5f, 0, rpm));
    assert(rpm[0] < 0 && rpm[0] == rpm[1]);
    assert(MotionChassis::split(l, 0, 1, rpm));
    assert(rpm[0] == -rpm[1] && rpm[0] < 0);
    assert(MotionChassis::twist(l, rpm, speed, yaw));
    assert(nearValue(speed, 0) && nearValue(yaw, 1));
    assert(MotionChassis::split(l, 0.9f, 1.5f, rpm)); // 0.6 / 1.2 -> 0.5 / 1
    assert(MotionChassis::twist(l, rpm, speed, yaw));
    assert(nearValue(speed, 0.75) && nearValue(yaw, 1.25));
    l.wheel[0].left = false;
    l.wheel[1].left = true;
    assert(MotionChassis::twist(l, rpm, speed, yaw) && nearValue(yaw, -1.25));
    l.wheel[0].left = true;
    assert(!MotionChassis::valid(l));
    l = configuration().layout;
    l.diameterM = 0;
    assert(!MotionChassis::split(l, 0, 0, rpm));
    l = configuration().layout;
    l.trackM = NAN;
    assert(!MotionChassis::valid(l));
    l = configuration().layout;
    l.wheel[1].gearRatio = 0;
    assert(!MotionChassis::valid(l));
    l = configuration().layout;
    l.wheel[0].motorId = l.wheel[1].motorId;
    assert(!MotionChassis::valid(l));
    l = configuration(4).layout;
    l.wheel[2].gearRatio = 4;
    l.wheel[2].maxRpm = 120;
    assert(MotionChassis::split(l, 1, 0, rpm));
    assert(nearValue(rpm[2], 120) && nearValue(rpm[0], 60) && nearValue(rpm[3], 60));
    assert(MotionChassis::twist(l, rpm, speed, yaw) && nearValue(yaw, 0));
    assert(!MotionChassis::split(l, INFINITY, 0, rpm));

    Rig r;
    r.config.layout.maxAccelMps2 = 1;
    r.start();
    assert(!r.control.submit(local, 1, r.now, r.now, rpm, 2));
    assert(r.control.drive(local, 1, r.now, r.now, 0.9f, 1.5f) && r.tick());
    const auto& limited = r.control.status().limitedRpm;
    assert(MotionChassis::twist(r.config.layout, limited, speed, yaw));
    assert(nearValue(speed, 0.0075) && nearValue(yaw, 0.0125));
#if !FASTBEE_ENABLE_MOTOR_CLOSED_LOOP && !FASTBEE_ENABLE_ODOMETRY
    assert(!r.control.status().feedbackValid); // never invent measured speed in open loop
#endif
}
#endif

#if FASTBEE_ENABLE_ODOMETRY
static void testOdometry()
{
    constexpr double pi = 3.14159265358979323846;
    constexpr double distance = pi * 0.2 / 1200 * 5;
    Rig r(4);
    MotionOdometry odom;
    const auto& pose = odom.pose();
    const auto& layout = r.config.layout;
    const auto feed = [&](int left, int right)
    {
        r.now += MotionPeriodUs;
        auto frame = r.inputs();
        for (uint8_t i = 0; i < layout.count; ++i)
        {
            const auto& w = layout.wheel[i];
            frame.wheel[i].delta = (w.left ? left : right) * w.feedbackSign;
        }
        return odom.update(layout, frame.wheel, r.now);
    };
    for (int i = 0; i < 4; ++i) assert(feed(1, 1) && !pose.valid);
    assert(feed(1, 1) && pose.valid && pose.stampUs == r.now);
    assert(nearValue(pose.xM, distance, 1e-8) && nearValue(pose.yM, 0));
    assert(nearValue(pose.speedMps, distance / 0.05) && nearValue(pose.yawRadps, 0));
    for (int i = 0; i < 5; ++i) assert(feed(-1, -1));
    assert(nearValue(pose.xM, 0, 1e-8) && pose.speedMps < 0);
    assert(nearValue(pose.distanceM, 2 * distance, 1e-8) && nearValue(pose.signedDistanceM, 0));
    for (int i = 0; i < 5; ++i) assert(feed(-1, 1));
    const double turn = 2 * distance / 0.4;
    assert(nearValue(pose.yawRad, turn, 1e-8) && nearValue(pose.speedMps, 0));
    assert(nearValue(pose.yawRadps, turn / 0.05));
    assert(nearValue(pose.distanceM, 2 * distance, 1e-8));
    odom.reset();
    for (int i = 0; i < 200; ++i) assert(feed(-24, 24));
    assert(nearValue(pose.turnRad, 4 * pi) && nearValue(pose.yawRad, 0) && pose.distanceM == 0);
    r.config.layout.wheel[0].gearRatio = 1;
    assert(!feed(1, 1) && !pose.valid); // no mixing of different calibrations
    r.config.layout.wheel[0].gearRatio = 2;
    odom.reset();
    for (int i = 0; i < 5; ++i) assert(feed(0, 2));
    assert(nearValue(pose.xM, 0.2 * std::sin(turn), 1e-8));
    assert(nearValue(pose.yM, 0.2 * (1 - std::cos(turn)), 1e-8));
    r.now += MotionPeriodUs;
    assert(!feed(1, 1) && !pose.valid);
    assert(!feed(1, 1)); // the missing distance cannot be reconstructed
    odom.reset();
    assert(feed(0, 0) && !pose.valid);
    auto stale = r.inputs();
    assert(!odom.update(layout, stale.wheel, r.now));
}

static void testCalibration()
{
    auto layout = configuration().layout;
    MotionReference straight[] = {{1, 1.1}, {-1, -1.1}, {2, 2.2}, {-2, -2.2}};
    MotionReference turns[] = {{5, 4}, {-5, -4}, {10, 8}, {-10, -8}};
    MotionCalibration before;
    assert(MotionCalibration::estimate(layout, straight, 4, turns, 4, before));
    assert(nearValue(before.suggestedDiameterM, 0.22) && nearValue(before.suggestedTrackM, 0.55));
    assert(nearValue(before.worstDistanceErrorM, 0.2) && nearValue(before.worstTurnErrorRad, 2));
    assert(!before.within(0.01, 0.02) && nearValue(layout.diameterM, 0.2));

    layout.diameterM = before.suggestedDiameterM;
    layout.trackM = before.suggestedTrackM;
    MotionReference recheckM[] = {{1.002, 1}, {-1.001, -1}, {1.501, 1.5}, {-1.499, -1.5}};
    MotionReference recheckRad[] = {{3, 3}, {-3, -3}, {6.01, 6}, {-6, -6}};
    MotionCalibration after;
    assert(MotionCalibration::estimate(layout, recheckM, 4, recheckRad, 4, after));
    assert(after.within(0.01, 0.02) && !after.within(0.001, 0.02));
    assert(!after.within(0.01, 0.005) && !after.within(INFINITY, 0.02));
    assert(!MotionCalibration::estimate(layout, straight, 3, turns, 4, after));
    assert(!after.within(1, 1)); // invalid batch cannot report a perfect zero error
    assert(!MotionCalibration::estimate(layout, nullptr, 4, turns, 4, after));
    assert(!MotionCalibration::estimate(layout, straight, 4, turns, 17, after));
    auto missing = layout;
    missing.wheel[0].countsPerRev = 0;
    assert(!MotionCalibration::estimate(missing, straight, 4, turns, 4, after));
    straight[0] = {-1, -1};
    assert(!MotionCalibration::estimate(layout, straight, 4, turns, 4, after));
    straight[0] = {-1, 1};
    assert(!MotionCalibration::estimate(layout, straight, 4, turns, 4, after));
    straight[0] = {1, 1};
    turns[0].reference = NAN;
    assert(!MotionCalibration::estimate(layout, straight, 4, turns, 4, after));
}
#endif

#ifdef MOTION_REPORT_TEST
static void testMotionReport()
{
    JsonDocument report;
    MotionStatus snapshot;
    auto layout = configuration(4).layout;
    auto out = report.to<JsonObject>();
    MotionReport::wheels(out, snapshot, layout);
    assert(out["wheelRpm"].isNull());
    snapshot.feedbackValid = true;
    snapshot.measuredRpm[0] = -40;
    snapshot.measuredRpm[3] = 90;
    layout.wheel[3].gearRatio = 0;
    MotionReport::wheels(out, snapshot, layout);
    assert(out["wheelRpm"].isNull());
    layout.wheel[3].gearRatio = 3;
    MotionReport::wheels(out, snapshot, layout);
    assert(out["wheelRpm"].size() == 4 && out["wheelRpm"][0] == -20 && out["wheelRpm"][3] == 30);
    layout = configuration(2).layout;
    MotionReport::wheels(out, snapshot, layout);
    assert(out["wheelRpm"].size() == 2 && out["wheelRpm"][1] == 0);

    MotionPose pose;
    pose.stampUs = UINT32_MAX - 19999;
    pose.distanceM = 3;
    pose.signedDistanceM = -1.5;
    pose.turnRad = 7;
    MotionReport::odometry(out, pose, 0);
    assert(out["odometry"].isNull() && out["distanceM"].isNull());
    pose.valid = true;
    pose.speedMps = NAN;
    MotionReport::odometry(out, pose, 0);
    assert(out["odometry"].isNull() && out["distanceM"].isNull());
    pose.speedMps = -0.5f;
    pose.yawRadps = 0.25f;
    MotionReport::odometry(out, pose, 40000);
    assert(out["odometry"].isNull() && out["distanceM"].isNull());
    MotionReport::odometry(out, pose, 39999);
    assert(out["distanceM"] == 3 && out["odometry"]["signedDistanceM"] == -1.5);
    assert(out["odometry"]["turnRad"] == 7 && out["odometry"]["ageMs"] == 59);
    assert(out["odometry"]["speedMps"] == -0.5 && out["odometry"]["yawRadps"] == 0.25);
    assert(out["odometry"]["stampUs"] == pose.stampUs);

    JsonDocument request;
    constexpr char trial[] = R"({"action":"estimateGeometry","revision":7,"straight":[[1,1.1],[-1,-1.1],[2,2.2],[-2,-2.2]],"turns":[[5,4],[-5,-4],[10,8],[-10,-8]]})";
    static_assert(sizeof(trial) - 1 <= 256);
    assert(!deserializeJson(request, trial));
    const auto preview = [&]() {
        return MotionReport::preview(request.as<JsonObjectConst>(), report.to<JsonObject>(), layout, 7);
    };
    assert(!preview());
    assert(report["preview"] == true && report["revision"] == 7);
    assert(nearValue(report["suggestedDiameterMm"].as<double>(), 220));
    assert(nearValue(report["suggestedTrackMm"].as<double>(), 550));
    assert(nearValue(report["worstDistanceErrorM"].as<double>(), 0.2));
    assert(nearValue(report["worstTurnErrorRad"].as<double>(), 2));
    assert(nearValue(layout.diameterM, 0.2) && nearValue(layout.trackM, 0.4));
    request["revision"] = 8;
    assert(preview() && report.size() == 0);
    request["revision"] = 7;
    request["generation"] = 1;
    assert(preview() && report.size() == 0);
    request.remove("generation");
    request["straight"][0][0] = "1";
    assert(preview() && report.size() == 0);
    request["straight"][0][0] = -1;
    assert(preview() && report.size() == 0);
    request["straight"][0][0] = 1;
    request["turns"].remove(3);
    assert(preview() && report.size() == 0);
}
#endif

int main()
{
#if FASTBEE_ENABLE_PID_CONTROL
    testPid();
#endif
#if FASTBEE_ENABLE_MOTOR_CLOSED_LOOP || FASTBEE_ENABLE_CHASSIS
    testAdmissionAndOwnership();
    testTimeoutAndFaults();
    testPriorityAndRecovery();
#endif
#if FASTBEE_ENABLE_MOTOR_CLOSED_LOOP
    testClosedLoop();
#endif
#if FASTBEE_ENABLE_MOTOR_CLOSED_LOOP || FASTBEE_ENABLE_ODOMETRY
    testFeedbackFaults();
#endif
#if FASTBEE_ENABLE_CHASSIS
    testDifferential();
#endif
#if FASTBEE_ENABLE_ODOMETRY
    testOdometry();
    testCalibration();
#endif
#ifdef MOTION_REPORT_TEST
    testMotionReport();
#endif
    return 0;
}
