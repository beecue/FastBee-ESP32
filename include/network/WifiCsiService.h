#pragma once

#include "core/FeatureFlags.h"

#if FASTBEE_ENABLE_WIFI_CSI
#include <ArduinoJson.h>

class WebHandlerContext;
class AsyncWebServerRequest;

namespace FastBee::WifiCsiService {

void handle(WebHandlerContext& ctx, AsyncWebServerRequest* request, JsonVariantConst body);
void maintain(WebHandlerContext& ctx, bool webRunning);
void registerObserver();
// 停用路径只撤销代次、关闭采样入口，SDK 的清理由维护线程串行完成。
void cancel();

} // namespace FastBee::WifiCsiService
#endif
