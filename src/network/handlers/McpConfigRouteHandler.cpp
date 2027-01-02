#include "network/handlers/McpConfigRouteHandler.h"

#include <cstring>
#include <new>

#include "core/FeatureFlags.h"
#include "network/WebHandlerContext.h"
#include "network/NetworkManager.h"
#include "network/handlers/HandlerUtils.h"
#include "network/JsonDocumentResponse.h"
#include "network/SameOrigin.h"
#include "protocols/ProtocolManager.h"
#include "utils/PsramJsonDocument.h"
#if !defined(UNIT_TEST) && FASTBEE_ENABLE_MCP_MAINTENANCE
#include "core/PeripheralExecution.h"
#include "core/PeriphExecExecutor.h"
#include "core/PeriphExecManager.h"
#include "network/OTAManager.h"
#include "network/handlers/SystemRouteHandler.h"
#include "systems/SystemRebooter.h"
#endif
#if FASTBEE_ENABLE_MQTT
#include "network/handlers/MqttRouteHandler.h"
#endif

#if FASTBEE_ENABLE_MCP_CONFIG || defined(UNIT_TEST)

namespace {

struct BodyBuffer {
    String content;
    bool oversized = false;
};
using BodyOwner = std::unique_ptr<BodyBuffer>;

BodyOwner* bodyOf(AsyncWebServerRequest* request) {
    return static_cast<BodyOwner*>(request->_tempObject);
}

void releaseBody(AsyncWebServerRequest* request) {
    delete bodyOf(request);
    request->_tempObject = nullptr;
}

int errorStatus(const String& code) {
    if (code == "CONFIG_REVISION_CONFLICT" || code == "IDEMPOTENCY_CONFLICT" ||
        code == "PREFLIGHT_FAILED" || code == "CONFIRMATION_REQUIRED" ||
        code == "OPERATION_IN_PROGRESS") return 409;
    if (code == "OPERATION_NOT_FOUND") return 404;
    if (code == "MQTT_TEST_NOT_FOUND") return 404;
    if (code == "QUOTA_EXCEEDED") return 413;
    if (code == "DEVICE_CHANNEL_UNAVAILABLE") return 503;
    if (code == "OUTCOME_UNKNOWN") return 200;
    return 400;
}

} // namespace

McpConfigRouteHandler::McpConfigRouteHandler(WebHandlerContext* ctx) : ctx_(ctx) {
    service_.reset(new (std::nothrow) FastBee::ManagedConfigApplyService());
#if !defined(UNIT_TEST) && FASTBEE_ENABLE_MCP_MAINTENANCE
    maintenanceService_.reset(new (std::nothrow) FastBee::ManagedMaintenanceService());
    FastBee::ManagedMaintenanceHooks hooks;
    hooks.currentRevision = [this] {
        JsonDocument capabilities;
        String error;
        if (!service_ || !service_->capabilities(capabilities, error)) return String();
        return capabilities["revision"].as<String>();
    };
    hooks.restart = [](String&) {
        SystemRebooter::scheduleReboot("Trusted MCP maintenance restart", 2000, RestartReason::USER_COMMAND);
        return true;
    };
    hooks.accountUpdate = [this](const String& username, const String& current, const String& next, String& error) {
        if (!ctx_->userManager || !ctx_->userManager->changePassword(username, current, next)) {
            error = "ACCOUNT_UPDATE_REJECTED";
            return false;
        }
        return true;
    };
    hooks.accountUnlock = [this](const String& username, String& error) {
        if (!ctx_->userManager) {
            error = "ACCOUNT_UPDATE_REJECTED";
            return false;
        }
        ctx_->userManager->unlockAccount(username);
        return true;
    };
    hooks.factoryReset = [this](const String& password, String& error) {
        SystemRouteHandler system(ctx_);
        auto result = system.executeFactoryResetForMcp(
            static_cast<AsyncWebServerRequest*>(maintenanceService_->requestContext()), password);
        if (!result.success) error = result.partial ? String("OUTCOME_UNKNOWN")
            : result.error.isEmpty() ? String("FACTORY_RESET_FAILED") : result.error;
        if (result.success) {
            SystemRebooter::scheduleReboot("Trusted MCP factory reset", 2000, RestartReason::FACTORY_RESET);
        }
        return result.success;
    };
    hooks.output = [this](const String& target, const String& command, const String& value, String& error) {
        PeriphExecExecutor* executor = PeriphExecManager::getInstance().getExecutor();
        if (!executor) {
            error = "CAPABILITY_UNSUPPORTED";
            return false;
        }
        auto* request = static_cast<AsyncWebServerRequest*>(maintenanceService_->requestContext());
        const AuthResult auth = request ? ctx_->authenticateRequest(request) : AuthResult{};
        if (!auth.success) {
            error = "CONTROL_SESSION_UNCONFIRMED";
            return false;
        }
        PeripheralManager& pm = PeripheralManager::getInstance();
        FastBee::OrdinaryControlContext control;
        if (!pm.beginOrdinaryControl(FastBee::OrdinaryControl::Source::Http, auth.outputActor,
                FastBee::OrdinaryControl::DefaultManualHoldMs, false, 0, String(),
                FastBee::SensorConfigEpoch::current(), {}, control)) {
            error = "CONTROL_CONTEXT_UNCONFIRMED";
            return false;
        }
        ExecAction action;
        action.targetPeriphId = target;
        action.actionValue = value;
        if (command == "TOGGLE") action.actionType = static_cast<uint8_t>(ExecActionType::ACTION_GPIO_TOGGLE);
        else if (command == "MODBUS_WRITE") {
            action.actionType = static_cast<uint8_t>(ExecActionType::ACTION_MODBUS_REG_WRITE);
        } else if (value == "0" || value == "0.0") {
            action.actionType = static_cast<uint8_t>(ExecActionType::ACTION_LOW);
        } else {
            action.actionType = static_cast<uint8_t>(ExecActionType::ACTION_HIGH);
        }
        FastBee::OrdinaryControlResult result;
        const bool accepted = executor->executeActionItem(action, value, String(), FastBee::UartEventOrigin{},
            nullptr, &control, &result);
        pm.finishOrdinaryControl(control, false);
        if (!accepted && result.evaluated) error = result.reason;
        else if (!accepted && error.isEmpty()) error = "CONTROL_TARGET_UNKNOWN";
        return accepted;
    };
#if FASTBEE_ENABLE_OTA
    hooks.otaBegin = [this](size_t size, String& error) {
        if (!ctx_->otaManager || !ctx_->otaManager->beginOTA(size)) {
            error = "OTA_BEGIN_FAILED";
            return false;
        }
        return true;
    };
    hooks.otaWrite = [this](const uint8_t* data, size_t len, String& error) {
        if (!ctx_->otaManager) {
            error = "OUTCOME_UNKNOWN";
            return static_cast<size_t>(0);
        }
        return ctx_->otaManager->writeData(data, len);
    };
    hooks.otaEnd = [this](String& error) {
        if (!ctx_->otaManager || !ctx_->otaManager->endOTA()) {
            error = "OUTCOME_UNKNOWN";
            return false;
        }
        SystemRebooter::scheduleReboot("Trusted MCP local OTA completed", 3000, RestartReason::OTA_UPDATE);
        return true;
    };
    hooks.otaCancel = [this] { if (ctx_->otaManager) ctx_->otaManager->cancelOTA(); };
#else
    hooks.otaBegin = [](size_t, String& error) {
        error = "CAPABILITY_UNSUPPORTED";
        return false;
    };
    hooks.otaWrite = [](const uint8_t*, size_t, String&) { return static_cast<size_t>(0); };
    hooks.otaEnd = [](String& error) {
        error = "CAPABILITY_UNSUPPORTED";
        return false;
    };
    hooks.otaCancel = [] {};
#endif
    if (maintenanceService_) maintenanceService_->setHooks(hooks);
#endif
}

void McpConfigRouteHandler::setupRoutes(AsyncWebServer* server) {
#ifndef UNIT_TEST
    if (service_ && ctx_->protocolManager) service_->setProtocolManager(ctx_->protocolManager);
    if (service_ && ctx_->networkManager) {
        service_->setNetworkManager(static_cast<FBNetworkManager*>(ctx_->networkManager));
    }
#if FASTBEE_ENABLE_MQTT
    if (service_) {
        service_->setMqttTestHooks(&MqttRouteHandler::startMcpConnectionTest,
                                   &MqttRouteHandler::mcpConnectionTestStatus);
    }
#endif
#endif
    server->on(AsyncURIMatcher::exact("/api/mcp/capabilities"), HTTP_GET,
               [this](AsyncWebServerRequest* request) { handleCapabilities(request); });
    server->on(AsyncURIMatcher::exact("/api/mcp/config/snapshot"), HTTP_GET,
               [this](AsyncWebServerRequest* request) { handleSnapshot(request); });
    server->on(AsyncURIMatcher::exact("/api/mcp/config/preflight"), HTTP_POST,
               [this](AsyncWebServerRequest* request) { handlePreflight(request); }, nullptr,
               [this](AsyncWebServerRequest* request, uint8_t* data, size_t len,
                      size_t index, size_t total) {
                   accumulateBody(request, data, len, index, total);
               });
    server->on(AsyncURIMatcher::exact("/api/mcp/config/apply"), HTTP_POST,
               [this](AsyncWebServerRequest* request) { handleApply(request); }, nullptr,
               [this](AsyncWebServerRequest* request, uint8_t* data, size_t len,
                      size_t index, size_t total) {
                   accumulateBody(request, data, len, index, total);
               });
    server->on(AsyncURIMatcher::exact("/api/mcp/config/rollback"), HTTP_POST,
               [this](AsyncWebServerRequest* request) { handleRollback(request); }, nullptr,
               [this](AsyncWebServerRequest* request, uint8_t* data, size_t len,
                      size_t index, size_t total) {
                   accumulateBody(request, data, len, index, total);
               });
    server->on(AsyncURIMatcher::exact("/api/mcp/config/readback"), HTTP_POST,
               [this](AsyncWebServerRequest* request) { handleRecovery(request); }, nullptr,
               [this](AsyncWebServerRequest* request, uint8_t* data, size_t len,
                      size_t index, size_t total) {
                   accumulateBody(request, data, len, index, total);
               });
    server->on(AsyncURIMatcher::prefix("/api/mcp/config/operations/"), HTTP_GET,
               [this](AsyncWebServerRequest* request) { handleOperation(request); });
    server->on(AsyncURIMatcher::prefix("/api/mcp/secrets/"), HTTP_POST,
               [this](AsyncWebServerRequest* request) { handleSecret(request); }, nullptr,
               [this](AsyncWebServerRequest* request, uint8_t* data, size_t len,
                      size_t index, size_t total) {
                   accumulateBody(request, data, len, index, total);
               });
    // 有界 MQTT 连接测试：暂存候选 + 一次性受控重建，状态经 GET 按 testId 轮询
    server->on(AsyncURIMatcher::exact("/api/mcp/mqtt/test"), HTTP_POST,
               [this](AsyncWebServerRequest* request) { handleMqttTest(request); }, nullptr,
               [this](AsyncWebServerRequest* request, uint8_t* data, size_t len,
                      size_t index, size_t total) {
                   accumulateBody(request, data, len, index, total);
               });
    server->on(AsyncURIMatcher::exact("/api/mcp/mqtt/test"), HTTP_GET,
               [this](AsyncWebServerRequest* request) { handleMqttTestStatus(request); });
#if FASTBEE_ENABLE_MCP_MAINTENANCE
    server->on(AsyncURIMatcher::exact("/api/mcp/maintenance/execute"), HTTP_POST,
               [this](AsyncWebServerRequest* request) { handleMaintenanceExecute(request); }, nullptr,
               [this](AsyncWebServerRequest* request, uint8_t* data, size_t len, size_t index, size_t total) {
                   accumulateBody(request, data, len, index, total);
               });
    server->on(AsyncURIMatcher::prefix("/api/mcp/maintenance/operations/"), HTTP_GET,
               [this](AsyncWebServerRequest* request) { handleMaintenanceOperation(request); });
    server->on(AsyncURIMatcher::exact("/api/mcp/maintenance/ota"), HTTP_POST,
               [](AsyncWebServerRequest* request) {
                   if (!request->isSent() && !request->getResponse()) {
                       request->send(400, "application/json", "{\"success\":false,\"error\":\"INVALID_ARGUMENT\"}");
                   }
               }, nullptr,
               [this](AsyncWebServerRequest* request, uint8_t* data, size_t len, size_t index, size_t total) {
                   handleMaintenanceOta(request, data, len, index, total);
               });
#endif
}

bool McpConfigRouteHandler::admit(AsyncWebServerRequest* request, bool heavy, bool developerRequired) {
    if (!ctx_->requireSameOrigin(request)) return false;
    if (!ctx_->requireAuth(request)) return false;
    // 仅 handleCapabilities 以 developerRequired=false 调用：非秘密元数据/revision
    // 供设备页产品包预览等浏览器只读流程使用；快照、全部写入与维护路由保持开发者模式。
    if (developerRequired && !ctx_->requireDeveloperMode(request)) return false;
    if (!service_) {
        ctx_->sendError(request, 503, "MCP configuration service unavailable");
        return false;
    }
    if (heavy && (HandlerUtils::rejectHeavyRequestOnPressure(
                      request, "MCP configuration", MemoryGuardLevel::SEVERE, 8) ||
                  HandlerUtils::checkLowMemory(request, 16384))) return false;
    return true;
}

void McpConfigRouteHandler::accumulateBody(AsyncWebServerRequest* request, uint8_t* data,
                                           size_t len, size_t index, size_t total) {
    if (index == 0) {
        releaseBody(request);
        request->_tempObject = new (std::nothrow) BodyOwner(new (std::nothrow) BodyBuffer());
        request->onDisconnect([request]() { releaseBody(request); });
        BodyOwner* body = bodyOf(request);
        if (body && *body) {
            (*body)->oversized = total > kMaxBodyBytes;
            if (!(*body)->oversized) (*body)->content.reserve(total);
        }
    }
    BodyOwner* body = bodyOf(request);
    if (!body || !*body || (*body)->oversized || total > kMaxBodyBytes) return;
    if ((*body)->content.concat(reinterpret_cast<const char*>(data), len) == false) {
        (*body)->oversized = true;
    }
}

bool McpConfigRouteHandler::parseBody(AsyncWebServerRequest* request, JsonDocument& document) {
    BodyOwner* body = bodyOf(request);
    if (!body || !*body || (*body)->oversized || (*body)->content.isEmpty()) {
        const bool oversized = body && *body && (*body)->oversized;
        releaseBody(request);
        ctx_->sendError(request, oversized ? 413 : 400,
                        oversized ? "JSON body too large" : "Missing JSON body");
        return false;
    }
    const DeserializationError parseError = deserializeJson(document, (*body)->content.c_str(),
                                                            (*body)->content.length());
    releaseBody(request);
    if (parseError || document.overflowed() || !document.is<JsonObject>()) {
        ctx_->sendBadRequest(request, "Invalid or incomplete JSON body");
        return false;
    }
    return true;
}

void McpConfigRouteHandler::sendDocument(AsyncWebServerRequest* request,
                                         JsonDocument& document, int status) {
    if (document.overflowed()) {
        HandlerUtils::sendJsonError(request, 503, "JSON document allocation failed", 5);
        return;
    }
    auto* response = new (std::nothrow) FastBee::JsonDocumentResponse(std::move(document));
    if (!response || !response->_sourceValid()) {
        delete response;
        HandlerUtils::sendJsonError(request, 503, "JSON response allocation failed", 5);
        return;
    }
    response->setCode(status);
    response->addHeader("Connection", "close");
    request->send(response);
}

void McpConfigRouteHandler::handleCapabilities(AsyncWebServerRequest* request) {
    // 完整 sections 视图保留重请求准入；连接器只需要 revision/limits 时，
    // metadata 视图避免构造全部 sections 文档，并使用小响应的 CRITICAL 准入。
    const bool metadataOnly = ctx_->getParamBool(request, "metadata", false);
    if (!admit(request, !metadataOnly, false)) return;
    if (metadataOnly && (HandlerUtils::rejectHeavyRequestOnPressure(
            request, "MCP metadata", MemoryGuardLevel::CRITICAL, 5) ||
        HandlerUtils::checkLowMemory(request, 4096))) return;
    if (!service_) {
        ctx_->sendError(request, 503, "MCP configuration service unavailable");
        return;
    }
    auto output = FastBee::makeJsonDocument();
    String error;
    service_->capabilities(output, error, metadataOnly);
    if (output["success"] | false) {
        output["developerModeEnabled"] = ctx_->isDeveloperModeEnabled();
    }
    sendDocument(request, output, output["success"] | false ? 200 : 503);
}

void McpConfigRouteHandler::handleSnapshot(AsyncWebServerRequest* request) {
    if (!admit(request, true)) return;
    std::vector<String> sections;
    const String selected = ctx_->getParamValue(request, "sections", "");
    int start = 0;
    while (start < selected.length()) {
        int end = selected.indexOf(',', start);
        if (end < 0) end = selected.length();
        String section = selected.substring(start, end);
        section.trim();
        if (section.isEmpty() || section.length() > 24 || sections.size() >= 16) {
            ctx_->sendBadRequest(request, "Invalid sections selection");
            return;
        }
        sections.push_back(section);
        start = end + 1;
    }
    auto output = FastBee::makeJsonDocument();
    String error;
    service_->snapshot(sections, output, error);
    output["snapshotAtMs"] = millis();
    sendDocument(request, output, output["success"] | false ? 200 : errorStatus(error));
}

void McpConfigRouteHandler::handlePreflight(AsyncWebServerRequest* request) {
    if (!admit(request, true)) return;
    auto input = FastBee::makeJsonDocument();
    if (!parseBody(request, input)) return;
    auto output = FastBee::makeJsonDocument();
    String error;
    service_->preflight(input, output, error);
    sendDocument(request, output, output["success"] | false ? 200 : errorStatus(output["code"].as<const char*>()));
}

void McpConfigRouteHandler::handleApply(AsyncWebServerRequest* request) {
    if (!admit(request, true)) return;
    auto input = FastBee::makeJsonDocument();
    if (!parseBody(request, input)) return;
#ifndef UNIT_TEST
    if (service_ && ctx_->protocolManager) service_->setProtocolManager(ctx_->protocolManager);
    if (service_ && ctx_->networkManager) {
        service_->setNetworkManager(static_cast<FBNetworkManager*>(ctx_->networkManager));
    }
#endif
    auto output = FastBee::makeJsonDocument();
    String error;
    service_->apply(input, output, error);
    sendDocument(request, output, error.isEmpty() ? 200 : errorStatus(error));
}

void McpConfigRouteHandler::handleOperation(AsyncWebServerRequest* request) {
    if (!admit(request)) return;
    const String prefix = "/api/mcp/config/operations/";
    const String path = request->url();
    if (!path.startsWith(prefix)) {
        ctx_->sendBadRequest(request, "Invalid operation path");
        return;
    }
    const String id = path.substring(prefix.length());
    if (id.isEmpty() || id.length() > 40 || id.indexOf('/') >= 0) {
        ctx_->sendBadRequest(request, "Invalid operation ID");
        return;
    }
    auto output = FastBee::makeJsonDocument();
    String error;
    const bool found = service_->operation(id, output, error);
    sendDocument(request, output, found ? 200 : 404);
}

void McpConfigRouteHandler::handleRecovery(AsyncWebServerRequest* request) {
    if (!admit(request, true)) return;
    auto input = FastBee::makeJsonDocument();
    if (!parseBody(request, input)) return;
    const String operationId = input["operationId"].as<const char*>();
    if (operationId.isEmpty()) {
        ctx_->sendBadRequest(request, "operationId is required");
        return;
    }
    auto output = FastBee::makeJsonDocument();
    String error;
    service_->recoverOperation(operationId, output, error);
    sendDocument(request, output, error == "OPERATION_NOT_FOUND" ? 404 : 200);
}

void McpConfigRouteHandler::handleRollback(AsyncWebServerRequest* request) {
    if (!admit(request, true)) return;
    auto input = FastBee::makeJsonDocument();
    if (!parseBody(request, input)) return;
#ifndef UNIT_TEST
    if (service_ && ctx_->protocolManager) service_->setProtocolManager(ctx_->protocolManager);
    if (service_ && ctx_->networkManager) {
        service_->setNetworkManager(static_cast<FBNetworkManager*>(ctx_->networkManager));
    }
#endif
    auto output = FastBee::makeJsonDocument();
    String error;
    service_->rollback(input, output, error);
    sendDocument(request, output, error.isEmpty() ? 200 : errorStatus(error));
}

void McpConfigRouteHandler::handleMqttTest(AsyncWebServerRequest* request) {
    if (!admit(request, true)) return;
    auto input = FastBee::makeJsonDocument();
    if (!parseBody(request, input)) return;
#ifndef UNIT_TEST
#if FASTBEE_ENABLE_MQTT
    // 覆盖管理器后初始化场景：每次请求前重新注入生产测试钩子
    service_->setMqttTestHooks(&MqttRouteHandler::startMcpConnectionTest,
                               &MqttRouteHandler::mcpConnectionTestStatus);
#endif
#endif
    auto output = FastBee::makeJsonDocument();
    String error;
    service_->mqttTest(input.as<JsonVariantConst>(), output, error);
    sendDocument(request, output, error.isEmpty() ? 200 : errorStatus(error));
}

void McpConfigRouteHandler::handleMqttTestStatus(AsyncWebServerRequest* request) {
    if (!admit(request)) return;
    const String testId = ctx_->getParamValue(request, "testId", "");
    if (testId.isEmpty() || testId.length() > 64) {
        ctx_->sendBadRequest(request, "Invalid testId");
        return;
    }
#ifndef UNIT_TEST
#if FASTBEE_ENABLE_MQTT
    service_->setMqttTestHooks(&MqttRouteHandler::startMcpConnectionTest,
                               &MqttRouteHandler::mcpConnectionTestStatus);
#endif
#endif
    auto output = FastBee::makeJsonDocument();
    String error;
    service_->mqttTestStatus(testId, output, error);
    sendDocument(request, output, error.isEmpty() ? 200 : errorStatus(error));
}

void McpConfigRouteHandler::handleSecret(AsyncWebServerRequest* request) {
    if (!admit(request, true)) return;
    const String prefix = "/api/mcp/secrets/";
    const String path = request->url();
    const String secretRef = path.startsWith(prefix) ? path.substring(prefix.length()) : String();
    if (secretRef.isEmpty() || secretRef.length() > 96 || secretRef.indexOf('/') >= 0) {
        releaseBody(request);
        ctx_->sendBadRequest(request, "Invalid secret reference");
        return;
    }
    auto input = FastBee::makeJsonDocument();
    if (!parseBody(request, input)) return;
    if (input.size() != 2 || !input["value"].is<JsonString>() ||
        input["value"].as<JsonString>().size() > 1024 ||
        input["value"].as<JsonString>().size() != std::strlen(input["value"].as<const char*>()) ||
        !input["idempotencyKey"].is<JsonString>() || input["idempotencyKey"].as<JsonString>().size() == 0 ||
        input["idempotencyKey"].as<JsonString>().size() > 80) {
        ctx_->sendBadRequest(request, "Invalid one-time secret value or idempotency key");
        return;
    }
    String value = input["value"].as<const char*>();
    const String idempotencyKey = input["idempotencyKey"].as<const char*>();
    String error;
#ifndef UNIT_TEST
    if (service_ && ctx_->protocolManager) service_->setProtocolManager(ctx_->protocolManager);
    if (service_ && ctx_->networkManager) {
        service_->setNetworkManager(static_cast<FBNetworkManager*>(ctx_->networkManager));
    }
#endif
    const bool stored = service_->storeSecret(secretRef, value, idempotencyKey, error);
    value = "";
    input.clear();
    auto output = FastBee::makeJsonDocument();
    output["success"] = stored;
    if (!stored) {
        output["code"] = error;
        output["error"] = error;
    } else {
        output["data"]["consumed"] = true;
    }
    sendDocument(request, output, stored ? 200 : errorStatus(error));
}

#if FASTBEE_ENABLE_MCP_MAINTENANCE
void McpConfigRouteHandler::handleMaintenanceExecute(AsyncWebServerRequest* request) {
    if (!admit(request, true) || !maintenanceService_) return;
    auto input = FastBee::makeJsonDocument();
    if (!parseBody(request, input)) return;
    auto output = FastBee::makeJsonDocument();
    String error;
    maintenanceService_->execute(input, output, error, request);
    sendDocument(request, output, output["state"].as<String>() == "SUCCEEDED" ||
        output["state"].as<String>() == "UPLOAD_REQUIRED" ? 200 : errorStatus(error));
}

void McpConfigRouteHandler::handleMaintenanceOperation(AsyncWebServerRequest* request) {
    if (!admit(request) || !maintenanceService_) return;
    const String prefix = "/api/mcp/maintenance/operations/";
    const String path = request->url();
    const String operationId = path.startsWith(prefix) ? path.substring(prefix.length()) : String();
    if (operationId.isEmpty() || operationId.length() > 64 || operationId.indexOf('/') >= 0) {
        ctx_->sendBadRequest(request, "Invalid maintenance operation");
        return;
    }
    auto output = maintenanceService_->operation(operationId);
    sendDocument(request, output, output["success"] | false ? 200 : 404);
}

void McpConfigRouteHandler::handleMaintenanceOta(AsyncWebServerRequest* request, uint8_t* data,
        size_t len, size_t index, size_t total) {
    if (!admit(request, true) || !maintenanceService_) return;
    // 分片 body 只在本请求最后一片响应一次；中间片只写，避免对同一 request 重复 send
    // 导致真实固件大小的上传最终结果不可达。
    const bool lastChunk = index + len >= total;
    const String operationId = ctx_->getParamValue(request, "operationId", "");
    const String indexText = ctx_->getParamValue(request, "index", "");
    const bool final = ctx_->getParamBool(request, "final", false);
    if (operationId.isEmpty() || indexText.isEmpty()) {
        if (lastChunk) ctx_->sendBadRequest(request, "Missing OTA operation or offset");
        return;
    }
    char* end = nullptr;
    const unsigned long offset = strtoul(indexText.c_str(), &end, 10);
    if (!end || *end != 0 || end == indexText.c_str()) {
        if (lastChunk) ctx_->sendBadRequest(request, "Invalid OTA offset");
        return;
    }
    auto output = FastBee::makeJsonDocument();
    String error;
    maintenanceService_->writeOta(operationId, static_cast<size_t>(offset) + index, data, len,
        final && lastChunk, output, error);
    if (!lastChunk) return;
    sendDocument(request, output, output["state"].as<String>() == "SUCCEEDED" ||
        output["state"].as<String>() == "UPLOAD_REQUIRED" ? 200 : errorStatus(error));
}
#endif

#endif // FASTBEE_ENABLE_MCP_CONFIG || UNIT_TEST
