#include "robot/SenseServices.h"
#include <array>
#include <cassert>
#include <cmath>
#include <cstring>
#include <esp_heap_caps.h>

using FastBee::SensorConfigEpoch;
using namespace FastBee::Robot;

#if FASTBEE_ENABLE_IMU_ICM42670P
struct ImuBus final : SenseImuBus {
    uint8_t regs[128]{};
    uint32_t now = 0;
    unsigned writes = 0, bursts = 0, loseAckAt = 0;
    bool busy = false, opened = false, online = true, closeBlocked = false;
    bool shortBurst = false, raced = false, intHigh = true, lostPowerAck = false;
    ImuBus() {
        regs[0x75] = 0x67;
        regs[0x35] = 0x30;
        regs[0x2b] = 0x10;
        regs[0x20] = regs[0x21] = 0x06;
    }
    bool open(const SenseImuConfig&) override {
        if (busy || opened) return false;
        opened = true;
        return true;
    }
    bool read(uint8_t reg, uint8_t* out, size_t len) override {
        assert(opened && reg + len <= sizeof(regs));
        if (!online) return false;
        if (reg == 0x0b) {
            assert(len == 12);
            ++bursts;
            if (shortBurst) return false;
            if (raced) regs[0x39] = 1;
        }
        std::memcpy(out, regs + reg, len);
        if (reg == 0x39) regs[reg] = 0;
        return true;
    }
    bool write(uint8_t reg, uint8_t value) override {
        assert(opened);
        if (!online) return false;
        ++writes;
        regs[reg] = value;
        return writes != loseAckAt && !(lostPowerAck && reg == 0x1f && value);
    }
    uint32_t clockMs() const override { return now; }
    bool interruptReady(bool& high) override { high = intHigh; return online; }
    bool close() override {
        assert(opened);
        if (closeBlocked) return false;
        opened = false;
        return true;
    }
    void sample(int16_t ax = 0, int16_t gx = 0) {
        // DS-000451 §15: accel xyz followed by gyro xyz, high byte first.
        const int16_t values[6] = {ax, 0, 8192, gx, 0, 0};
        for (unsigned i = 0; i < 6; ++i) {
            regs[0x0b + 2 * i] = static_cast<uint16_t>(values[i]) >> 8;
            regs[0x0c + 2 * i] = static_cast<uint8_t>(values[i]);
        }
        regs[0x39] = 1;
        now += 20;
    }
};

static void imuCases() {
    SenseImuConfig c;
    std::strcpy(c.busId, "imu-bus");
    std::strcpy(c.int1Id, "ready");
    c.epoch = SensorConfigEpoch::current();
    c.gyroDps = 500;
    c.accelG = 4;
    c.maxAgeMs = 100;
    ImuBus bus;
    static_assert(sizeof(SenseImu) <= 192, "Keep IDs and bench-only calibration scratch out of acquisition");
    SenseImu imu;
    assert(!imu.begin(c, bus, bus.now));
    c.address = 0x69;
    bus.busy = true;
    assert(!imu.begin(c, bus, bus.now) && !bus.opened);
    bus.busy = false;
    bus.online = false;
    assert(!imu.begin(c, bus, bus.now) && !bus.opened && !bus.writes);
    assert(imu.snapshot(bus.now).fault == SenseFault::Bus);
    bus.online = true;
    bus.regs[0x75] = 0x68;
    assert(!imu.begin(c, bus, bus.now) && !bus.opened && !bus.writes);
    assert(imu.snapshot(bus.now).fault == SenseFault::Identity);
    bus.regs[0x75] = 0x67;
    bus.regs[0x35] = 0;
    assert(!imu.begin(c, bus, bus.now) && !bus.writes);
    bus.regs[0x35] = 0x30;
    bus.loseAckAt = 2;
    assert(!imu.begin(c, bus, bus.now) && !bus.opened && bus.writes == 4);
    assert(bus.regs[0x20] == 6 && bus.regs[0x21] == 6 && !bus.regs[0x1f]);
    bus.now = UINT32_MAX - 25;
    assert(imu.begin(c, bus, bus.now));
    assert(bus.regs[0x20] == 0x4a && bus.regs[0x21] == 0x4a && bus.regs[0x1f] == 0x0f);
    assert(bus.regs[0x06] == 7 && bus.regs[0x2b] == 8);
    assert(!imu.poll(bus.now) && !imu.snapshot(bus.now).valid);
    bus.now += 50;
    assert(!imu.poll(bus.now));
    bus.intHigh = false;
    bus.sample(-4096, -16384);
    assert(!imu.poll(bus.now) && !bus.bursts);
    bus.intHigh = true;
    assert(imu.poll(bus.now) && bus.bursts == 1);
    const auto a = imu.snapshot(bus.now);
    assert(a.valid && !a.calibrated && a.sequence == 1 && a.sampledMs == bus.now);
    assert(std::fabs(a.accelMps2[0] + 4.903325f) < 0.0001f && std::fabs(a.gyroRadps[0] + 4.363323f) < 0.001f);
    assert(!imu.poll(bus.now) && imu.snapshot(bus.now).sequence == 1);

    ImuCalibration target;
    target.frames = 16;
    target.maxAccelError = 0.5f; target.maxAccelSpan = 0.2f;
    target.maxGyroError = 0.1f; target.maxGyroSpan = 0.01f;
    assert(!imu.calibrate(target));
    target.gravityMps2[2] = 9.80665f;
    assert(imu.calibrate(target));
    assert(imu.calibrating() && !imu.calibrate(target));
    for (unsigned i = 0; i < 16; ++i) {
        bus.sample(50, -5);
        assert(imu.poll(bus.now));
        assert(imu.snapshot(bus.now).calibrated == (i == 15));
    }
    auto b = imu.snapshot(bus.now);
    assert(!imu.calibrating());
    assert(std::fabs(b.accelMps2[0]) < 0.0001f && std::fabs(b.accelMps2[2] - 9.80665f) < 0.0001f);
    assert(std::fabs(b.gyroRadps[0]) < 0.0001f && imu.bias().gyroRadps[0] < 0);
    const float oldBias = imu.bias().accelMps2[0];
    assert(imu.calibrate(target));
    bus.sample(0, 2000);
    assert(!imu.poll(bus.now) && imu.snapshot(bus.now).fault == SenseFault::Calibration);
    assert(imu.bias().accelMps2[0] == oldBias && !imu.calibrating());

    assert(imu.calibrate(target));
    bus.shortBurst = true;
    bus.sample();
    assert(!imu.poll(bus.now) && !imu.snapshot(bus.now).valid);
    assert(!imu.calibrating() && imu.bias().accelMps2[0] == oldBias);
    bus.shortBurst = false;
    bus.raced = true;
    bus.sample();
    assert(!imu.poll(bus.now) && imu.snapshot(bus.now).fault == SenseFault::Overrun);
    bus.raced = false;
    bus.sample(INT16_MIN);
    assert(!imu.poll(bus.now) && imu.snapshot(bus.now).fault == SenseFault::Range);
    bus.sample();
    assert(imu.poll(bus.now) && imu.missed() && imu.maxGapMs() >= 100);
    bus.now += 100;
    assert(imu.snapshot(bus.now).fault == SenseFault::Stale);
    bus.online = false;
    assert(!imu.poll(bus.now) && !imu.snapshot(bus.now).valid && !imu.needsRestart());
    bus.online = true;
    bus.sample();
    assert(imu.poll(bus.now));
    // Reset while INT1 is quiet. Do not write mode registers from poll or
    // let a late interrupt from that activation publish a new sample.
    bus.regs[0x1f] = 0;
    bus.intHigh = false;
    bus.now += c.maxAgeMs;
    const auto writes = bus.writes;
    assert(!imu.poll(bus.now) && imu.needsRestart() && !imu.snapshot(bus.now).valid);
    bus.intHigh = true;
    bus.sample();
    assert(!imu.poll(bus.now) && !imu.calibrate(target) && bus.writes == writes);
    bus.loseAckAt = bus.writes + 4;
    assert(!imu.end(bus.now) && bus.opened && imu.needsRestart());
    const auto beforeRetry = bus.writes;
    assert(imu.end(bus.now) && bus.writes == beforeRetry + 2 && !imu.needsRestart());
    assert(imu.begin(c, bus, bus.now));
    bus.now += 50;
    bus.sample();
    assert(imu.poll(bus.now) && imu.snapshot(bus.now).sequence == 1);
    assert(imu.calibrate(target) && imu.calibrating());
    SensorConfigEpoch::advance();
    assert(!imu.snapshot(bus.now).valid && !imu.poll(bus.now) && !imu.calibrating());
    bus.closeBlocked = true;
    assert(!imu.end(bus.now) && !imu.begin(c, bus, bus.now));
    bus.closeBlocked = false;
    assert(imu.end(bus.now) && !bus.opened && !bus.regs[0x1f]);
    assert(bus.regs[0x20] == 6 && bus.regs[0x21] == 6 && bus.regs[0x2b] == 0x10 && !bus.regs[6]);
    c.epoch = SensorConfigEpoch::current();
    c.int1Id[0] = 0;
    bus.lostPowerAck = true;
    bus.now = UINT32_MAX - 25;
    assert(!imu.begin(c, bus, bus.now) && bus.opened);
    assert(imu.warmupRemainingMs(bus.now + 50) == 50);
    assert(!imu.end(bus.now) && bus.regs[0x1f] == 15);
    bus.now += 49;
    assert(imu.warmupRemainingMs(bus.now + 1) == 1 && !imu.end(bus.now + 1));
    ++bus.now;
    assert(imu.warmupRemainingMs(bus.now - 1) == 1 && !imu.end(bus.now - 1));
    assert(!imu.warmupRemainingMs(bus.now) && imu.end(bus.now));
    bus.lostPowerAck = false;
    assert(imu.begin(c, bus, bus.now));
    bus.now += 150;
    assert(imu.snapshot(bus.now).fault == SenseFault::Stale);
    assert(!imu.poll(bus.now) && !imu.needsRestart());
    bus.regs[0x1f] = 0;
    assert(!imu.poll(bus.now) && imu.needsRestart());
    assert(imu.end(bus.now));
}
#endif

#if FASTBEE_ENABLE_ROBOT_BATTERY
static void batteryCases() {
    SenseBattery battery;
    SenseBatteryConfig c;
    std::strcpy(c.peripheralId, "pack");
    c.source = BatterySource::Adc;
    c.epoch = SensorConfigEpoch::current();
    c.maxAgeMs = 200;
    c.divider = 4; c.gain = 1; c.alpha = 0.5f;
    c.minV = 4; c.tripV = 6; c.recoverV = 7; c.maxV = 9;
    auto invalid = c;
    invalid.tripV = c.recoverV;
    assert(!battery.begin(invalid));
    invalid = c; invalid.gain = NAN;
    assert(!battery.begin(invalid));
    assert(battery.begin(c) && !battery.acknowledge(0));
    uint32_t now = UINT32_MAX - 50;
    assert(battery.update(2, now, now));
    assert(battery.snapshot(now).volts == 8 && !battery.snapshot(now).motionAllowed);
    assert(battery.acknowledge(now) && battery.snapshot(now).motionAllowed);
    now += 100;
    assert(battery.update(1.5f, now, now));
    auto s = battery.snapshot(now);
    assert(s.low && s.volts == 7 && s.instantV == 6 && !s.motionAllowed);
    assert(!battery.acknowledge(now));
    now += 100;
    assert(battery.update(1.625f, now, now) && battery.snapshot(now).low);
    now += 100;
    assert(battery.update(2, now, now) && !battery.snapshot(now).low);
    assert(!battery.snapshot(now).motionAllowed);
    assert(battery.update(2, now, now + 5) && battery.snapshot(now + 5).sequence == 4);
    assert(battery.acknowledge(now + 5));
    assert(!battery.snapshot(now + 200).valid && !battery.acknowledge(now + 200));
    now += 220;
    assert(battery.update(2, now, now) && !battery.snapshot(now).motionAllowed);
    assert(!battery.update(2, now - 1, now) && !battery.snapshot(now).valid);
    assert(!battery.update(3, now, now) && std::isnan(battery.snapshot(now).volts));
    assert(!battery.update(NAN, now, now) && !battery.update(0, now, now));
    assert(!battery.update(1, now - 200, now));
    battery.end();
    c.source = BatterySource::Ina226;
    assert(!battery.begin(c));
    c.divider = 1; c.gain = 1.25f; c.offsetV = 0.5f;
    assert(battery.begin(c));
    assert(battery.update(6, now, now) && battery.snapshot(now).volts == 8);
    assert(battery.acknowledge(now));
    assert(!battery.fault(SenseFault::Bus) && !battery.snapshot(now).motionAllowed);
    assert(!battery.update(6, now, now)); // cached pre-failure sample
    assert(battery.update(6, now + 1, now + 1));
    assert(!battery.snapshot(now + 1).motionAllowed);
    SensorConfigEpoch::advance();
    assert(!battery.snapshot(now + 1).valid);
    battery.end();
    assert(!battery.snapshot(now + 2).valid);
}
#endif

#if FASTBEE_ENABLE_LIDAR_MS200
using Packet = std::array<uint8_t, 47>;
// Synthetic PD-P2117008 §5 packet, NOT a hardware capture. 10 Hz, 0..8.80°,
// timestamp 29998 ms, distances 1000..1011 mm. Fixed CRC independent of the DUT.
constexpr Packet reference = {
    0x54, 0x2c, 0x10, 0x0e, 0x00, 0x00, 0xe8, 0x03, 0x64, 0xe9, 0x03, 0x65, 0xea, 0x03, 0x66,
    0xeb, 0x03, 0x67, 0xec, 0x03, 0x68, 0xed, 0x03, 0x69, 0xee, 0x03, 0x6a, 0xef, 0x03, 0x6b,
    0xf0, 0x03, 0x6c, 0xf1, 0x03, 0x6d, 0xf2, 0x03, 0x6e, 0xf3, 0x03, 0x6f, 0x70, 0x03, 0x2e, 0x75, 0xb5
};

static void put(Packet& p, size_t offset, unsigned value) {
    p[offset] = value & 255;
    p[offset + 1] = value >> 8;
}

static void seal(Packet& p) {
    // Divisor x^8+x^6+x^3+x^2+1. Polynomial long division for test data.
    unsigned remainder = 0;
    for (unsigned i = 0; i < 46; ++i) {
        remainder = (remainder ^ p[i]) << 8;
        for (int shift = 7; shift >= 0; --shift)
            if (remainder & (0x100u << shift)) remainder ^= 0x14du << shift;
    }
    p[46] = static_cast<uint8_t>(remainder);
}

static Packet packet(unsigned index, uint16_t mm = 1000, uint8_t intensity = 90) {
    Packet p = reference;
    put(p, 4, (index * 960) % 36000);
    put(p, 42, (index * 960 + 880) % 36000);
    put(p, 44, (29998 + index * 8 / 3) % 30000);
    for (int i = 0; i < 12; ++i) {
        put(p, 6 + i * 3, mm);
        p[8 + i * 3] = intensity;
    }
    seal(p);
    return p;
}

static size_t sendPacket(SenseLidar& sensor, const Packet& p, uint32_t now) {
    return sensor.feed(p.data(), p.size(), now);
}

static void lidarCases() {
    SenseLidar sensor;
    SenseLidarConfig c;
    c.epoch = SensorConfigEpoch::current();
    c.maxAgeMs = 250;
    assert(!sensor.begin(c));
    c.sectors = LidarSample::MaxSectors + 1;
    assert(!sensor.begin(c));
    c.sectors = 8;
    c.fullScan = true;
#if FASTBEE_ENABLE_LIDAR_FULL_SCAN
    denyScan = true;
    assert(!sensor.begin(c) && !scanAllocations);
    denyScan = false;
#else
    assert(!sensor.begin(c));
    c.fullScan = false;
#endif
    assert(sensor.begin(c));
    assert(scanAllocations == unsigned(c.fullScan));
    const uint32_t start = UINT32_MAX - 30;
    for (unsigned i = 0; i < reference.size(); ++i) {
        assert(sensor.feed(&reference[i], 1, start) == size_t(i == 46));
    }
    assert(!sensor.snapshot(start).valid);
    for (unsigned i = 1; i <= 37; ++i) {
        Packet p = packet(i);
        if (i == 1) {
            put(p, 6, 500);
            put(p, 9, 45); p[11] = 15;
            put(p, 12, 29);
            put(p, 15, 12001);
            seal(p);
        }
        assert(sendPacket(sensor, p, start + i * 8 / 3) == 1);
    }
    auto sample = sensor.snapshot(start + 100);
    assert(sample.valid && sample.validPoints == 447 && sample.sequence == 1 && sample.sectors == 8);
    assert(sample.minMm[0] == 500 && sample.minMm[7] == 1000);
    assert(sensor.stats().packets == 38 && sensor.stats().rejectedPoints == 3 && !sensor.stats().badCrc);
#if FASTBEE_ENABLE_LIDAR_FULL_SCAN
    LidarScan scan;
    assert(sensor.copyScan(start + 100, scan));
    assert(scan.sequence == sample.sequence && scan.sampledMs == sample.sampledMs);
    assert(scan.rangesM[9] == 0.5f && scan.intensities[9] == 90 && std::isnan(scan.rangesM[10]));
#endif
    for (unsigned i = 38; i <= 75; ++i)
        assert(sendPacket(sensor, packet(i, 1200), start + i * 8 / 3));
    sample = sensor.snapshot(start + 200);
    assert(sample.valid && sample.sequence == 2 && sample.minMm[7] == 1200);
    assert(sample.minMm[0] == 1000); // second half of packet 37 belongs to revolution 2
    assert(!sensor.snapshot(start + 230).valid);
#if FASTBEE_ENABLE_LIDAR_FULL_SCAN
    assert(!sensor.copyScan(start + 230, scan) && std::isnan(scan.rangesM[9]));
#endif
    assert(sensor.stats().timeouts == 1);
    sensor.end();
    assert(!scanAllocations);
    c.fullScan = false;
    assert(sensor.begin(c) && !scanAllocations);
    for (unsigned i = 0; i <= 37; ++i)
        assert(sendPacket(sensor, packet(i, 800, 0), 10 + i * 8 / 3));
    assert(!sensor.snapshot(110).valid && sensor.stats().noPoints == 1);
    assert(!sendPacket(sensor, packet(36), 111) && sensor.stats().outOfOrder);
    Packet invalid = reference;
    put(invalid, 4, 36000); seal(invalid);
    assert(!sendPacket(sensor, invalid, 112));
    invalid = reference;
    put(invalid, 44, 30000); seal(invalid);
    assert(!sendPacket(sensor, invalid, 113) && sensor.stats().badRange == 2);
    invalid = reference;
    invalid[10] ^= 1;
    assert(!sendPacket(sensor, invalid, 114) && sensor.stats().badCrc);
    const uint8_t garbage[] = {0, 0x55, 0xaa, 0x54, 0x2b, 0x54};
    assert(!sensor.feed(garbage, sizeof(garbage), 115));
    assert(sensor.stats().badLength && sensor.feed(reference.data() + 1, 46, 115) == 1);
    assert(!sendPacket(sensor, reference, 116)); // duplicate
    assert(!sensor.feed(reference.data(), 17, 117));
    assert(sendPacket(sensor, reference, 118) == 1); // next header embedded in corrupt packet
    assert(sendPacket(sensor, packet(1), 120) == 1);
    assert(!sensor.feed(nullptr, 257, 121) && sensor.stats().overruns == 1);
    for (unsigned i = 0; i <= 37; ++i) assert(sendPacket(sensor, packet(i), 130 + i * 8 / 3));
    assert(sensor.snapshot(230).valid);
    assert(!sendPacket(sensor, invalid, 231) && !sensor.snapshot(231).valid);
    sensor.invalidate(SenseFault::Waiting);
    const auto timeouts = sensor.stats().timeouts;
    assert(!sensor.feed(reference.data(), 16, 232));
    assert(!sensor.feed(reference.data() + 16, 16, 252));
    assert(!sensor.feed(reference.data() + 32, 15, 262));
    assert(sensor.stats().timeouts == timeouts + 1 && !sensor.snapshot(262).valid);
    assert(sendPacket(sensor, reference, 263) == 1);
    SensorConfigEpoch::advance();
    assert(!sendPacket(sensor, reference, 264) && sensor.snapshot(264).fault == SenseFault::Config);
    sensor.end();
}
#endif

int main() {
#if FASTBEE_ENABLE_IMU_ICM42670P
    imuCases();
#endif
#if FASTBEE_ENABLE_ROBOT_BATTERY
    batteryCases();
#endif
#if FASTBEE_ENABLE_LIDAR_MS200
    lidarCases();
#endif
#if ROBOT_SENSE_TEST_ADAPTERS
    extern void adapterCases();
    adapterCases();
#endif
    return 0;
}
