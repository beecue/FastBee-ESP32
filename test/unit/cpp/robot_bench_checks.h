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
}
