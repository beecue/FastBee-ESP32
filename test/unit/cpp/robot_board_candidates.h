#pragma once
#include "robot/RobotBoardYahboom.h"
#include "robot/RobotBleCandidate.h"
#include "MicroRosValidation.h"
#include "robot_bench_checks.h"
#include "robot/RobotBleService.h"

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
#if FASTBEE_ROBOT_BLE_PREVIEW
    using namespace FakeGatt;
    auto& radio = RobotBleService::instance();
    failed = true;
    assert(!radio.install() && !radio.install() && radio.retire() && radio.hostStopped());
    failed = false;
    assert(radio.install() && !radio.install() && !radio.hostStopped());
    assert(rx && rx->min_key_size == 16 && (rx->flags & BLE_GATT_CHR_F_WRITE_AUTHEN));
    testMicros = 1000000;
    o = {42, 11, 1000, true, true, true, true};
    packet[2] = 11;
    packet[10] = 100;
    os_mbuf bytes{packet, sizeof(packet)};
    ble_gatt_access_ctxt ctx{BLE_GATT_ACCESS_OP_WRITE_CHR, &bytes};
    auto push = [&](int id) { return rx->access_cb(id, 0, &ctx, rx->arg); };
    peer.sec_state.bonded = true;
    assert(!radio.attach(7, link));
    peer.sec_state.bonded = false;
    assert(!radio.attach(9, link) && radio.attach(7, link));
    uint8_t statusPacket[14]{};
    os_mbuf response{statusPacket, sizeof(statusPacket)};
    ble_gatt_access_ctxt readCtx{BLE_GATT_ACCESS_OP_READ_CHR, &response};
    auto read = [&]() { return rx[1].access_cb(7, 20, &readCtx, rx[1].arg); };
    assert(!read() && statusPacket[2] == 11 && !statusPacket[1] && !statusPacket[6]);
    ble_gap_event event{};
    event.type = BLE_GAP_EVENT_SUBSCRIBE;
    event.subscribe = {7, 20, true};
    assert(radio.gap(event) && notices == 1 && !payload[1]);
    assert(push(9) && !push(7) && radio.poll().action == Action::Drive);
    assert(notices == 2 && !std::memcmp(payload, packet, sizeof(packet)));
    assert(!read() && !std::memcmp(statusPacket, packet, sizeof(packet)));
    peer.sec_state.encrypted = false;
    assert(push(7) == BLE_ATT_ERR_INSUFFICIENT_AUTHEN && radio.poll().action == Action::Idle);
    peer.sec_state.encrypted = true;
    assert(!radio.attach(7, link));
    ++o.generation;
    bytes.size = 13;
    assert(radio.attach(7, link) && push(7) == BLE_ATT_ERR_INVALID_ATTR_VALUE_LEN);
    ++o.generation;
    assert(radio.attach(7, link) && !radio.disconnect(4));
    link.clean = false;
    assert(!radio.retire() && !radio.hostStopped() && push(7) && !radio.install());
    link.clean = true;
    assert(radio.retire() && radio.hostStopped() && radio.install());
    assert(!radio.attach(7, link));
    ++o.generation;
    assert(radio.attach(7, link) && radio.gap(event));
    event.subscribe.cur_notify = false;
    assert(radio.gap(event) && read() && push(7));
    ++o.generation;
    event.subscribe.cur_notify = true;
    notifyFail = true;
    assert(radio.attach(7, link) && !radio.gap(event) && read());
    notifyFail = false;
    ++o.generation;
    assert(radio.attach(7, link) && radio.gap(event));
    packet[1] = 3;
    packet[2] = uint8_t(o.generation);
    packet[10] = 20;
    bytes.size = 14;
    assert(!push(7) && payload[1] == 3 && payload[6] == 1);
    testMicros += 21000;
    assert(radio.poll().action == Action::Idle && !payload[1] && payload[6] == 1);
    event.type = BLE_GAP_EVENT_ENC_CHANGE;
    event.enc_change = {7, 1};
    assert(radio.gap(event) && read());
    ++o.generation;
    assert(radio.attach(7, link) && radio.stopGap() && terminations == 1 && read());
    event.type = BLE_GAP_EVENT_DISCONNECT;
    event.disconnect.conn.conn_handle = 7;
    assert(!radio.attach(7, link) && !radio.stopGap() && radio.gap(event));
    ++o.generation;
    assert(radio.attach(7, link) && radio.gap(event) && radio.retire() && radio.hostStopped());
    struct Host final : RobotBleSession::Host {
        uint32_t epoch = 0;
        bool init = false, start = false, drained = true;
        bool initialize(uint32_t n) override { assert(n > epoch); epoch = n; return init; }
        bool run(uint32_t n) override { assert(n == epoch); return start; }
        bool shutdown(uint32_t n) override { assert(n == epoch); return drained; }
    } host;
    auto& session = RobotBleSession::instance();
    assert(!session.start(host) && radio.cold());
    host.init = true;
    failed = true;
    assert(!session.start(host) && radio.cold());
    failed = false;
    assert(!session.start(host) && radio.cold());
    host.start = true;
    const auto epoch = session.start(host);
    assert(epoch && !session.start(host) && !session.attach(epoch-1, 7, link));
    ++o.generation;
    o.sampledMs = uint32_t(testMicros / 1000);
    assert(session.attach(epoch, 7, link) && !session.attach(epoch, 7, link));
    packet[1] = 1;
    packet[2] = uint8_t(o.generation);
    assert(!push(7) && session.poll(epoch).action == Action::Drive);
    host.drained = false;
    testMicros += 51000;
    assert(session.poll(epoch).action == Action::Idle);
    assert(session.pending() && !session.start(host) && push(7));
    host.drained = true;
    assert(session.stop() && !session.pending() && radio.cold());
    const auto next = session.start(host);
    ++o.generation;
    o.sampledMs = uint32_t(testMicros / 1000);
    assert(next > epoch && session.attach(next, 7, link));
    assert(!session.gap(epoch, event) && radio.active());
    link.clean = false;
    assert(!session.gap(next, event) && session.pending());
    link.clean = true;
    assert(session.stop() && session.stop() && radio.cold());
#endif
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
    if (mode == "bench") benchChecks(c, board);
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
