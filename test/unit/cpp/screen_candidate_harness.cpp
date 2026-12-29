#include "core/ScreenCandidateDependencies.h"
#include <cassert>
int main() {
    JsonDocument s, a, b;
    assert(!deserializeJson(s,R"({"displayRef":"panel","pages":[{"cards":[{"controlRef":"rule.fan"}]}]})"));
    assert(!deserializeJson(a,R"({"peripherals":[{"id":"panel","enabled":true}],"rules":[{"id":"fan","enabled":true}]})"));
    b.set(a);
    using FastBee::Screen::dependenciesReady;
    assert(dependenciesReady(s,false,a,b));
    assert(dependenciesReady(s,true,a,b));
    b["rules"][0]["enabled"]=false;
    assert(!dependenciesReady(s,true,a,b));
    b["peripherals"][0]["enabled"]=false;
    assert(!dependenciesReady(s,false,a,b));
    b.set(a);
    b["rules"][0]["target"]="other";
    assert(!dependenciesReady(s,true,a,b));
    s["pages"][0]["cards"][0].remove("controlRef");
    s["pages"][0]["cards"][0]["sourceRef"]="system.network";
    b["peripherals"][1]["id"]="other";
    assert(dependenciesReady(s,false,a,b));
    s["pages"][0]["cards"][0]["sourceRef"]="temperature";
    assert(!dependenciesReady(s,false,a,b));
}
