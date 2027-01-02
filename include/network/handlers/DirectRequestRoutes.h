#pragma once

#include <ESPAsyncWebServer.h>
#include <type_traits>
#include <utility>
#include "core/ChipConfig.h"

// The C6 F8R0 Arduino SDK may report 4 MiB. Its partition marker, OTA
// and memory flags are the same in both builds. Keep the F4 rule separate.
#if CHIP_HAS_EXPLICIT_TARGET && defined(FASTBEE_ENABLE_OTA) && \
    (((CHIP_IS_ESP32C3 || CHIP_IS_ESP32C6) && defined(CONFIG_ESPTOOLPY_FLASHSIZE_4MB) && !FASTBEE_ENABLE_OTA) || \
     (CHIP_IS_ESP32C6 && defined(ARDUINO_PARTITION_8MB) && FASTBEE_ENABLE_OTA && \
      defined(FASTBEE_USE_PSRAM) && !FASTBEE_USE_PSRAM && !defined(BOARD_HAS_PSRAM)))
#define FASTBEE_COMPACT_HTTP_ROUTES 1
// For F8, the Arduino SDK can report 4 MiB on classic ESP32 or 16 MiB on
// S3. Both toolchains carry the selected partition and build feature flags.
// Keep custom images and dedicated boards on their original callback path.
#elif CHIP_HAS_EXPLICIT_TARGET && (CHIP_IS_CLASSIC_ESP32 || CHIP_IS_ESP32S3) && \
    !FASTBEE_CUSTOM_FEATURES && !FASTBEE_EXT_PROFILE && !FASTBEE_BOARD_OSPTEK_4PRO && \
    !FASTBEE_BOARD_JC1060P470C && !FASTBEE_BOARD_HIWONDER_P4C5_CAM && \
    !defined(FASTBEE_PROBE_BOARD) && !defined(FASTBEE_PROBE_WAVESHARE_KIT) && \
    defined(FASTBEE_ENABLE_SCREEN_PANEL) && FASTBEE_ENABLE_SCREEN_PANEL == CHIP_IS_ESP32S3 && \
    defined(FASTBEE_ENABLE_SCREEN_UI) && FASTBEE_ENABLE_SCREEN_UI == CHIP_IS_ESP32S3 && \
    defined(FASTBEE_USE_PSRAM) && FASTBEE_USE_PSRAM == defined(BOARD_HAS_PSRAM) && \
    defined(FASTBEE_ENABLE_OTA) && defined(FASTBEE_ENABLE_OTA_FS) && FASTBEE_ENABLE_OTA == FASTBEE_ENABLE_OTA_FS && \
    !defined(ARDUINO_PARTITION_16MB) && \
    ((ARDUINO_PARTITION_4MB == 1 && !defined(ARDUINO_PARTITION_8MB) && CHIP_IS_CLASSIC_ESP32 && \
      !FASTBEE_ENABLE_OTA && !FASTBEE_USE_PSRAM) || \
     (ARDUINO_PARTITION_8MB == 1 && !defined(ARDUINO_PARTITION_4MB) && FASTBEE_ENABLE_OTA == 1))
#define FASTBEE_COMPACT_HTTP_ROUTES 1
#else
#define FASTBEE_COMPACT_HTTP_ROUTES 0
#endif

#if FASTBEE_COMPACT_HTTP_ROUTES

namespace FastBee {

// This stack-only adapter handles direct, three-argument registrations only.
// URI literals decay to const char*. Move exact matchers intact, including
// their match policy. Uploads, body consumers and other captures stay on web.
struct DirectRequestRoutes final {
    AsyncWebServer* const web;
    void* const handler;
    using Callback = void (*)(void*, AsyncWebServerRequest*);

    template<class Uri, class Method>
#if defined(__GNUC__) && !defined(__clang__)
    __attribute__((noinline, noclone))
#elif defined(__clang__)
    __attribute__((noinline))
#endif
    void on(Uri uri, Method method, Callback dispatch) const {
        // The server outlives this adapter. Capture only the original handler
        // pointer and a stateless thunk, never the address of the adapter.
        const auto invoke = [owner = handler, dispatch](AsyncWebServerRequest* request) {
            dispatch(owner, request);
        };
        // libstdc++'s inline storage includes a member function pointer.
        using Slot = void (DirectRequestRoutes::*)();
        using Closure = decltype(invoke);
        static_assert(std::is_trivially_copyable<Closure>::value &&
                      sizeof(Closure) <= sizeof(Slot) && alignof(Slot) % alignof(Closure) == 0,
                      "Route callback must stay in std::function's inline storage");
        web->on(std::move(uri), method, invoke);
    }
};

} // namespace FastBee

// Use the handler instance type from the enclosing member function. Only
// direct calls are valid here, with no captures beyond the handler itself.
#define FASTBEE_DIRECT_REQUEST(action) \
    [](void* owner, AsyncWebServerRequest* request) { static_cast<RouteOwner*>(owner)->action; }

#else

#define FASTBEE_DIRECT_REQUEST(action) \
    [this](AsyncWebServerRequest* request) { action; }

#endif
