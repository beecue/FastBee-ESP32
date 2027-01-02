#pragma once
#include "robot/RobotYahboomBench.h"

static void benchChecks(Yahboom::FourMotorCandidate& worksheet, RobotBoardProfile& board) {
    using Bench = Yahboom::FourMotorBench;
    static TestGate gate(worksheet.gateReview);
    static RobotSerialPort port(MicroRosSerial{}, nullptr);
    board.motionSafety = &gate;
    board.battery = &local;
    board.ros = &local;
    board.serial = &port;
    board.verifySensor = [](const char*, const PeripheralConfig&, uint8_t, const PeripheralConfig*) { return false; };
    using Factory = Yahboom::FourMotorFactory;
    using Port = Factory::Port;
    struct Simulation final : Factory::Observers {
        Bench::Sample sampleData{};
        unsigned active = 0, fail = 2;
        bool release = false, online = true;
        bool open(Port p) override {
            assert(active == unsigned(p));
            return active++ != fail;
        }
        bool sample(Bench::Sample& out) override {
            assert(active == 5);
            out = sampleData;
            return online;
        }
        bool close(Port p) override {
            assert(active == unsigned(p) + 1);
            if (!release) return false;
            --active;
            return true;
        }
    } sim;
    static Factory factory(worksheet, board, local, local);
    auto other = board;
    std::strcpy(other.commissioned.pcbRevision, "YB-EET01-V1.0");
    Factory wrong(worksheet, other, local, local);
    assert(!wrong.startup() && !wrong.begin(sim));
    static Bench bench(worksheet, board, local, local);
    board = bench.board();
    assert(board.chassis && board.chassis->authority == &local && !board.chassis->board->approval);
    assert(board.aux && board.aux->board.tilt.maxDeg == 20 && !board.aux->approval);
    for (unsigned i = 0; i < 4; ++i) {
        const auto& wheel = board.chassis->board->wheels[i];
        assert(wheel.pwm.first == worksheet.pins[i*4] && wheel.pwm.second == worksheet.pins[i*4+1]);
        assert(wheel.counter.pinA == worksheet.pins[i*4+2] && wheel.counter.pinB == worksheet.pins[i*4+3]);
        assert(wheel.counterSlot == i && !wheel.pwm.owner && !wheel.counter.pulsesPerRev);
    }
    Bench::Sample s;
    auto scan = [&](uint32_t now) { return bench.inspect(s, now, 32768, 16384); };
    assert(scan(1) & Bench::Identity);
    s.sampledMs = s.sensorsMs = s.gateMs = s.agentMs = 100;
    s.flash = boardFlash;
    s.psram = boardRam;
    s.freeInternal = 64000;
    s.largestBlock = 18000;
    s.batteryMv = 12000;
    s.lowMv = 10600;
    s.counterMask = s.idleMask = 15;
    testMicros = 99000;
    s.gateId = 42;
    s.inhibited = s.deadline = s.resetInput = s.imu = s.lidar = s.agent = true;
    assert(!scan(100) && !scan(101) && !bench.recent(2));
    assert(!factory.begin(sim) && sim.active == 3 && factory.pending());
    assert(!factory.begin(sim) && !factory.startup() && !factory.poll(100, 1, 1));
    sim.release = true;
    assert(factory.close() && !sim.active && !factory.pending());
    for (sim.fail = 0; sim.fail < 5; ++sim.fail) assert(!factory.begin(sim) && !sim.active);
    sim.sampleData = s;
    assert(factory.begin(sim) && factory.poll(100, 32768, 16384));
    sim.online = false;
    assert(!factory.poll(101, 32768, 16384) && !sim.active && factory.diagnostics().seenFaults());
    sim.online = true;
    assert(factory.begin(sim) && factory.poll(102, 32768, 16384) && factory.close());
    const auto* assembledProfile = factory.startup();
    assert(assembledProfile && !factory.startup() && !factory.begin(sim));
    assert(assembledProfile->yahboom != &worksheet);
    board = *assembledProfile; // This is the profile subsequently passed through the real registrar.
    // A rollback also puts each independent sample timestamp in the future.
    assert(scan(99) == (Bench::Clock | Bench::Power | Bench::Sensors | Bench::Agent));
    assert(scan(100) == Bench::Clock); // Valid samples, still behind the last accepted clock.
    gate.state.idleSignalConfirmed = false;
    assert(scan(102) == Bench::Power);
    gate.state.idleSignalConfirmed = true;
    worksheet.occupiedPins = 1ULL << 8;
    assert(scan(103) == Bench::Wiring);
    worksheet.occupiedPins = 0;
    s.largestBlock = 1000;
    assert(scan(104) == Bench::Memory);
    s.largestBlock = 18000;
    s.batteryMv = s.lowMv;
    assert(scan(105) == Bench::Battery);
    s.inhibited = false;
    s.counterMask = 7;
    assert(scan(106) == (Bench::Power | Bench::Battery | Bench::Feedback));
    assert(scan(1200) & Bench::Agent);
    assert((bench.seenFaults() & Bench::Sensors) && bench.recent(7) && !bench.recent(8));
    assert(!gate.arms && !registered);

    using D = Yahboom::FourWheelDiagnosis;
    D diagnosis{};
    D::Trace traces[4]{};
    for (unsigned i = 0; i < 4; ++i) {
        auto& t = traces[i];
        t.targetRpm = i % 2 ? -60 : 60;
        t.travelRevs = 5;
        t.spinRevs = i < 2 ? -1 : 1;
        for (unsigned j = 0; j < 10; ++j) {
            t.stampMs[j] = 0xffffffd0u + 20*j;
            t.rpm[j] = j < 2 ? t.targetRpm/2 : t.targetRpm;
            t.duty[j] = i % 2 ? -400 : 400;
        }
    }
    assert(diagnosis.evaluate(traces, 1000, 2) && diagnosis.trackMm == 200);
    assert(diagnosis.wheels[0].settledMs == 40 && diagnosis.wheels[3].meanErrorPct == 10);
    traces[0].duty[4] = 1000;
    traces[1].stampMs[2] = traces[1].stampMs[1];
    traces[2].rpm[3] = -30;
    traces[3].rpm[8] = -90;
    assert(!diagnosis.evaluate(traces, 1000, 2) && !diagnosis.trackMm);
    assert(diagnosis.wheels[0].faults == D::Saturated && diagnosis.wheels[1].faults == D::Timing);
    assert(diagnosis.wheels[2].faults == D::Reverse && diagnosis.wheels[3].faults == (D::Overshoot | D::Unsettled));
    for (auto& rpm : traces[0].rpm) rpm = 0;
    traces[2].spinRevs = -1;
    traces[3].rpm[5] = NAN;
    assert(!diagnosis.evaluate(traces, 1000, 2));
    assert(diagnosis.wheels[0].faults & D::Stall);
    assert(diagnosis.wheels[2].faults & D::Geometry);
    assert(diagnosis.wheels[3].faults & D::Input);
    D::Trace step{};
    D::Proposal pi{};
    step.targetRpm = -100;
    for (unsigned i = 0; i < 10; ++i) {
        step.stampMs[i] = 0xffffffd0u + i*20;
        step.duty[i] = -400;
        step.rpm[i] = -100.f * (1 - 1.f / (1u << i));
    }
    assert(D::suggest(step, pi) && std::fabs(pi.kp - .08f) < .0001f &&
           std::fabs(pi.kiPerSecond - 4) < .001f && pi.finalError < .001f);
    step.duty[3]++;
    assert(!D::suggest(step, pi) && !pi.kp && !pi.kiPerSecond);
    step.duty[3]--;
    step.rpm[4] = NAN;
    assert(!D::suggest(step, pi));
    step.rpm[4] = -60;
    assert(!D::suggest(step, pi));
}
