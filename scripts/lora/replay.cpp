// Offline L1 diagnostic: process files in order, never open a serial port.
#include "TemperatureProbe.h"
#include <charconv>
#include <cstdio>
#include <filesystem>
#include <fstream>
#include <string_view>
#include <vector>

using Probe = FastBee::TemperatureProbe;
using Result = Probe::Result;

static bool number(std::string_view text, uint32_t& value) {
    const auto end = text.data() + text.size();
    const auto parsed = std::from_chars(text.data(), end, value);
    return parsed.ec == std::errc{} && parsed.ptr == end;
}

template <typename Consume>
static bool readFile(const char* path, Consume consume) {
    std::error_code error;
    if (!std::filesystem::is_regular_file(path, error)) return false;
    std::ifstream file(path, std::ios::binary);
    if (!file) return false;
    char byte;
    while (file.get(byte)) {
        if (!consume(static_cast<uint8_t>(byte))) return false;
    }
    return file.eof() && !file.bad();
}

// Host only. Count exact arrivals separately from receiver order admission.
struct Reference {
    struct Entry { int16_t value; bool seen; };
    std::vector<Entry> entries;
    uint16_t first = 0;
    unsigned matched = 0;
    uint64_t repeated = 0;

    bool load(const char* path, Probe expected) {
        const auto add = [&](uint16_t seq, int16_t value) {
            if (entries.empty()) first = seq;
            if (entries.size() >= 4096 || static_cast<uint16_t>(seq - first) != entries.size())
                return Result::Unexpected;
            entries.push_back({value, false});
            return Result::None;
        };
        return readFile(path, [&](uint8_t byte) {
            const auto result = expected.push(byte, 0, add);
            return result == Result::None || result == Result::Valid;
        }) && expected.finish() == Result::None && !entries.empty();
    }

    Result operator()(uint16_t seq, int16_t value) {
        if (entries.empty()) return Result::None;
        const auto index = static_cast<uint16_t>(seq - first);
        if (index >= entries.size()) return Result::Unexpected;
        auto& entry = entries[index];
        if (entry.value != value) return Result::Mismatch;
        if (entry.seen) ++repeated;
        else {
            entry.seen = true;
            ++matched;
        }
        return Result::None;
    }
};

static int usage() {
    std::fputs("Usage: replay --bind NODE BATCH [--expect REF] FILE [FILE | --idle MS | --loss | --bind NODE BATCH]...\n"
               "Regular files only. Reference must be one consecutive batch (1..4096), no rebind.\n", stderr);
    return 2;
}

int main(int argc, char** argv) {
    constexpr const char* names[] = {
        "none", "valid", "timeout", "lostBytes", "oversize", "invalidByte", "truncated",
        "format", "checksum", "unknownNode", "wrongBatch", "duplicate", "outOfOrder",
        "unexpected", "mismatch"
    };
    constexpr size_t count = static_cast<size_t>(Result::Count);
    static_assert(sizeof(names) / sizeof(*names) == count);
    uint64_t counters[count] = {};
    const auto record = [&](Result result) {
        if (result != Result::None) ++counters[static_cast<size_t>(result)];
    };
    if (argc < 5 || std::string_view(argv[1]) != "--bind") return usage();
    Probe probe;
    Reference reference;
    uint32_t now = 0;
    bool hasFile = false;
    for (int i = 1; i < argc; ++i) {
        const std::string_view arg(argv[i]);
        if (arg == "--bind") {
            if (!reference.entries.empty()) return usage();
            record(probe.finish());  // a partial record cannot cross a binding boundary
            uint32_t node, batch;
            if (i + 2 >= argc || !number(argv[i + 1], node) || !number(argv[i + 2], batch) ||
                node > UINT16_MAX || batch > UINT16_MAX ||
                !probe.bind(static_cast<uint16_t>(node), static_cast<uint16_t>(batch))) return usage();
            i += 2;
        } else if (arg == "--expect") {
            if (i != 4 || ++i >= argc || !reference.load(argv[i], probe)) return usage();
        } else if (arg == "--idle") {
            uint32_t ms;
            if (++i >= argc || !number(argv[i], ms)) return usage();
            now += ms;
            record(probe.idle(now));
        } else if (arg == "--loss") {
            record(probe.lostBytes(now));
        } else {
            if (!readFile(argv[i], [&](uint8_t byte) {
                record(probe.push(byte, now, reference));
                return true;
            })) return usage();
            hasFile = true;
        }
    }
    if (!hasFile) return usage();
    record(probe.finish());
    bool ok = counters[static_cast<size_t>(Result::Valid)] != 0;
    for (size_t i = 1; i < count; ++i) {
        if (counters[i]) std::printf("%s=%llu\n", names[i], static_cast<unsigned long long>(counters[i]));
        if (i != static_cast<size_t>(Result::Valid) && counters[i]) ok = false;
    }
    if (!reference.entries.empty()) {
        const auto expected = static_cast<unsigned>(reference.entries.size());
        std::printf("expected=%u\nmatched=%u\nmissing=%u\n", expected, reference.matched, expected - reference.matched);
        if (reference.repeated) std::printf("repeated=%llu\n", static_cast<unsigned long long>(reference.repeated));
        if (reference.matched != expected || reference.repeated) ok = false;
    }
    return ok ? 0 : 1;
}
