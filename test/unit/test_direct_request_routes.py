"""Check both registration paths without opening a listener or touching a device."""
from pathlib import Path
import hashlib
import json
import os
import re
import subprocess
import tempfile
import unittest

ROOT = Path(__file__).resolve().parents[2]
# Pin the order and callback arguments of the pre-existing direct routes.
# Uploads, bodies, prefixes and lambdas capturing more than this stay separate.
FINGERPRINTS = {
    'Auth': (4, 'f23e9b1017fabb67d37751aa04b64eebd5e50fb0ae337d675e6f479cf1cf7e7c'),
    'Log': (6, 'fb9cbbb8d09420b3cd920f2bad76373419b51d30917c124987fa3370fd05c220'),
    'Modbus': (14, 'f4541834ea237ab261cc29e36768107b6c16703325b6e58e61691d16161412eb'),
    'Peripheral': (19, 'c0ae70b5712a910a69f3455b39a384b2cc2a82a6113bbbafbf506fe5492b1ddf'),
    'Rf': (8, '27ac38f50a37661e7ecbcb9dfa1336116c060d646180eb48a5bf90b08feb4acb'),
    'RuleScript': (7, '1ca43707025bb5706d8b440559f4934dad9debf82b9be2249230f9e57172375e'),
}
# These registrations also contain exact matchers. Include the URI
# expression in the digest so a prefix/plain substitution changes it.
EXTRA_DIRECT = {
    'System': (24, '68af0ea9c59c139f48deb4ccfc072f522d4dd00fc1965a5690e1dfbc93f8b330'),
    'PeriphExec': (16, 'ec8137067bd054a589fb9b0b9f0dd1f7e5d7fd9e41f7592e669c5df7d0c89ec1'),
    'Protocol': (4, '78b67d295ec913c603db4249cfa2c5a654f9ef66c0839edfbfc663d9dd599aa5'),
    'Provision': (8, 'f24f94b292527436593e7d2401eb3bdc2a7bb1c1a3a54fc402bce133b77df05a'),
    'Mqtt': (5, 'e59ddb6d5ac0c5c4c7e3942dfbffe30b1abb359cd20d32c57668b2bc493d6f24'),
}
EXTRA = re.compile(r'server->on\(\s*(AsyncURIMatcher::exact\("[^"]+"\)|"[^"]+")\s*,\s*(HTTP_\w+)\s*,\s*'
                   r'FASTBEE_DIRECT_REQUEST\((\w+)\(request\)\)\);')
DIRECT = re.compile(r'server->on\(\s*"([^"]+)"\s*,\s*(HTTP_\w+)\s*,\s*'
                    r'FASTBEE_DIRECT_REQUEST\((\w+)\(request(?:,\s*([^)]*))?\)\)\);')

PRELUDE = r'''
#include <cassert>
#include <cstdlib>
#include <cstring>
#include <functional>
#include <new>
static size_t allocations;
void* operator new(std::size_t n) {
    ++allocations;
    if (auto* p = std::malloc(n ? n : 1)) return p;
    throw std::bad_alloc();
}
void* operator new[](std::size_t n) { return ::operator new(n); }
void operator delete(void* p) noexcept { std::free(p); }
void operator delete[](void* p) noexcept { std::free(p); }
void operator delete(void* p, std::size_t) noexcept { std::free(p); }
void operator delete[](void* p, std::size_t) noexcept { std::free(p); }
enum Verb { HTTP_GET, HTTP_POST, HTTP_DELETE, HTTP_PUT };
struct AsyncWebServerRequest {
    const void* who = nullptr;
    const char* name = nullptr;
    bool flag = false;
    bool throughRelay = false;
    int count = 0;
};
struct AsyncURIMatcher {
    const char* uri;
    bool isExact;
    AsyncURIMatcher(const char* path, bool exact = false) : uri(path), isExact(exact) {}
    static AsyncURIMatcher exact(const char* path) { return {path, true}; }
    AsyncURIMatcher(const AsyncURIMatcher&) = delete;
    AsyncURIMatcher(AsyncURIMatcher&&) = default;
};
struct AsyncWebServer {
    using Fn = std::function<void(AsyncWebServerRequest*)>;
    struct Entry { const char* uri; Verb verb; Fn fn; bool isExact; };
    Entry entries[24]{};
    unsigned n = 0;
    void on(AsyncURIMatcher path, Verb verb, Fn handler) {
        assert(n < 24);
        entries[n++] = {path.uri, verb, handler, path.isExact};
    }
};
#include "network/handlers/DirectRequestRoutes.h"
static_assert(FASTBEE_COMPACT_HTTP_ROUTES == EXPECT_COMPACT);
template<class Original, class Pilot>
void check() {
    // A deliberately oversized functor must trigger our heap counter.
    auto control = allocations;
    struct Oversized {
        unsigned char state[128]{};
        void operator()(AsyncWebServerRequest*) const {}
    };
    { AsyncWebServer::Fn large = Oversized{}; large(nullptr); }
    assert(allocations > control);
    Original old;
    Pilot one, two;
    AsyncWebServer a{}, b{}, c{};
    old.setupRoutes(&a);
    auto start = allocations;
    one.setupRoutes(&b);
    two.setupRoutes(&c);
    assert(a.n == b.n && b.n == c.n);
    for (unsigned i = 0; i < a.n; ++i) {
        const auto& baseline = a.entries[i];
        AsyncWebServerRequest ref{};
        baseline.fn(&ref);
        assert(ref.who == &old && ref.count == 1 && ref.name);
        auto invoke = [&](const auto& now, const Pilot* owner) {
            assert(baseline.verb == now.verb && !std::strcmp(baseline.uri, now.uri));
            assert(baseline.isExact == now.isExact);
            auto callbackCopy = now.fn;
            AsyncWebServerRequest result{};
            callbackCopy(&result);
            assert(result.count == 1 && result.who == owner);
            assert(result.name && !std::strcmp(ref.name, result.name));
            assert(ref.flag == result.flag && ref.throughRelay == result.throughRelay);
        };
        invoke(c.entries[i], &two);
        invoke(b.entries[i], &one);
    }
    assert(allocations == start);
}
'''

def mock(owner, source, calls):
    methods = {name for _, _, name, _ in calls if name != 'dispatchRelayRequest'}
    methods |= {arg.split("::")[-1] for _, _, name, arg in calls if name == 'dispatchRelayRequest'}
    out = ["class " + owner + " { public: void setupRoutes(AsyncWebServer*); private:"]
    for name in sorted(methods):
        flag = name == "handleImportConfiguration"
        out.append("void " + name + "(AsyncWebServerRequest* r" + (", bool flag" if flag else "") +
                   ') { ++r->count; r->who = this; r->name = "' + name + '";' +
                   (" r->flag = flag;" if flag else "") + " }")
    if owner == "ModbusRouteHandler":
        out.append("void dispatchRelayRequest(AsyncWebServerRequest* r, void (ModbusRouteHandler::*f)"
                   "(AsyncWebServerRequest*)) { r->throughRelay = true; (this->*f)(r); }")
    out.extend(["};", source])
    return "\n".join(out)


class DirectRequestTest(unittest.TestCase):
    def test_routes_owners_arguments_and_inline_storage(self):
        code = [PRELUDE]
        checks = []
        for stem, (count, digest) in {**FINGERPRINTS, **EXTRA_DIRECT}.items():
            owner = stem + 'RouteHandler'
            src = (ROOT / 'src/network/handlers' / (owner + '.cpp')).read_text(encoding='utf-8-sig')
            table = re.search(r'void ' + owner + r'::setupRoutes\([^)]*\)\s*\{.*?\n\}', src, re.S)[0]
            if stem in EXTRA_DIRECT:
                # Compile all request-only entries, even feature-gated ones.
                # JSON registrations and delegation stay outside this probe.
                calls = [(*row, '') for row in EXTRA.findall(table)]
                self.assertEqual(table.count('server->on('), count, owner)
                self.assertEqual(table.count('FASTBEE_DIRECT_REQUEST('), count, owner)
                table = (table.split('#endif', 1)[0] + '#endif\n' +
                         '\n'.join(m[0] for m in EXTRA.finditer(table)) + '\n}')
            else:
                calls = DIRECT.findall(table)
            self.assertEqual(len(calls), count, owner)
            self.assertEqual(table.count('server->on('), count, owner)
            self.assertEqual(hashlib.sha256(json.dumps(calls).encode()).hexdigest(), digest, owner)
            # Recreate the original [this] path independently of the new adapter.
            plain = re.sub(r'#if FASTBEE_COMPACT_HTTP_ROUTES.*?#endif', 'auto* server = web;', table, flags=re.S)
            plain = re.sub(r'FASTBEE_DIRECT_REQUEST\((.+)\)\);',
                           r'[this](AsyncWebServerRequest* request) { \1; });', plain)
            for ns, body in [('baseline', plain), ('candidate', table)]:
                code += ['namespace ' + ns + ' {', mock(owner, body, calls), '}']
            checks.append('check<baseline::' + owner + ',candidate::' + owner + '>();')
        code += ['int main() {', *checks, '}']
        # chip, OTA, transfer, viewer, logging, SDK flash, explicit partition, PSRAM, compact
        profiles = [
            ('ESP32C3', 0, 1, 1, 0, 4, None, None, 1),
            ('ESP32C6', 0, 0, 0, 1, 4, None, None, 1),
            ('ESP32C6', 1, 0, 0, 0, 4, None, None, 0),
            ('ESP32S3', 0, 1, 1, 0, 4, None, None, 0),
            # C6 F8R0: PIO SDK says 4 MiB, IDF says 8 MiB.
            ('ESP32C6', 1, 1, 1, 1, 4, 8, 0, 1),
            ('ESP32C6', 1, 1, 1, 1, 8, 8, 0, 1),
            ('ESP32C6', 1, 1, 1, 1, 8, None, 0, 0),
            ('ESP32C6', 1, 1, 1, 1, 8, 8, 1, 0),
            ('ESP32C6', 1, 1, 1, 1, 8, 8, None, 0),
            ('ESP32C3', 1, 1, 1, 1, 8, 8, 0, 0),
            # The same F8 partition has different SDK sizes under PIO and IDF.
            ('ESP32', 0, 1, 1, 0, 4, 4, 0, 1),
            *((chip, 1, 1, 1, 1, sdk, 8, psram, 1)
              for chip, pio in [('ESP32', 4), ('ESP32S3', 16)]
              for sdk in (pio, 8) for psram in (0, 1)),
            ('ESP32S3', 1, 1, 1, 1, 16, 16, 1, 0),
            ('ESP32S3', 1, 1, 1, 1, 16, 16, 0, 0),
        ]
        with tempfile.TemporaryDirectory() as temp:
            folder = Path(temp)
            (folder / 'ESPAsyncWebServer.h').write_text('#pragma once\n', encoding='utf-8')
            probe = folder / 'probe.cpp'
            probe.write_text('\n'.join(code), encoding='utf-8')
            binary = folder / ('probe.exe' if os.name == 'nt' else 'probe')
            for chip, ota, transfer, viewer, logging, sdk, partition, psram, compact in profiles:
                with self.subTest(chip=chip, ota=ota, sdk=sdk, partition=partition, psram=psram):
                    flags = [] if partition is None else [f'-DARDUINO_PARTITION_{partition}MB']
                    if psram is not None:
                        flags.append(f'-DFASTBEE_USE_PSRAM={psram}')
                    if psram and chip in ('ESP32', 'ESP32S3'):
                        flags.append('-DBOARD_HAS_PSRAM')
                    screen = int(chip == 'ESP32S3')
                    flags += [f'-DFASTBEE_ENABLE_SCREEN_PANEL={screen}', f'-DFASTBEE_ENABLE_SCREEN_UI={screen}',
                              f'-DFASTBEE_ENABLE_OTA_FS={ota}']
                    args = ['g++', '-std=c++17', '-Os', '-finput-charset=UTF-8', '-I', str(folder),
                            '-I', str(ROOT / 'include'), f'-DCONFIG_ESPTOOLPY_FLASHSIZE_{sdk}MB=1', *flags,
                            '-DCONFIG_IDF_TARGET_' + chip + '=1', f'-DFASTBEE_ENABLE_OTA={ota}',
                            f'-DFASTBEE_ENABLE_CONFIG_TRANSFER={transfer}', f'-DEXPECT_COMPACT={compact}',
                            f'-DFASTBEE_ENABLE_LOG_VIEWER={viewer}', f'-DFASTBEE_ENABLE_FILE_LOGGING={logging}',
                            str(probe), '-o', str(binary)]
                    subprocess.run(args, check=True, timeout=90)
                    subprocess.run([str(binary)], check=True, timeout=15)

    def test_incomplete_custom_and_dedicated_profiles_keep_direct_callbacks(self):
        # Vary one fact at a time against a standard ESP32-F8R0 or S3-F8R8.
        # Only preprocess these exclusions. The callbacks are exercised above.
        classic = dict(CONFIG_IDF_TARGET_ESP32=1, ARDUINO_PARTITION_8MB=1,
                       FASTBEE_ENABLE_OTA=1, FASTBEE_ENABLE_OTA_FS=1, FASTBEE_USE_PSRAM=0,
                       FASTBEE_ENABLE_SCREEN_PANEL=0, FASTBEE_ENABLE_SCREEN_UI=0)
        s3 = dict(classic, CONFIG_IDF_TARGET_ESP32=None, CONFIG_IDF_TARGET_ESP32S3=1,
                  BOARD_HAS_PSRAM=1, FASTBEE_USE_PSRAM=1, FASTBEE_ENABLE_SCREEN_PANEL=1,
                  FASTBEE_ENABLE_SCREEN_UI=1)
        f4 = dict(classic, ARDUINO_PARTITION_8MB=None, ARDUINO_PARTITION_4MB=1,
                  FASTBEE_ENABLE_OTA=0, FASTBEE_ENABLE_OTA_FS=0)
        cases = [
            (classic, dict(CONFIG_IDF_TARGET_ESP32=None)),
            (classic, dict(CONFIG_IDF_TARGET_ESP32=0)),
            (classic, dict(CONFIG_IDF_TARGET_ESP32=None, CONFIG_IDF_TARGET_ESP32S2=1)),
            (classic, dict(ARDUINO_PARTITION_8MB=None, ARDUINO_PARTITION_8MB_CUSTOM=1)),
            (classic, dict(ARDUINO_PARTITION_8MB=0)),
            (classic, dict(ARDUINO_PARTITION_4MB=1)),
            (classic, dict(FASTBEE_ENABLE_OTA=0, FASTBEE_ENABLE_OTA_FS=0)),
            (classic, dict(FASTBEE_ENABLE_OTA_FS=0)),
            (classic, dict(FASTBEE_USE_PSRAM=None)),
            (classic, dict(BOARD_HAS_PSRAM=1)),
            (classic, dict(FASTBEE_ENABLE_SCREEN_PANEL=1)),
            (classic, dict(FASTBEE_CUSTOM_FEATURES=1)),
            (classic, dict(FASTBEE_EXT_PROFILE=1)),
            (f4, dict(FASTBEE_USE_PSRAM=1, BOARD_HAS_PSRAM=1)),
            (f4, dict(FASTBEE_ENABLE_OTA=1, FASTBEE_ENABLE_OTA_FS=1)),
            (f4, dict(CONFIG_IDF_TARGET_ESP32=None, CONFIG_IDF_TARGET_ESP32S3=1,
                      FASTBEE_ENABLE_SCREEN_PANEL=1, FASTBEE_ENABLE_SCREEN_UI=1)),
            (s3, dict(ARDUINO_PARTITION_16MB=1)),
            (s3, dict(BOARD_HAS_PSRAM=None)),
            (s3, dict(FASTBEE_ENABLE_SCREEN_UI=0)),
            (s3, dict(FASTBEE_EXT_PROFILE=2)),
            (s3, dict(FASTBEE_BOARD_OSPTEK_4PRO=1)),
            (s3, dict(CONFIG_IDF_TARGET_ESP32S3=None, CONFIG_IDF_TARGET_ESP32P4=1,
                      FASTBEE_BOARD_HIWONDER_P4C5_CAM=1, FASTBEE_HIWONDER_CAMERA_TRIAL=1)),
            (s3, dict(FASTBEE_BOARD_JC1060P470C=1)),
            (s3, dict(FASTBEE_BOARD_HIWONDER_P4C5_CAM=1)),
            (s3, dict(FASTBEE_PROBE_BOARD=1)),
            (s3, dict(FASTBEE_PROBE_WAVESHARE_KIT=1)),
        ]
        probe = '''#include "network/handlers/DirectRequestRoutes.h"
#if !defined(FASTBEE_COMPACT_HTTP_ROUTES) || FASTBEE_COMPACT_HTTP_ROUTES
#error Unexpected compact HTTP routes
#endif
'''
        with tempfile.TemporaryDirectory() as temp:
            (Path(temp) / 'ESPAsyncWebServer.h').write_text('#pragma once\n', encoding='utf-8')
            for base, overrides in cases:
                with self.subTest(base=base, overrides=overrides):
                    flags = [f'-D{k}={v}' for k, v in {**base, **overrides}.items() if v is not None]
                    subprocess.run(['g++', '-std=c++17', '-E', '-x', 'c++', '-I', temp, '-I', str(ROOT / 'include'),
                                    *flags, '-'], input=probe.encode(), stdout=subprocess.DEVNULL,
                                   check=True, timeout=15)
