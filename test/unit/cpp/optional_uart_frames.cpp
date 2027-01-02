#include "core/UartFrameCodec.h"
#include "core/UartFramePolicy.h"
#include <cassert>
#include <cstring>
#include <map>
#include <string>
#include <vector>

using namespace FastBee::UartFrames;

struct HardwareSerial {
    void start() { _eventTask = this; }
protected:
    void* _eventTask = nullptr;
};
#define ESP_ARDUINO_VERSION_MAJOR 3
#include "frame_task.inc"
#undef ESP_ARDUINO_VERSION_MAJOR

enum class PeripheralType { UART, Other };
struct Binding {
    std::string id = "a";
    PeripheralType type = PeripheralType::UART;
    bool enabled = true;
    int pinCount = 2, pins[2] = {1, 2};
    struct {
        struct {
            Settings frame{};
            int baudRate = 9600, dataBits = 8, stopBits = 1, parity = 0;
        } uart;
    } params;
};

static void admissionAndImports() {
    using Budget = FastBee::MemoryBudget;
    const auto runFree = Budget::PERIPH_EXEC_MIN_DRAM, runLargest = Budget::PERIPH_EXEC_MIN_LARGEST;
    assert(hasHeadroom(runFree, runLargest));
    assert(!hasHeadroom(runFree - 1, runLargest) && !hasHeadroom(runFree, runLargest - 1));
    for (uint32_t floor : {36U * 1024, 40U * 1024}) {
        assert(hasHeadroom(floor, 8192, floor));
        assert(!hasHeadroom(floor - 1, 8192, floor) && !hasHeadroom(floor, 8191, floor));
    }
    HardwareSerial serial;
    assert(!UartTaskView::allocated(serial));
    serial.start();
    assert(UartTaskView::allocated(serial));
    Binding a;
    a.params.uart.frame.mode = Binary;
    a.params.uart.frame.periodSec = 1;
    auto b = a;
    b.id = "b"; b.pins[0] = 3; b.pins[1] = 4;
    std::map<std::string,Binding> current{{a.id,a}};
    auto allowed = [&](const std::vector<Binding>& proposed) {
        return importAllowed(current, proposed, PeripheralType::UART);
    };
    assert(allowed({a}) && !allowed({}) && !allowed({a,b}));
    auto raw = a;
    raw.params.uart.frame = {};
    assert(!allowed({raw}));
    auto changed = a;
    changed.params.uart.frame.head = 10;
    assert(!allowed({changed}));
    changed = a; changed.pins[0] = 5;
    assert(!allowed({changed}));
    changed = a; changed.enabled = false;
    assert(!allowed({changed}));
    current.emplace(b.id,b);
    assert(!allowed({a,b}));
    current.clear();
    assert(!allowed({a}) && allowed({raw}) && allowed({changed}));
    current.emplace(raw.id,raw);
    assert(!allowed({changed}));

    struct Context {
        int code = 0;
        void sendError(int, int value, const char*) { code = value; }
    } context;
    auto* ctx = &context;
    constexpr int request = 1;
    std::string requestedAction = "frame";
    auto config = a;
    int dispatches = 0;
    const auto custom = [&] {
#include "frame_read_guard.inc"
        ++dispatches;
    };
    custom();
    assert(!context.code && dispatches == 1);
    config = raw; custom();
    assert(context.code == 409 && dispatches == 1);
    config = a; config.type = PeripheralType::Other; context.code = 0; custom();
    assert(context.code == 409 && dispatches == 1);
#undef FASTBEE_ENABLE_UART_FRAMES
#define FASTBEE_ENABLE_UART_FRAMES 0
    const auto trimmed = [&] {
#include "frame_read_guard.inc"
        ++dispatches;
    };
#undef FASTBEE_ENABLE_UART_FRAMES
#define FASTBEE_ENABLE_UART_FRAMES 1
    config = raw; context.code = 0; trimmed();
    assert(context.code == 409 && dispatches == 1);
    requestedAction = ""; context.code = 0; trimmed();
    assert(!context.code && dispatches == 2);
}

struct SnapshotStream {
    std::string data;
    size_t pos = 0;
    int snapshots = 0, reads = 0, failAt = -1;
    int failSnapshot = -1, firstSnapshotLimit = -1;
    bool badCount = false;
    int available() {
        ++snapshots;
        if (badCount || snapshots == failSnapshot) return -1;
        const int pending = static_cast<int>(data.size() - pos);
        if (snapshots == 1 && firstSnapshotLimit >= 0 && firstSnapshotLimit < pending)
            return firstSnapshotLimit;
        return pending;
    }
    int read() {
        assert(pos < data.size());
        if (reads++ == failAt) return -1;
        return static_cast<unsigned char>(data[pos++]);
    }
};

static void pollSnapshots() {
    using Poll = Receiver::Poll;
    Settings s{};
    s.mode = Binary;
    s.head = 0xa5;
    s.periodSec = 1;
    Receiver rx;
    assert(rx.begin(s, 1));
    uint8_t wire[MaxWire];
    const size_t length = encode(s, "frame:0005", 10, wire);
    assert(length == 6);
    const std::string frame(reinterpret_cast<const char*>(wire), length);
    SnapshotStream input;
    size_t n = 0;
    uint64_t now = 0;
    const auto poll = [&](Poll expected, bool suspended = false, int snapshots = 1) {
        const int calls = input.snapshots, reads = input.reads;
        now += 1000;
        n = 999;
        assert(rx.poll(input, now, suspended, n, [] { return true; }) == expected);
        assert(input.snapshots == calls + snapshots && input.reads - reads <= 255);
        if (expected != Poll::Ready) assert(!n && !rx.sample().known);
    };
    input.data = frame + std::string(128 - length, 'x');
    poll(Poll::Ready);
    assert(n == 128 && rx.sample().value == 5 && rx.sample().accepted == 1);
    input.data += frame + std::string(129 - length, 'x');
    poll(Poll::Discarded, false, 2);
    assert(rx.sample().accepted == 1 && input.pos == input.data.size());
    poll(Poll::Ready);
    assert(!n);
    input.data += frame + frame;
    input.failAt = input.reads + static_cast<int>(length);
    poll(Poll::Failed);
    assert(input.reads == input.failAt + 1 && rx.sample().accepted == 1);
    poll(Poll::Discarded, false, 2);
    input.badCount = true;
    poll(Poll::Failed);
    input.badCount = false;
    poll(Poll::Ready);
    input.data += frame;
    poll(Poll::Ready);
    assert(rx.sample().known && rx.sample().accepted == 2);
    input.data += frame;
    poll(Poll::Discarded, true, 2);
    assert(rx.sample().accepted == 2);

    // A stale owner cannot even inspect the stream. A fault observed with
    // the final byte must invalidate the entire staged frame before decoding.
    assert(rx.begin(s, 2));
    input = {};
    input.data = frame;
    assert(rx.poll(input, now, false, n, [] { return false; }) == Poll::Failed);
    assert(!n && !input.snapshots && !input.reads);
    assert(rx.begin(s, 3));
    assert(rx.poll(input, now, false, n, [&] { return input.pos < length; }) == Poll::Failed);
    assert(!n && !rx.sample().accepted && !rx.sample().known && input.pos == length);
    assert(rx.begin(s, 4));
    input = {};
    input.data = std::string(300, 'x');
    assert(rx.poll(input, now, false, n, [&] { return !input.pos; }) == Poll::Failed);
    assert(input.pos == 1 && !n);
    assert(rx.begin(s, 5));
    input = {};
    input.data = frame;
    poll(Poll::Ready);
    assert(rx.sample().known && rx.sample().accepted == 1 && !rx.sample().lost);

    // Additional bytes appeared after the snapshot. A failed check at the
    // end of the next drain still cannot release the input barrier.
    input = {};
    input.firstSnapshotLimit = 129;
    input.data = std::string(129, 'x') + frame;
    poll(Poll::Discarded, false, 2);
    assert(input.pos == 129);
    input.failSnapshot = input.snapshots + 2;
    poll(Poll::Failed, false, 2);
    input.data += frame;
    poll(Poll::Discarded, false, 2);
    assert(rx.sample().accepted == 1);
    // The binary decoder requires a separately observed idle interval.
    input.data += frame;
    poll(Poll::Ready);
    assert(!rx.sample().known && rx.sample().accepted == 1);
    poll(Poll::Ready);
    input.data += frame;
    poll(Poll::Ready);
    assert(rx.sample().known && rx.sample().accepted == 2);

#if FASTBEE_ENABLE_LORA_UART
    s.mode = LoRa;
    s.head = 0;
    s.node = 7;
    s.batch = 42;
    s.newBatch = true;
    assert(rx.begin(s, 6));
    const std::string tail = "\nT1,7,42,1,0*67BA\n";
    input = {};
    input.data = std::string(255, 'x') + tail;
    poll(Poll::Discarded);
    assert(input.pos == 255);
    input.failAt = input.reads;
    poll(Poll::Failed);
    assert(input.pos == 255 && input.reads == 256);
    poll(Poll::Discarded, false, 2);
    assert(input.pos == input.data.size() && !rx.sample().accepted);
    poll(Poll::Ready);
    assert(!n && !rx.sample().known);
    input.data += tail;
    poll(Poll::Ready);
    assert(rx.sample().known && rx.sample().accepted == 1 && rx.sample().sequence == 1);

    // A one-second sender has a fresh record before every scheduler turn.
    // Recover without an empty turn, only after seeing a new LF.
    assert(rx.begin(s, 7));
    input = {};
    input.data = std::string(129, 'x');
    poll(Poll::Discarded, false, 2);
    input.data += tail.substr(1);
    poll(Poll::Ready);
    assert(n && !rx.sample().known && !rx.sample().accepted);
    input.data += tail.substr(1);
    poll(Poll::Ready);
    assert(n && rx.sample().known && rx.sample().accepted == 1 && rx.sample().sequence == 1);
#endif
}

int main() {
    admissionAndImports();
    pollSnapshots();
    Receiver rx;
    uint8_t wire[MaxWire] = {};
    Settings c{};
    c.mode = Binary;
    c.periodSec = 2;
    c.head = 0xa5;
    c.offset = 1;
    assert(!rx.begin(c, 0));
    assert(rx.begin(c, 7) && rx.generation() == 7);
    assert(crc(reinterpret_cast<const uint8_t*>("123456789"), 9) == 0x29b1);
    auto n = encode(c, "frame:00FFfe", 12, wire);
    assert(n == 7 && wire[0] == 0xa5 && wire[1] == 3 && wire[2] == 0);
    for (size_t j = 0; j < n - 1; ++j) rx.push(wire[j], 32);
    assert(!rx.sample().known);
    rx.push(wire[n-1], 42);
    assert(rx.sample().value == -2 && rx.sample().fresh(6042) && !rx.sample().fresh(6043));
    assert(!rx.sample().fresh(1));
    for (unsigned i = 0; i < 3; ++i)
        for (size_t j = 0; j < n; ++j) rx.push(wire[j], 99);
    assert(rx.sample().accepted == 4);
    wire[3] ^= 4;
    for (size_t j = 0; j < n; ++j) rx.push(wire[j], 140);
    assert(rx.sample().badCrc == 1 && rx.sample().receivedMs == 99);
    rx.push(c.head, UINT32_MAX - 49);
    rx.idle(449);
    assert(rx.sample().timeouts == 0);
    rx.idle(450);
    assert(rx.sample().timeouts == 1);
    rx.push(c.head, 501);
    rx.push(97, 501);
    assert(rx.sample().rejected == 2);
    rx.loss(600);
    assert(!rx.sample().known && rx.sample().lost == 1);
    rx.stop();
    assert(!rx.generation() && !rx.sample().known);
    assert(!encode(c, "frame:0g", 8, wire));
    assert(!encode(c, "frame:000", 9, wire));
    assert(!encode(c, "plain:00", 8, wire));
    assert(!encode(c, "frame:$value", 12, wire));
    const std::string big = "frame:" + std::string(194, 'A');
    assert(!encode(c, big.data(), big.size(), wire));
    n = encode(c, big.data(), big.size() - 2, wire);
    assert(n == MaxWire);
    assert(rx.begin(c, 8));
    for (size_t i = 0; i < n; ++i) rx.push(wire[i], 0x100000005ULL);
    assert(rx.sample().fresh(0x100000006ULL) && rx.sample().value == -21846);
    c.fixedLength = 2;
    assert(!valid(c));
    c.fixedLength = 3;
    c.littleEndian = 1;
    assert(rx.begin(c, 9));
    assert(!encode(c, "frame:0102", 10, wire));
    n = encode(c, "frame:AA3412", 12, wire);
    assert(n == 6);
    for (size_t i = 0; i < n; ++i) rx.push(wire[i], 200);
    assert(rx.sample().accepted == 1 && rx.sample().value == 0x1234);
    c.fixedLength = 97;
    assert(!valid(c));
    c = {};
    c.mode = LoRa;
    c.node = 7;
    c.batch = 42;
    c.periodSec = 10;
    assert(!rx.begin(c, 11));
    c.newBatch = true;
    assert(!encode(c, "frame:0102", 10, wire));
#if FASTBEE_ENABLE_LORA_UART
    BatchFence batches;
    Settings confirmed = c;
    assert(confirmBatch({}, confirmed, true) && batches.allows(confirmed));
    Settings unchanged = confirmed;
    assert(confirmBatch(confirmed, unchanged, false) && unchanged.newBatch);
    batches.consume(confirmed);
    assert(!confirmed.newBatch && !batches.allows(unchanged));
    unchanged = confirmed;
    assert(confirmBatch(confirmed, unchanged, true) && !unchanged.newBatch);
    Settings other = confirmed;
    other.node = 8;
    assert(!confirmBatch(confirmed, other, true));
    other.batch = 43;
    assert(!confirmBatch(confirmed, other, false));
    assert(confirmBatch(confirmed, other, true) && batches.allows(other));
    batches.consume(other);
    assert(!confirmBatch(other, confirmed, true) && !batches.allows(c));
    batches.remember(42);
    assert(batches.highest == 43);
    batches.remember(UINT16_MAX);
    assert(!batches.allows(c));
    assert(rx.begin(c, 12));
    const auto feed = [&](const std::string& text, uint32_t at) {
        for (unsigned char ch : text) rx.push(ch, at);
    };
    const char* first = "T1,7,42,65535,2350*EDCC\n";
    const char* second = "T1,7,42,0,-125*7F28\n";
    const char* third = "T1,7,42,1,0*67BA\n";
    feed(first, 300);
    feed(first, 399);
    assert(rx.sample().duplicate == 1 && rx.sample().receivedMs == 300);
    feed(second, 450);
    assert(rx.sample().value == -125 && rx.sample().sequence == 0);
    feed(first, 500);
    feed("T1,7,43,0,2150*3E80\n", 550);
    assert(rx.sample().outOfOrder == 1 && rx.sample().wrongSource == 1 && rx.sample().receivedMs == 450);
    feed("T1,7,42,", 600);
    rx.idle(1100);
    feed(third, 1110);
    assert(rx.sample().timeouts == 1 && rx.sample().accepted == 2);
    rx.loss(1250);
    feed(third, 1300);
    assert(!rx.sample().known);
    feed(std::string("a\0b\n", 4), 1350);
    feed(std::string(161, 'x') + "\n", 1400);
    feed("T1,7,42,1,0*67BB\n", 1500);
    assert(rx.sample().badCrc == 1 && !rx.sample().known);
    feed(third, 1550);
    assert(rx.sample().value == 0 && rx.sample().fresh(31550) && !rx.sample().fresh(31551));
    c.batch = 43;
    assert(rx.begin(c, 13) && !rx.sample().known);
    feed(first, 1600);
    assert(rx.sample().wrongSource == 1 && !rx.sample().known);
    feed("T1,7,43,0,2150*3E80\n", 1700);
    assert(rx.sample().value == 2150);
#else
    assert(!valid(c) && !rx.begin(c, 12));
#endif
}
