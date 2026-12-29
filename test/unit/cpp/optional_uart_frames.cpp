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

int main() {
    admissionAndImports();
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
