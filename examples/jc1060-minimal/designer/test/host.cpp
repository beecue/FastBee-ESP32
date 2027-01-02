// Run the same Store and paint paths as the firmware. No USB, network or device.
#include "layout.h"
#include <cassert>
#include <fstream>
#include <iostream>
#include <iterator>
#include <string>
#include <vector>
#include <u8g2.h>

extern "C" void u8x8_cad_vsendf(u8x8_t*, const char*, va_list) { std::abort(); }
extern "C" void u8x8_Setup(u8x8_t*, u8x8_msg_cb, u8x8_msg_cb, u8x8_msg_cb, u8x8_msg_cb) { std::abort(); }
extern "C" uint8_t u8x8_d_null_cb(u8x8_t*, uint8_t, uint8_t, void*) { std::abort(); }
extern "C" uint8_t u8x8_cad_empty(u8x8_t*, uint8_t, uint8_t, void*) { std::abort(); }
extern "C" uint8_t u8x8_DrawTile(u8x8_t*, uint8_t, uint8_t, uint8_t, uint8_t*) { std::abort(); }

using namespace Jc::Design;
static std::string load(const char* path) {
    std::ifstream stream(path, std::ios::binary);
    assert(stream);
    return {std::istreambuf_iterator<char>(stream), std::istreambuf_iterator<char>()};
}
static void exercise(const Scene& s) {
    for (int x = 0; x < 1024; ++x) {
        assert(s.target(0, x, 528) == x*5/1024);
        assert(s.target(4, x, 599) == x*5/1024);
    }
    assert(s.target(0, 1024, 528) == -1 && s.target(0, 0, 600) == -1 && s.target(0, -1, 200) == -1);
    Tap t;
    assert(t.sample(1,1,0,3) == -1 && t.sample(3,0,0,-1) == 3);
    t.sample(4,1,1,1);
    t.sample(5,2,1,1);
    assert(t.sample(6,0,0,-1) == -1);
    t.sample(7,1,1,2);
    t.sample(8,1,1,3);
    assert(t.sample(9,0,0,-1) == -1);
    t.sample(10,1,0,2);
    assert(t.sample(300,0,0,-1) == -1);
    t.activity = 0xffffff00U;
    assert(t.idle(900,1));
    assert(t.sample(1000,1,0,2) == -1 && !t.asleep && t.sample(1001,0,0,-1) == -1);
    t.sample(1100,1,0,2);
    assert(t.sample(1110,0,0,-1) == 2);
    Values values;
    for (int i = 0; i < 14; ++i) values.signal(-84+i);
    assert(values.count == 10 && values.samples[0] == -80);
    values.signal(0);
    assert(!values.count);
    values.uptime = 120;
    values.dram = 160000;
    std::vector<uint16_t> pixels(widthPx*heightPx+2, 0xace1);
    for (int i = 0; i < pageCount; ++i) {
        auto& p = s.pages[i];
        for (int j = p.first; j < p.first+p.count; ++j) {
            const auto& c = s.cards[j];
            int hit = s.target(i,c.rect.x+c.rect.w/2,top(c.rect.y+c.rect.h/2));
            assert(hit == (c.kind == Kind::Link ? c.destination : -1));
        }
        render(pixels.data()+1,s,i,values);
        assert(pixels.front() == 0xace1 && pixels.back() == 0xace1);
        std::ofstream out("page"+std::to_string(i)+".rgb565",std::ios::binary);
        out.write(reinterpret_cast<const char*>(pixels.data()+1),widthPx*heightPx*2);
        assert(out);
    }
    values.online = true;
    values.signal(-68);
    values.signal(-56);
    render(pixels.data()+1,s,1,values);
    assert(pixels.front() == 0xace1 && pixels.back() == 0xace1);
    std::cerr << "Host bytes: Store=" << sizeof(Store) << " Scene=" << sizeof(Scene) << '\n';
}
int main(int argc, char** argv) {
    assert(argc >= 3);
    const auto reference = load(argv[1]), preset = load(argv[2]);
    Store db{};
    if (db.prepare(reference.c_str(),preset.data(),preset.size(),true) != Result::Ok) return 2;
    db.commit();
    if (argc > 3) exercise(db.read().scene);
    auto report = [&](int code) {
        auto& current = db.read();
        std::cout << "{\"status\":" << code << ",\"storage\":\"psram\",\"persisted\":false,"
                  << "\"renderedRevision\":0,\"revision\":" << current.scene.revision
                  << ",\"config\":" << current.json << "}" << std::endl;
    };
    report(200);
    std::string data;
    while (std::getline(std::cin,data)) {
        Result result = db.prepare(reference.c_str(),data.c_str(),data.size(),false);
        if (result == Result::Ok) db.commit();
        report(result == Result::Ok ? 200 : result == Result::Conflict ? 409 : result == Result::Full ? 503 : 422);
    }
}
