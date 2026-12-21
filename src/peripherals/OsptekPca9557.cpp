#include "peripherals/OsptekPca9557.h"

#if FASTBEE_BOARD_OSPTEK_4PRO
#include "core/I2CBusManager.h"

namespace FastBee {
namespace {
constexpr uint8_t ADDRESS = 0x19;
constexpr uint8_t INPUT_REG = 0, OUTPUT_REG = 1, POLARITY_REG = 2, CONFIG_REG = 3;

// All transfers, ownership changes and masked writes use the same recursive
// I2C lock. Never merge against a shadow from a prior transfer or MCU boot.
TwoWire* ownedWire(const OsptekPca9557* chip) {
    auto& bus = I2CBusManager::instance();
    return bus.ownsAddress(chip, ADDRESS) ? bus.wire(chip) : nullptr;
}

bool readByte(TwoWire* wire, uint8_t reg, uint8_t& result) {
    if (!wire) return false;
    wire->beginTransmission(ADDRESS);
    const bool complete = wire->write(reg) == 1;
    if (wire->endTransmission(!complete) != 0 || !complete ||
        wire->requestFrom(ADDRESS, static_cast<uint8_t>(1)) != 1 || wire->available() != 1)
        return false;
    const int value = wire->read();
    if (value < 0 || value > 255 || wire->available() != 0) return false;
    result = static_cast<uint8_t>(value);
    return true;
}

bool setBits(TwoWire* wire, uint8_t reg, uint8_t mask, uint8_t value, bool& touched) {
    uint8_t saved;
    if (!readByte(wire, reg, saved)) return false;
    const uint8_t next = (saved & ~mask) | (value & mask);
    if (saved == next) return true;
    touched = true;
    wire->beginTransmission(ADDRESS);
    const bool complete = wire->write(reg) == 1 && wire->write(next) == 1;
    if (wire->endTransmission() != 0 || !complete) return false;
    return readByte(wire, reg, saved) && saved == next;
}
}  // namespace

OsptekPca9557& OsptekPca9557::instance() {
    static OsptekPca9557 chip;
    return chip;
}

OsptekPca9557::Lease* OsptekPca9557::findLocked(const void* owner) {
    if (owner) for (auto& entry : _leases) if (entry.owner == owner) return &entry;
    return nullptr;
}

bool OsptekPca9557::acquire(const void* owner, Role role, String& error, uint8_t safeHighMask) {
    const uint8_t masks[] = {CS | BACKLIGHT, PA, DIN, DOUT};
    const auto index = static_cast<uint8_t>(role);
    if (!owner || index >= sizeof(masks) ||
        (role == Role::Outputs && (safeHighMask & ~DOUT) != 0)) {
        error = "PCA9557_INVALID_LEASE"; return false;
    }
    I2CBusLock lock(100);
    if (!lock.locked()) { error = "I2C_ADDRESS_BUSY"; return false; }
    if (_leases[index].owner || findLocked(owner)) {
        error = "PCA9557_GROUP_BUSY"; return false;
    }
    bool first = true;
    for (const auto& entry : _leases) if (entry.owner) first = false;
    auto& bus = I2CBusManager::instance();
    if (first) {
        if (!bus.acquire(this, 5, 4, 100000, error, ResourceConsumerRole::Peripheral, "osptek-pca9557"))
            return false;
        if (!bus.claimAddress(this, ADDRESS, error)) {
            if (!bus.release(this)) bus.deferRelease(this);
            return false;
        }
    } else if (!bus.ownsAddress(this, ADDRESS)) {
        error = "PCA9557_ADDRESS_LOST"; return false;
    }
    const uint8_t safe = role == Role::Outputs ? safeHighMask : (role == Role::Display ? CS : 0);
    _leases[index] = {owner, masks[index], safe, false, false};
    error = "";
    return true;
}

bool OsptekPca9557::setSafeLocked(Lease& lease) {
    TwoWire* wire = ownedWire(this);
    if (lease.mask == DIN) {
        return setBits(wire, CONFIG_REG, DIN, DIN, lease.touched) &&
               setBits(wire, POLARITY_REG, DIN, 0, lease.touched);
    }
    // Establish the inactive latch before enabling outputs. Retain this
    // level at shutdown so the board is not left with floating control pins.
    return setBits(wire, OUTPUT_REG, lease.mask, lease.safe, lease.touched) &&
           setBits(wire, CONFIG_REG, lease.mask, 0, lease.touched);
}

bool OsptekPca9557::initialize(const void* owner) {
    I2CBusLock lock(100);
    Lease* entry = lock.locked() ? findLocked(owner) : nullptr;
    if (!entry || entry->ready) return false;
    entry->ready = setSafeLocked(*entry);
    return entry->ready;
}

bool OsptekPca9557::write(const void* owner, uint8_t mask, uint8_t highMask) {
    I2CBusLock lock(50);
    Lease* entry = lock.locked() ? findLocked(owner) : nullptr;
    if (!entry || !entry->ready || entry->mask == DIN || !mask ||
        (mask & ~entry->mask) || (highMask & ~mask)) return false;
    TwoWire* wire = ownedWire(this);
    uint8_t direction;
    return readByte(wire, CONFIG_REG, direction) && !(direction & entry->mask) &&
           setBits(wire, OUTPUT_REG, mask, highMask, entry->touched);
}

bool OsptekPca9557::readInputs(const void* owner, uint8_t& levels) {
    I2CBusLock lock(50);
    Lease* entry = lock.locked() ? findLocked(owner) : nullptr;
    if (!entry || !entry->ready || entry->mask != DIN) return false;
    TwoWire* wire = ownedWire(this);
    uint8_t direction, polarity, value;
    if (!readByte(wire, CONFIG_REG, direction) || (direction & DIN) != DIN ||
        !readByte(wire, POLARITY_REG, polarity) || (polarity & DIN) ||
        !readByte(wire, INPUT_REG, value)) return false;
    levels = value & DIN;
    return true;
}

bool OsptekPca9557::release(const void* owner) {
    I2CBusLock lock(100);
    Lease* entry = lock.locked() ? findLocked(owner) : nullptr;
    if (!entry) return false;
    // On a failed initial probe no state was changed. In particular, do
    // not retain an absent device forever waiting for its first response.
    const bool mustRestore = entry->ready || entry->touched;
    entry->ready = false;
    if (mustRestore && entry->mask != DIN) {
        entry->touched = true;
        if (!setSafeLocked(*entry)) return false;
    }
    bool last = true;
    for (const auto& other : _leases) if (other.owner && &other != entry) last = false;
    if (last && !I2CBusManager::instance().release(this)) return false;
    *entry = {};
    return true;
}

}  // namespace FastBee
#endif
