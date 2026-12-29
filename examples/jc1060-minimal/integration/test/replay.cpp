// Keep fault injection in the host-only FS adapter. Never change the manager's transaction.
#include <fstream>
#include <iterator>
#include <LittleFS.h>
enum class Failure { None, Verify, Commit };
struct ReplayFS : MockLittleFSClass {
    Failure failure = Failure::None;
    MockFile open(const String& path, const char* mode = "r") {
        if (failure == Failure::Verify && path.endsWith(".tmp") && !strcmp(mode, FILE_READ)) {
            failure = Failure::None;
            return {};
        }
        return MockLittleFSClass::open(path, mode);
    }
    bool rename(const String& from, const String& to) {
        if (failure == Failure::Commit && from.endsWith(".tmp")) {
            failure = Failure::None;
            return false;
        }
        return MockLittleFSClass::rename(from, to);
    }
};
static ReplayFS panelFS;
#undef LittleFS
#define LittleFS panelFS
static bool runtimeRunning = false, leftEnabled = true, advanceDuringLookup = false;
static unsigned stops = 0, refreshes = 0;
#include "manager.inc"
#undef LittleFS
#include "screen/ScreenInteraction.h"

// Exercise the production storage veto without mounting or writing a partition.
struct esp_partition_t { uint32_t address, size; };
enum { ESP_PARTITION_TYPE_DATA, ESP_PARTITION_SUBTYPE_ANY, ESP_PARTITION_SUBTYPE_DATA_SPIFFS,
       ESP_PARTITION_SUBTYPE_DATA_NVS, ESP_PARTITION_TYPE_APP };
static esp_partition_t vendor{0x720000,0x800000}, nvs{0x11000,0x6000}, app{0x20000,0x700000};
static bool named=true, alias=false;
const esp_partition_t* esp_partition_find_first(int type,int sub,const char* name) {
    if (type==ESP_PARTITION_TYPE_APP) return &app;
    if (sub==ESP_PARTITION_SUBTYPE_DATA_NVS) return &nvs;
    if (!strcmp(name,"storage") && named) return &vendor;
    if (!strcmp(name,"spiffs") && alias) return &vendor;
    return nullptr;
}
#include "storage.inc"

struct AsyncWebServerRequest { int status = 0; JsonDocument data; };
struct Context {
    bool authenticated = true, developer = true;
    bool requireAuth(AsyncWebServerRequest* r) {
        if (!authenticated) r->status = 401;
        return authenticated;
    }
    bool requireDeveloperMode(AsyncWebServerRequest* r) {
        if (!developer) r->status = 403;
        return developer;
    }
    void sendError(AsyncWebServerRequest* r,int status,const String&) { r->status = status; }
    void sendBadRequest(AsyncWebServerRequest* r,const String&) { r->status = 400; }
    void sendJsonResponse(AsyncWebServerRequest* r,int status,const JsonDocument& body) {
        r->status = status;
        r->data = body;
    }
    void sendSuccess(AsyncWebServerRequest* r,const JsonDocument& body) { sendJsonResponse(r,200,body); }
    String getParamValue(AsyncWebServerRequest*,const char*,const char* fallback) { return fallback; }
};
struct HandlerUtils {
    static inline bool lowMemory = false;
    static bool checkLowMemory(AsyncWebServerRequest* r,size_t) {
        if (lowMemory) r->status=503;
        return lowMemory;
    }
};
struct ScreenPanelRouteHandler {
    Context* _ctx;
    void handleGetConfig(AsyncWebServerRequest*);
    void handleSaveConfig(AsyncWebServerRequest*,JsonVariant&);
};
#include "routes.inc"

namespace FastBee::Screen {
// Only navigation is exercised. Any fallthrough to a device control fails the test.
template<class... T> bool handleContentTap(T&&...) { std::abort(); }
template<class... T> bool dispatchCardAction(T&&...) { std::abort(); }
#include "tap.inc"
}

static JsonDocument readDoc(const char* name) {
    JsonDocument d;
    assert(!deserializeJson(d,readFile(name)));
    return d;
}
static void writeDoc(const char* name,const JsonDocument& d) {
    std::string contents;
    assert(serializeJson(d,contents)==measureJson(d));
    std::ofstream dst(name,std::ios::binary);
    dst << contents;
    assert(dst);
}
static void writeBytes(const char* name,const String& bytes) {
    std::ofstream out(name,std::ios::binary);
    out.write(bytes.c_str(),bytes.length());
    out.close();
    assert(out);
}
static void renderBound(ScreenPanelManager& manager,uint32_t revision) {
    using namespace FastBee::Screen;
    ScreenPanelSnapshot snapshot;
    ScreenPanelSnapshotCache cache;
    assert(manager.getActiveSnapshot(snapshot,cache) && snapshot.revision==revision);
    const auto device=makeDisplay();
    const auto& display=device.params.display;
    assert(manager.jcDisplayBound(device.id,&display));
    JcMemoryDisplay memory;
    StripeRenderer renderer;
    String error;
    assert(renderer.begin(&memory,display,error));
    memory.failAt=32;
    assert(!renderer.render(snapshot,"",error) && error=="SCREEN_RENDER_FLUSH_FAILED" && memory.rows==32);
    JsonDocument failed;
    manager.appendApplication(failed.to<JsonObject>());
    assert(failed["applied"]==false);
    renderer.end();
    memory.rows=0;
    memory.failAt=600;
    assert(renderer.begin(&memory,display,error));
    assert(renderer.render(snapshot,"",error) && memory.rows==600);
    manager.reportRenderedRevision(snapshot.revision,device.id,&display);
}
static void navigate(ScreenPanelManager& manager, const JsonDocument& saved, bool download) {
    using namespace FastBee::Screen;
    ScreenPanelSnapshot state;
    ScreenPanelSnapshotCache cache;
    assert(manager.getActiveSnapshot(state,cache) && state.pageCount == 5 && state.cardCount == 20);
    assert(state.activePageIndex==0 && state.revision==3 && state.bottomNavCount==5);
    assert(!manager.setActivePage("missing"));
    JcMemoryDisplay memory;
    StripeRenderer renderer;
    String error;
    auto config = makeDisplay();
    assert(renderer.begin(&memory,config.params.display,error));
    assert(renderer.pageNavigationHit(state,100,531)<0 && renderer.pageNavigationHit(state,100,596)<0);
    assert(renderer.pageNavigationHit(state,1024,560)<0 && renderer.hitTest(state,100,560)<0);
    JsonDocument geometry;
    geometry["revision"]=state.revision;
    geometry["source"]=download ? "WEB-PANEL-JC" : "unmodified sample";
    JsonArray boxes=geometry["cards"].to<JsonArray>();
    char confirmed[41]{};
    for (int tab=0;tab<5;++tab) {
        handleTap(renderer,state,102+tab*205,560,confirmed,sizeof(confirmed));
        assert(manager.getActiveSnapshot(state,cache) && state.activePageIndex==tab && !confirmed[0]);
        assert(cache.rebuildCount()==1);
        const auto& p = state.pages[tab];
        const auto page=saved["config"]["pages"][tab];
        assert(p.logicalWidth==1024 && p.logicalHeight==600 && !p.rotation);
        assert(page["id"]==p.id && page["cards"].size()==p.cardCount);
        assert(cache.refreshedCardCount()==p.cardCount);
        for (int j=0; j<p.cardCount; ++j) {
            const auto index=p.firstCard+j;
            const auto& card=state.cards[index];
            auto b=renderer.cardBounds(state,card);
            const auto item=page["cards"][j];
            const auto rect=item["rect"];
            assert(item["id"]==card.id && rect["x"]==card.rect.x && rect["y"]==card.rect.y &&
                   rect["w"]==card.rect.w && rect["h"]==card.rect.h);
            // The footer occupies 72 physical rows. Round each edge, not the height.
            assert(b.x==card.rect.x && b.w==card.rect.w && b.y==card.rect.y*528/600 &&
                   b.y+b.h==(card.rect.y+card.rect.h)*528/600);
            JsonObject box=boxes.add<JsonObject>();
            box["page"]=p.id;
            box["card"]=card.id;
            box["logical"].set(rect);
            auto bounds=box["physical"].to<JsonObject>();
            bounds["x"]=b.x; bounds["y"]=b.y; bounds["w"]=b.w; bounds["h"]=b.h;
            int cx=b.x+b.w/2, cy=b.y+b.h/2;
            assert(b.x>=0 && b.y>=0 && b.w>0 && b.h>0 && b.x+b.w<=1024 && b.y+b.h<=528);
            if (!card.interactive && card.visualType!=ScreenVisualType::LINE)
                assert(renderer.hitTest(state,cx,cy)<0);
            if (card.kind==ScreenCardKind::PAGE_LINK || card.visualType==ScreenVisualType::LINE) {
                bool hit=false;
                for (int y=b.y;y<b.y+b.h;++y) hit |= renderer.hitTest(state,cx,y)==index;
                assert(hit);
            }
            if (!std::strcmp(card.id,"home-network")) {
                assert(!strcmp(card.sourceRef,"system.network") && !card.interactive);
                assert(card.quality==ScreenValueQuality::UNKNOWN && !card.value[0]);
                if (download) assert(b.x==48 && b.y==330 && b.w==256 && b.h==162);
                else assert(b.x==16 && b.y==309 && b.w==320 && b.h==204);
                assert(screenRectContains(b,24,cy)==!download && screenRectContains(b,cx,cy));
                assert(screenRectContains(b,b.x+b.w-1,b.y+b.h-1));
                assert(!screenRectContains(b,b.x+b.w,cy) && !screenRectContains(b,cx,b.y+b.h));
                handleTap(renderer,state,cx,cy,confirmed,sizeof(confirmed));
                assert(!confirmed[0] && renderer.hitTest(state,24,cy)<0);
                std::printf("home-network physical rect=%d,%d,%d,%d\n",b.x,b.y,b.w,b.h);
            }
        }
        renderPage(state,p.id);
    }
    handleTap(renderer,state,100,560,confirmed,sizeof(confirmed));
    assert(manager.getActiveSnapshot(state,cache) && state.activePageIndex==0);
    unsigned links=0;
    for (int i=0;i<state.pages[0].cardCount;++i) {
        const auto& card=state.cards[i];
        if (card.kind!=ScreenCardKind::PAGE_LINK) continue;
        const String target(card.targetPageId);
        auto b=renderer.cardBounds(state,card);
        int y=b.y;
        while (y<b.y+b.h && renderer.hitTest(state,b.x+b.w/2,y)!=i) ++y;
        assert(y<b.y+b.h);
        handleTap(renderer,state,b.x+b.w/2,y,confirmed,sizeof(confirmed));
        assert(manager.getActiveSnapshot(state,cache) && target==state.pages[state.activePageIndex].id);
        handleTap(renderer,state,100,560,confirmed,sizeof(confirmed));
        assert(manager.getActiveSnapshot(state,cache) && state.activePageIndex==0);
        ++links;
    }
    assert(links==2 && !confirmed[0]);
    geometry["navigationLinks"]=links;
    assert(boxes.size()==20 && !geometry.overflowed());
    writeDoc("geometry.json",geometry);
    std::printf("PASS production navigation, 20 bounds, five rasters, arena=%zu\n",state.storage.bytes);
}

int main(int argc,char** argv) {
    assert(argc==3);
    std::setvbuf(stdout,nullptr,_IONBF,0);
    const bool download=std::string(argv[2])=="download";
    assert(download || std::string(argv[2])=="sample");
    assert(!jcPanelStorageAvailable());
    named=false;
    assert(!jcPanelStorageAvailable());
    alias=true;
    assert(!jcPanelStorageAvailable());
    vendor={0xf20000,0xe0000};
    assert(!jcPanelStorageAvailable());
    vendor={0x670000,0xb0000};
    nvs={0x660000,0x6000};
    assert(!jcPanelStorageAvailable());
    app.size=0x640000; // Cutting unused space out of factory must never authorize writes.
    assert(!jcPanelStorageAvailable());
    std::puts("PASS storage veto, including a forged division of the factory application slot");
    std::string mode(argv[1]);
    const char* file=ScreenPanelManager::CONFIG_FILE;
    const String backup=String(file)+".bak", tmp=String(file)+".tmp";
    if(mode=="boot") g_mockFiles[file]=readFile("envelope.json").c_str();
    if(mode=="corrupt") g_mockFiles[file]="{\"storageVersion\":";
    if(mode=="interrupted" || mode=="backup" || mode=="newer") {
        g_mockFiles[backup]=readFile("previous.json").c_str();
        if(mode=="interrupted") g_mockFiles[tmp]=readFile("envelope.json").c_str();
        if(mode=="backup") g_mockFiles[file]="{\"revision\":3,";
        if(mode=="newer") {
            auto future=readDoc("envelope.json");
            future["storageVersion"]=2;
            serializeJson(future,g_mockFiles[file]);
        }
    }
    allowPanelNativeRuntimeDependencies()=true;
    auto& manager=ScreenPanelManager::instance();
    Context ctx;
    ScreenPanelRouteHandler routes{&ctx};
    auto get=[&](int expected=200) {
        AsyncWebServerRequest r;
        routes.handleGetConfig(&r);
        assert(r.status==expected);
        return r.data;
    };
    auto submit=[&](JsonDocument& b,int expected) {
        JsonVariant body=b.as<JsonVariant>();
        AsyncWebServerRequest r;
        routes.handleSaveConfig(&r,body);
        if (r.status!=expected) std::fprintf(stderr,"POST expected %d got %d\n",expected,r.status);
        assert(r.status==expected);
        return r.data;
    };
    auto post=[&](const JsonDocument& d,unsigned version,int expected) {
        JsonDocument body;
        body["expectedRevision"]=version;
        assert(body["config"].set(d.as<JsonVariantConst>()));
        return submit(body,expected);
    };
    const auto files=g_mockFiles;
    if (mode=="corrupt" || mode=="newer") {
        assert(!manager.initialize());
        get(503);
        assert(files==g_mockFiles);
        std::printf("PASS %s storage refused without downgrade or overwrite\n",mode.c_str());
        return 0;
    }
    assert(manager.initialize());
    auto edited=readDoc(download ? "jc-drag-config.json" : "layout.json");
    if (mode=="interrupted" || mode=="backup") {
        const auto prior=readDoc("previous.json");
        auto current=get();
        assert(current["persisted"]==true && current["revision"]==2 && files==g_mockFiles);
        assert(current["config"]==prior["config"] && current["application"]["applied"]==false);
        assert(current["application"]["error"].is<const char*>());
        if (mode=="backup") {
            panelFS.failure=Failure::Commit;
            post(edited,2,500);
            assert(panelFS.failure==Failure::None && files==g_mockFiles && get()["revision"]==2);
            post(edited,2,200);
            assert(g_mockFiles.at(backup)==files.at(backup) && g_mockFiles.at(String(file)+".invalid")==files.at(file));
        }
        std::printf("PASS %s cold recovery, old revision protected\n",mode.c_str());
        return 0;
    }
    const auto actual=makeDisplay();
    const auto* active=&actual.params.display;
    if (mode=="boot") {
        const auto saved=readDoc("get.json");
        auto current=get();
        assert(current["revision"]==3 && current["persisted"]==true);
        assert(current["config"]==saved["config"] && current["config"]["displayRef"].isNull());
        writeDoc("cold-get.json",current);
        assert(!manager.jcDisplayBound("left"));
        manager.reportApplication(true,false);
        manager.reportRenderedRevision(3,"left",active);
        assert(get()["application"]["applied"]==false);
        navigate(manager,saved,download);
        assert(manager.releaseActiveLayout() && get()["config"]==saved["config"]);
        assert(files==g_mockFiles);
        std::puts("PASS cold GET with no writes and no false hardware acknowledgement");
        return 0;
    }
    assert(mode=="save");
    ctx.authenticated=false;
    get(401);
    post(edited,1,401);
    ctx.authenticated=true;
    ctx.developer=false;
    post(edited,1,403);
    ctx.developer=true;
    HandlerUtils::lowMemory=true;
    get(503);
    HandlerUtils::lowMemory=false;
    JsonDocument bad;
    bad.to<JsonArray>();
    submit(bad,400);
    bad.to<JsonObject>()["config"].set(edited.as<JsonVariantConst>());
    submit(bad,400);
    bad["expectedRevision"]=-1;
    submit(bad,400);
    assert(g_mockFiles==files);
    const auto defaults=get();
    assert(defaults["config"]["pages"].size()==3 && defaults["persisted"]==false);
    assert(defaults["config"]["displayRef"].isNull() && defaults["config"]["settings"]["homePageId"]=="desk");
    auto sample=readDoc("layout.json");
    post(sample,1,200);
    const auto prior=g_mockFiles;
    const auto first=get();
    assert(first["revision"]==2 && first["persisted"]==true);
    if (download) {
        ScreenPanelSnapshot baseline;
        ScreenPanelSnapshotCache cache;
        assert(manager.getActiveSnapshot(baseline,cache) && baseline.revision==2);
        renderPage(baseline,"before");
        assert(manager.releaseActiveLayout());
    }
    assert(post(edited,1,409)["currentRevision"]==2);
    auto invalid=edited;
    invalid["pages"][0]["cards"][2]["rect"]["x"]=1024;
    post(invalid,2,400);
    invalid=edited;
    for (const char* id:{"missing","disabled","wrongid","wrongpins","wrongtouch","wrongmodel","wrongtype","extra"}) {
        invalid["displayRef"]=id;
        post(invalid,2,400);
    }
    invalid=edited;
    invalid["pages"][1]["id"]="jc-home";
    post(invalid,2,400);
    invalid=edited;
    invalid["pages"][0]["cards"][3]["pageId"]="missing";
    post(invalid,2,400);
    invalid=edited;
    invalid["pages"][0]["cards"][2]["sourceRef"]=42;
    post(invalid,2,400);
    assert(prior==g_mockFiles && get()["revision"]==2);
    for (auto fault : {Failure::Verify,Failure::Commit}) {
        panelFS.failure=fault;
        post(edited,2,500);
        assert(panelFS.failure==Failure::None && prior==g_mockFiles);
        auto kept=get();
        assert(kept["revision"]==2 && kept["config"]==first["config"] && !stops && !refreshes);
    }
    auto reply=post(edited,2,200);
    auto fetched=get();
    assert(reply["revision"]==3 && reply["persisted"]==true && fetched["revision"]==3);
    assert(reply["config"]==fetched["config"] && fetched["application"]["applied"]==false);
    JsonDocument normalized;
    String error;
    assert(manager.validateCandidate(edited.as<JsonVariantConst>(),normalized,error));
    assert(fetched["config"]==normalized.as<JsonVariantConst>());
    writeDoc("get.json",fetched);
    assert(g_mockFiles.at(backup)==prior.at(file) && !g_mockFiles.count(tmp));
    writeBytes("previous.json",g_mockFiles.at(backup));
    writeBytes("envelope.json",g_mockFiles.at(file));
    auto bound=edited;
    bound["displayRef"]="left";
    post(bound,3,200);
    assert(manager.jcDisplayBound("left") && !manager.jcDisplayBound("right") && !manager.jcDisplayBound(""));
    assert(get()["application"]["restartRequired"]==true && stops==1);
    manager.reportRenderedRevision(4,"left",active);
    assert(get()["application"]["applied"]==false);
    runtimeRunning=true;
    manager.reportApplication(true,false);
    assert(get()["application"]["applied"]==false);
    manager.reportRenderedRevision(3,"left",active);
    manager.reportRenderedRevision(4,"right",active);
    manager.reportRenderedRevision(4,"left",nullptr);
    auto changed=*active;
    changed.bufferLines=31;
    assert(!manager.jcDisplayBound("left",&changed));
    manager.reportRenderedRevision(4,"left",&changed);
    leftEnabled=false;
    assert(!manager.jcDisplayBound("left",active));
    manager.reportRenderedRevision(4,"left",active);
    leftEnabled=true;
    assert(get()["application"]["applied"]==false);
    advanceDuringLookup=true;
    assert(!manager.jcDisplayBound("left",active) && !advanceDuringLookup);
    advanceDuringLookup=true;
    manager.reportRenderedRevision(4,"left",active);
    assert(!advanceDuringLookup && get()["application"]["applied"]==false);
    renderBound(manager,4);
    manager.reportApplication(true,false); // Late start reply must not clear an accepted frame.
    assert(get()["application"]["applied"]==true);
    bound["pages"][0]["title"]="Edited";
    post(bound,4,200);
    assert(refreshes==1 && stops==1 && get()["application"]["applied"]==false);
    manager.reportRenderedRevision(4,"left",active);
    assert(get()["application"]["applied"]==false);
    renderBound(manager,5);
    assert(get()["application"]["applied"]==true);
    bound["displayRef"]="right";
    post(bound,5,200);
    assert(!runtimeRunning && stops==2 && manager.jcDisplayBound("right") && !manager.jcDisplayBound("left"));
    assert(manager.releaseActiveLayout() && get()["application"]["applied"]==false);
    manager.reportRenderedRevision(5,"left",active);
    assert(get()["application"]["applied"]==false);
    post(bound,6,200);
    manager.reportRenderedRevision(7,"right",active);
    assert(get()["application"]["restartRequired"]==true && get()["application"]["applied"]==false);
    JsonDocument alternate;
    alternate.set(defaults["config"]);
    // Preserve the one-page, empty, unbound user layout case independently of the starter.
    alternate["pages"].remove(2);
    alternate["pages"].remove(1);
    alternate["pages"][0]["cards"].to<JsonArray>();
    alternate["settings"]["bottomNavPageIds"].to<JsonArray>().add("desk");
    post(alternate,7,200);
    assert(get()["config"]["pages"].size()==1 && !manager.jcDisplayBound("right"));
    // A custom layout may add/delete pages and cards and choose another known source.
    auto pages=alternate["pages"].as<JsonArray>();
    assert(pages.add(edited["pages"][0].as<JsonVariantConst>()));
    auto extra=pages[1].as<JsonObject>();
    extra["id"]="custom";
    auto cards=extra["cards"].as<JsonArray>();
    cards.remove(4); cards.remove(3); cards.remove(1);
    cards[1]["sourceRef"]="system.uptime";
    post(alternate,8,200);
    const auto custom=get();
    assert(custom["config"]["pages"].size()==2 && custom["config"]["pages"][1]["cards"].size()==2);
    assert(custom["config"]["pages"][1]["cards"][1]["sourceRef"]=="system.uptime");
    assert(manager.setActivePage("custom"));
    ScreenPanelSnapshot state;
    ScreenPanelSnapshotCache cache;
    assert(manager.getActiveSnapshot(state,cache) && state.revision==9 && state.activePageIndex==1);
    assert(state.cardCount==2 && !strcmp(state.cards[1].sourceRef,"system.uptime"));
    std::puts("PASS auth, developer, conflict, input, two write faults, binding, refresh, flush, custom layout");
}
