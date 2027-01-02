// Pipe-only host probe. No radio, hardware binding or execution API.
#ifndef UNIT_TEST
#error "host test only"
#endif
#include "robot/RobotBleCandidate.h"
#include <iostream>

using Candidate = FastBee::Robot::RobotBleCandidate;

struct LocalLink final : Candidate::Link {
    Candidate::Observation sample{};
    uint32_t acknowledged = 0;
    unsigned releases = 0;
    bool blocked = false, revoke = false;

    Candidate::Observation observe() const override { return sample; }
    bool acknowledge(uint32_t generation, uint32_t sequence) override {
        if (generation != sample.generation || sequence != acknowledged + 1) return false;
        acknowledged = sequence;
        if (revoke) sample.permitted = false;
        return true;
    }
    bool release(uint32_t generation) override {
        ++releases;
        return generation == sample.generation && !blocked;
    }
};

struct Vehicle {
    LocalLink link;
    Candidate service;
};

static uint32_t read32(const uint8_t* p) {
    return p[0] | (uint32_t(p[1]) << 8) | (uint32_t(p[2]) << 16) | (uint32_t(p[3]) << 24);
}

int main() {
    Vehicle cars[2];
    uint32_t highest = 0;
    for (unsigned n = 0; n < 256; ++n) {
        // Test metadata only. The candidate receives only the following raw write.
        uint8_t header[16]{}, frame[15]{};
        if (!std::cin.read(reinterpret_cast<char*>(header), sizeof(header))) break;
        const unsigned op = header[0], car = header[1], flags = header[2], length = header[3];
        if (car > 1 || flags > 15 || length > sizeof(frame) || (op != 2 && length)) break;
        if (length && !std::cin.read(reinterpret_cast<char*>(frame), length)) break;
        const uint32_t now = read32(header + 4), arrival = read32(header + 8), gen = read32(header + 12);
        auto& link = cars[car].link;
        auto& service = cars[car].service;
        link.blocked = flags & 1;
        link.revoke = flags & 2;
        link.sample.sampledMs = now;
        link.sample.exclusive = !(flags & 4);
        link.sample.authenticated = !(flags & 8);
        bool ok = false;
        if (op == 1) {
            // The packet contains no vehicle identity. The mock supervisor
            // must retire a generation globally before changing cars.
            if (cars[0].service.state() == Candidate::State::Idle &&
                cars[1].service.state() == Candidate::State::Idle && gen > highest) {
                link.sample.peer = 100 + car;
                link.sample.generation = gen;
                link.sample.encrypted = link.sample.permitted = true;
                link.acknowledged = 0;
                ok = service.attach(link, now);
                if (ok) highest = gen;
            }
        } else if (op == 2) {
            ok = service.receive(frame, length, arrival, now);
        } else if (op == 3) {
            ok = true;
        } else if (op == 4) {
            ok = service.close();
        } else if (op == 5) {
            return cars[0].service.state() == Candidate::State::Idle &&
                   cars[1].service.state() == Candidate::State::Idle ? 0 : 5;
        } else {
            break;
        }
        const auto preview = service.poll(now);
        std::cout << ok << ' ' << int(service.state()) << ' ' << int(preview.action) << ' '
                  << preview.x << ' ' << preview.y << ' ' << link.acknowledged << ' '
                  << link.releases << std::endl;
    }
    for (auto& car : cars) car.service.close();
    return 4; // EOF, malformed harness input or exhausted fixture budget
}
