#pragma once
#include "robot/RobotBoardYahboom.h"
#include "robot/RobotBleCandidate.h"
#include "MicroRosValidation.h"

static void serialBudget() {
    MicroRosConfig config{};
    using Type = MicroRosType;
    const Type types[]{Type::Imu, Type::Odometry, Type::Float32, Type::Twist, Type::Int32, Type::Int32, Type::UInt16};
    for (auto type : types) {
        const unsigned i = config.count++;
        auto& m = config.mappings[i];
        m.type = type;
        m.subscribe = i >= 3;
        m.hz = i == 2 ? 1 : i > 3 ? 10 : 20;
    }
    assert(MicroRosValidation::serialFits(config, 921600));
    assert(!MicroRosValidation::serialFits(config, 460800));
    assert(!MicroRosValidation::serialFits(config, 0));
    config.mappings[0].type = Type::LaserScan;
    assert(!MicroRosValidation::serialFits(config, 921600));
}

static void ble() {
    using Ble = RobotBleCandidate;
    using Action = Ble::Action;
    struct Adapter final : Ble::Link {
        Ble::Observation o{42, 1, 0, true, true, true, true};
        bool clean = true, revoke = false;
        unsigned ack = 0, releases = 0;
        Ble::Observation observe() const override { return o; }
        bool acknowledge(uint32_t gen, uint32_t seq) override {
            assert(gen == o.generation && seq);
            ++ack;
            if (revoke) o.permitted = false;
            return true;
        }
        bool release(uint32_t generation) override { ++releases; return generation == o.generation && clean; }
    } link;
    Ble service;
    auto& o = link.o;
    o.authenticated = false;
    assert(!service.attach(link, 0));
    o.authenticated = true;
    o.exclusive = false;
    assert(!service.attach(link, 0));
    o.exclusive = true;
    assert(service.attach(link, 0) && !service.attach(link, 0));
    uint8_t packet[14]{1, 1, 1, 0, 0, 0, 1, 0, 0, 0, 100, 0, 0, 0};
    auto send = [&](uint32_t now) {
        o.sampledMs = now;
        return service.receive(packet, sizeof(packet), now, now);
    };
    assert(send(0) && service.poll(0).action == Action::Drive);
    packet[1] = 2;
    packet[6] = 2;
    packet[10] = 30;
    assert(send(50) && service.poll(50).action == Action::Aim);
    packet[1] = 3;
    packet[6] = 3;
    assert(send(100) && service.poll(100).action == Action::Beep && service.poll(130).action == Action::Idle);
    packet[1] = 4;
    packet[6] = 4;
    packet[10] = 0;
    assert(send(131) && service.state() == Ble::State::Idle && !service.attach(link, 131));
    assert(link.ack == 3 && link.releases == 1);
    packet[1] = packet[6] = 1;
    for (uint8_t n = 2; n <= 10; ++n) {
        packet[2] = n;
        o = {42, n, 500, true, true, true, true};
        assert(service.attach(link, 500));
        switch (n) {
            case 2: assert(send(500) && !send(550)); break; // replay
            case 3: ++o.peer; assert(!send(500)); break;
            case 4: assert(!service.receive(packet, 13, 500, 500)); break;
            case 5: link.revoke = true; assert(!send(500)); link.revoke = false; break;
            case 6: assert(send(500)); o.sampledMs = 700; service.poll(700); break;
            case 7: packet[10] = 251; assert(!send(500)); packet[10] = 0; break;
            case 8: packet[2] = 7; assert(!send(500)); break;
            case 9: o.sampledMs = 580; assert(!service.receive(packet, 14, 500, 580)); break;
            case 10:
                link.clean = false;
                assert(!service.close() && service.state() == Ble::State::Cleanup && !service.attach(link, 500));
                link.clean = true;
                assert(service.close());
                break;
        }
        assert(service.state() == Ble::State::Idle && service.poll(500).action == Action::Idle);
    }
}

int main(int argc, char** argv) {
    assert(argc == 2);
    std::string mode(argv[1]);
    if (mode == "budget") { serialBudget(); return 0; }
    if (mode == "ble") { ble(); return 0; }
    boardFlash = 4u << 20;
    boardRam = 2u << 20;
    static Yahboom::FourMotorCandidate c;
    static auto board = Yahboom::candidateTemplate(c);
    std::memcpy(board.factoryMac, motionTestMac, 6);
    auto& id = board.commissioned;
    std::strcpy(id.pcbRevision, "YB-EET01-V2.0");
    id.wiringReview = 12;
    observed = id;
    board.observe = [](RobotBoardIdentity& result) { result = observed; return true; };
    c.strapsReviewed = c.cameraIsolated = c.consoleIsolated = true;
    c.lidarUart = 1;
    c.agentUart = 2;
    c.ledcNeeded = 6;
    c.ledcFree = 8;
    c.pcntFree = 4;
    c.bridgeReview = 25;
    c.calibrationReview = 26;
    c.gateReview = 27;
    c.independentCutoff = c.cutoffObserved = c.signalsIdle = c.localResetFeedback = c.deadlineObserved = true;
    const char* why = "AUX_YAHBOOM_N4R2_UNVERIFIED";
    if (mode == "revision") { std::strcpy(id.pcbRevision, "YB-EET01-V1.0"); why = "YB_REVISION_REQUIRED"; }
    if (mode == "capacity") { boardRam = 0; why = "BOARD_CAPACITY_MISMATCH"; }
    if (mode == "identity") { ++board.factoryMac[4]; why = "BOARD_ID_MISMATCH"; }
    if (mode == "relabel") { id.kind = RobotBoardKind::ReviewedS3; why = "YB_REVISION_REQUIRED"; }
    if (mode == "pins") { c.occupiedPins = 1ULL << 46; why = "YB_PIN_CONFLICT"; }
    if (mode == "duplicate") { c.pins[0] = c.pins[1]; why = "YB_PIN_CONFLICT"; }
    if (mode == "straps") { c.strapsReviewed = false; why = "YB_WIRING_REQUIRED"; }
    if (mode == "uart") { c.agentUart = c.lidarUart; why = "YB_UART_CONFLICT"; }
    if (mode == "resources") { c.ledcNeeded = 10; why = "YB_DRIVER_RESOURCES"; }
    if (mode == "gate") { c.deadlineObserved = false; why = "YB_INTERLOCK_REQUIRED"; }
    if (mode == "calibration") { c.calibrationReview = 0; why = "YB_CALIBRATION_REQUIRED"; }
#if FASTBEE_LOCAL_ROBOT_BSP
    supplied = &board;
    assert(!registerStartupRobotBoard() && assembled == 1);
#else
    assert(stageRobotBoard(board) && !registerStartupRobotBoard());
#endif
    assert(!registered && !counters && !stageRobotBoard(board));
    JsonDocument status;
    robotBoardStatus(status.to<JsonObject>());
    assert(status["board"]["reason"] == why && status["board"]["registered"] == false);
}
