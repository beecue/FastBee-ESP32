/**
 * @description: 运行时功能配置路由处理器实现
 *
 * 端点:
 *   GET  /api/features/status    全量功能状态 JSON
 *   POST /api/features/config    保存配置（不重启）
 *   POST /api/features/apply     保存配置 + 3 秒后重启
 *   POST /api/features/estimate  编译功能的 Flash 估值和配置后的 RAM 需求（不保存）
 */

#include "network/handlers/FeatureRouteHandler.h"

#include <ArduinoJson.h>
#include <cstdlib>
#include <cstring>
#include <new>
#include "network/FeatureStatusResponse.h"

#include "core/FeatureFlags.h"
#include "core/RuntimeFeatureManager.h"
#if FASTBEE_ENABLE_AUDIO || FASTBEE_ENABLE_SD_AUDIO
#include "core/AudioService.h"
#endif
#if FASTBEE_ENABLE_RULE_SCRIPT
#include "core/RuleScriptManager.h"
#endif
#if FASTBEE_ENABLE_SCREEN_PANEL
#include "core/ScreenPanelManager.h"
#endif
#include "network/NetworkManager.h"
#include "network/WebHandlerContext.h"
#if FASTBEE_ENABLE_ROBOT_CONSOLE
#include "robot/RobotConfig.h"
#include "robot/RobotService.h"
#include "utils/ConsumedStringJsonReader.h"
#endif
#if FASTBEE_ENABLE_CAMERA
#include "CameraRoutes.h"
#elif FASTBEE_JC_V3_GB
#include "JcGbRoutes.h"
#endif
#include "network/handlers/HandlerUtils.h"
#if FASTBEE_ENABLE_SCREEN_UI
#include "screen/ScreenRuntime.h"
#endif
#include "systems/LoggerSystem.h"
#include "systems/ConfigTransaction.h"
#include "systems/SystemRebooter.h"

namespace {
// ESPAsyncWebServer calls free(_tempObject) if middleware rejects a request
// or the client disconnects. Keep the header and payload in one allocation.
struct BodyBuffer {
    size_t expected;
    size_t used;
};

BodyBuffer* bodyOf(AsyncWebServerRequest* request) {
    return static_cast<BodyBuffer*>(request->_tempObject);
}

void releaseBody(AsyncWebServerRequest* request) {
    free(request->_tempObject);
    request->_tempObject = nullptr;
}

void appendFileLoggingApplyState(JsonObject data) {
    auto& manager = FastBee::RuntimeFeatureManager::instance();
    const bool requested = manager.isUserEnabled("fileLogging");
    const bool enabled = LOGGER.isFileLoggingEnabled();
    JsonObject state = data["fileLogging"].to<JsonObject>();
    state["requested"] = requested;
    state["enabled"] = enabled;
    state["applied"] = requested == enabled;
    if (requested != enabled) {
        // Saving intent can succeed while the driver is unavailable (for
        // example, memory protection, an unmounted filesystem, or a busy
        // logger lock). Report the actual driver state instead of claiming
        // that persistence also proves successful runtime application.
        state["warning"] = requested && !manager.shouldEnable("fileLogging")
            ? "POLICY_DISABLED" : "NOT_APPLIED";
    }
}
#if FASTBEE_ENABLE_RULE_SCRIPT
void appendRuleScriptApplyState(JsonObject data) {
    auto& features = FastBee::RuntimeFeatureManager::instance();
    auto& scripts = RuleScriptManager::getInstance();
    const auto observed = scripts.observeFeatureInstance();
    const bool requested = features.isUserEnabled("ruleScript");
    const bool enabled = scripts.isRunning();
    const bool pending = observed.state == FastBee::FeatureInstanceState::CleanupPending;
    JsonObject state = data["ruleScript"].to<JsonObject>();
    state["requested"] = requested;
    state["enabled"] = enabled;
    state["applied"] = requested == enabled && !pending;
    state["cleanupPending"] = pending;
    state["instanceState"] = observed.name();
    if (requested != enabled || pending) {
        state["warning"] = pending ? "CLEANUP_PENDING" : requested && !features.shouldEnable("ruleScript")
            ? "POLICY_DISABLED" : "NOT_APPLIED";
    }
}
#endif
}  // namespace

FeatureRouteHandler::FeatureRouteHandler(WebHandlerContext* ctx) : ctx(ctx) {}

void FeatureRouteHandler::setupRoutes(AsyncWebServer* server) {
#if FASTBEE_ENABLE_ROBOT_CONSOLE
    using RobotRequest = FastBee::Robot::Request;
    auto robotRoute = [this, server](const char* path, RobotRequest action, bool write) {
        server->on(path, write ? HTTP_POST : HTTP_GET, [this, action, write](AsyncWebServerRequest* request) {
            const auto auth = ctx->authenticateRequest(request);
            if (!auth.success) {
                releaseBody(request);
                ctx->sendUnauthorized(request);
                return;
            }
            JsonDocument input;
            if (write) {
                if (!ctx->requireSameOrigin(request) ||
                    (action != RobotRequest::Control && !ctx->requireDeveloperMode(request))) {
                    releaseBody(request);
                    return;
                }
                if (!request->hasHeader("Origin") || request->header("Origin").isEmpty()) {
                    releaseBody(request);
                    ctx->sendForbidden(request);
                    return;
                }
                const BodyBuffer* body = bodyOf(request);
                const size_t size = request->contentLength();
                const size_t limit = action == RobotRequest::Control ? 256 : FastBee::Robot::kRobotConfigMaxBytes;
                const String type = request->contentType();
                if ((!type.equals("application/json") && !type.startsWith("application/json;")) ||
                    !body || !size || size > limit || size != body->expected || size != body->used) {
                    releaseBody(request);
                    ctx->sendBadRequest(request, "ROBOT_BODY_INVALID");
                    return;
                }
                const String text(reinterpret_cast<const char*>(body + 1), size);
                releaseBody(request);
                FastBee::ConsumedStringJsonReader reader{text};
                if (text.length() != size || memchr(text.c_str(), 0, size) || text.indexOf("\\u0000") >= 0 ||
                    deserializeJson(input, reader, DeserializationOption::NestingLimit(6)) ||
                    input.overflowed() || !reader.complete() || !input.is<JsonObject>()) {
                    ctx->sendBadRequest(request, "ROBOT_JSON_INVALID");
                    return;
                }
            }
            JsonDocument data;
            const char* error = FastBee::Robot::handleRequest(
                action, input.as<JsonObjectConst>(), data, auth.outputActor);
            if (action == RobotRequest::Status) {
                data["canConfigure"] = ctx->isDeveloperModeEnabled();
                data["deviceId"] = String(static_cast<uint32_t>(ESP.getEfuseMac()), HEX);
            }
            if (error) ctx->sendError(request, 409, error);
            else if (data.overflowed()) ctx->sendError(request, 503, "ROBOT_RESPONSE_UNAVAILABLE");
            else ctx->sendSuccess(request, data);
        }, nullptr, [this, write, action](AsyncWebServerRequest* request, uint8_t* bytes,
                                          size_t length, size_t index, size_t total) {
            const size_t limit = action == RobotRequest::Control ? 256 : FastBee::Robot::kRobotConfigMaxBytes;
            if (write && request->contentLength() <= limit)
                accumulateBody(request, bytes, length, index, total);
        });
    };
    robotRoute("/api/robot/status", RobotRequest::Status, false);
    robotRoute("/api/robot/config", RobotRequest::Config, false);
    robotRoute("/api/robot/config", RobotRequest::Save, true);
    robotRoute("/api/robot/control", RobotRequest::Control, true);
#if FASTBEE_ENABLE_DC_MOTOR || FASTBEE_ENABLE_PCNT || FASTBEE_ENABLE_PID_CONTROL
    robotRoute("/api/robot/axes", RobotRequest::Axes, false);
    robotRoute("/api/robot/axes", RobotRequest::SaveAxes, true);
#endif
#if FASTBEE_ENABLE_ROBOT_BATTERY || FASTBEE_ENABLE_IMU_ICM42670P || FASTBEE_ENABLE_LIDAR_MS200
    robotRoute("/api/robot/sensors", RobotRequest::Sensors, false);
    robotRoute("/api/robot/sensors", RobotRequest::SaveSensors, true);
#endif
#endif
#if FASTBEE_ENABLE_CAMERA || FASTBEE_JC_V3_GB
    auto cameraGet = [this, server](const char* path, const char* action) {
        server->on(path, HTTP_GET, [this, action](AsyncWebServerRequest* request) {
            if (ctx->requireAuth(request)) FastBee::Camera::channelRequest(*ctx, request, action);
        });
    };
    auto cameraPost = [this, server](const char* path, const char* action) {
        server->on(path, HTTP_POST, [this, action](AsyncWebServerRequest* request) {
            if (!ctx->requireAuth(request) || !ctx->requireSameOrigin(request) ||
                (strcmp(action, "preview") && !ctx->requireDeveloperMode(request))) {
                releaseBody(request);
                return;
            }
            if (!request->contentLength() ||
                request->contentLength() > FastBee::Camera::ChannelSettings::MaxBytes ||
                !request->contentType().startsWith("application/json")) {
                releaseBody(request);
                ctx->sendBadRequest(request, "CAMERA_BODY_INVALID");
                return;
            }
            JsonDocument doc;
            if (!parseBody(request, doc)) return;
            FastBee::Camera::channelRequest(*ctx, request, action, doc.as<JsonObjectConst>());
        }, nullptr, [this](AsyncWebServerRequest* request, uint8_t* data, size_t len,
                           size_t index, size_t total) {
            if (request->contentLength() <= FastBee::Camera::ChannelSettings::MaxBytes)
                accumulateBody(request, data, len, index, total);
        });
    };
    cameraGet("/api/camera/capabilities", "capabilities");
    cameraGet("/api/camera/config", "config");
    cameraGet("/api/camera/status", "status");
#if FASTBEE_HIWONDER_CAMERA_TRIAL && defined(ESP_PLATFORM)
    cameraPost("/api/camera/preview", "preview");
#endif
    cameraPost("/api/camera/config", "save");
    cameraPost("/api/camera/stop", "stop");
#endif
#if FASTBEE_ENABLE_AUDIO || FASTBEE_ENABLE_SD_AUDIO
    // Playback only. A remote caller cannot set a microphone permit, retrieve a
    // clip or simulate a physical contact. No output is retried after failure.
    server->on("/api/features/audio", HTTP_POST, [this](AsyncWebServerRequest* request) {
        if (!ctx->requireAuth(request) || !ctx->requireSameOrigin(request) ||
            !ctx->requireDeveloperMode(request)) return;
        if (!request->hasHeader("Origin") || request->header("Origin").isEmpty()) {
            ctx->sendForbidden(request); return;
        }
        if (request->contentLength() > 96 || request->params() != 1 ||
            !request->hasParam("command", true)) {
            ctx->sendBadRequest(request, "AUDIO_COMMAND_INVALID"); return;
        }
        const String command = request->getParam("command", true)->value();
        auto& audio = FastBee::AudioService::instance();
#if FASTBEE_ENABLE_SD_AUDIO
        if (command == "stop") {
            audio.stopSdPlayback();
        } else if (command == "sdplay") {
            if (!audio.requestSdPlayback()) {
                ctx->sendError(request, 409, "SD_AUDIO_NOT_ACCEPTED");
                return;
            }
        } else if (command != "status") {
            ctx->sendBadRequest(request, "AUDIO_COMMAND_INVALID");
            return;
        }
        JsonDocument data;
        data["enabled"] = FastBee::RuntimeFeatureManager::instance().shouldEnable("sdAudio");
        data["active"] = audio.sdPlaybackActive();
        data["state"] = audio.sdPlaybackState();
        data["accepted"] = command != "status";
#else
        bool accepted = true;
        if (command == "stop") {
            audio.stopAndRevoke();
        } else if (command != "status") {
            if (!audio.enabled()) { ctx->sendError(request, 409, "AUDIO_DISABLED"); return; }
            if (command == "tone") accepted = audio.requestTone();
            else if (command == "alert") accepted = audio.requestAlert();
            else if (command == "mute" || command == "unmute") audio.setMuted(command == "mute");
            else if (command.startsWith("volume=")) {
                uint32_t value;
                if (!HandlerUtils::parseUnsignedRangeParam(command.substring(7), 0, 100, value)) {
                    ctx->sendBadRequest(request, "AUDIO_VOLUME_INVALID"); return;
                }
                accepted = audio.setVolume(static_cast<uint8_t>(value));
            } else { ctx->sendBadRequest(request, "AUDIO_COMMAND_INVALID"); return; }
        }
        if (!accepted) { ctx->sendError(request, 409, "AUDIO_NOT_ACCEPTED"); return; }
        JsonDocument data;
        data["enabled"] = audio.enabled();
        data["volume"] = audio.volume();
        data["muted"] = audio.muted();
        data["state"] = audio.toneState();
        data["micPermitMs"] = audio.micPermitRemainingMs();
        if (const char* error = audio.error()) data["lastError"] = error;
#endif
        ctx->sendSuccess(request, data);
    });
#endif
#if FASTBEE_ENABLE_VOICE_CHAT
    // The browser transports only a public challenge. Proof and voice session
    // credentials never leave the device-to-server TLS connection.
    server->on("/api/features/voice", HTTP_POST, [this](AsyncWebServerRequest* request) {
        if (!ctx->requireAuth(request) || !ctx->requireSameOrigin(request) ||
            !ctx->requireDeveloperMode(request)) return;
        if (!request->hasHeader("Origin") || request->header("Origin").isEmpty()) {
            ctx->sendForbidden(request); return;
        }
        if (request->contentLength() > 128 || !request->hasParam("command", true)) {
            ctx->sendBadRequest(request, "VOICE_INVALID_COMMAND"); return;
        }
        const String command = request->getParam("command", true)->value();
        auto& audio = FastBee::AudioService::instance();
        auto& mgr = FastBee::RuntimeFeatureManager::instance();
        JsonDocument data;
        if (command == "draft" && request->params() == 1) {
            FastBee::VoiceLocalAction draft;
            uint32_t id = 0, remaining = 0;
            const bool active = mgr.shouldEnable("voiceChat") && mgr.shouldEnable("audio") && audio.enabled();
            if (active && audio.voiceDraft(draft, id, remaining)) {
                auto item = data["draft"].to<JsonObject>();
                item["id"] = id;
                item["above"] = draft.above;
                item["value"] = draft.value;
                item["enable"] = draft.enable;
                item["name"] = String(draft.name);
                item["remainingMs"] = remaining;
            } else {
                data["draft"] = nullptr;
                data["reason"] = !active ? "disabled" : !audio.voiceBindingStatus().bound ? "unbound" : "missing";
            }
            ctx->sendSuccess(request, data);
            return;
        }
        if ((command == "wakeHandsFree" && request->params() == 2 && request->hasParam("enabled", true)) ||
            (command == "wakeLearn" && request->params() == 2 && request->hasParam("word", true)) ||
            ((command == "status" || command == "forget" || command == "wakeClear") && request->params() == 1)) {
            if (command == "wakeHandsFree") {
                const String enabled = request->getParam("enabled", true)->value();
                if (enabled.length() != 1 || (enabled != "0" && enabled != "1")) {
                    ctx->sendBadRequest(request, "VOICE_INVALID_COMMAND"); return;
                }
                // A stale web toggle, queued request or retry must not grant
                // hands-free capture. Opt out remains available immediately.
                if (enabled == "1") {
                    ctx->sendError(request, 409, "请在触屏语音页按住确认键 2 秒开启免提"); return;
                }
                if (!audio.setWakeHandsFree(false)) {
                    ctx->sendError(request, 409, "WAKE_NOT_READY"); return;
                }
            }
            if (command == "wakeLearn") {
                const String word = request->getParam("word", true)->value();
                if (word.length() != strlen(word.c_str()) ||
                    !mgr.shouldEnable("voiceChat") || !mgr.shouldEnable("audio") ||
                    !audio.learnWakeWord(word.c_str())) {
                    ctx->sendError(request, 409, "WAKE_NOT_READY"); return;
                }
            }
            if (command == "wakeClear" && !audio.clearWakeWord()) {
                ctx->sendError(request, 500, "WAKE_CLEAR_FAILED"); return;
            }
            if (command == "forget" && !audio.forgetVoiceBinding()) {
                ctx->sendError(request, 500, "VOICE_FORGET_FAILED"); return;
            }
            const auto status = audio.voiceBindingStatus();
            data["bound"] = status.bound;
            data["pending"] = status.pending;
            data["failed"] = status.failed;
            const auto wake = audio.wakeStatus(true);
            auto info = data["wake"].to<JsonObject>();
            info["word"] = String(wake.word);
            info["state"] = wake.state;
            info["enabled"] = wake.enabled;
            info["handsFree"] = wake.handsFree;
            info["count"] = wake.count;
            info["remainingMs"] = wake.remainingMs;
            const auto stats = audio.voiceDiagnostics();
            auto speech = data["speech"].to<JsonObject>();
            speech["turns"] = stats.turns;
            speech["cloud"] = stats.cloud;
            speech["local"] = stats.local;
            speech["degraded"] = stats.degraded;
            speech["reason"] = stats.reason;
            speech["playback"] = stats.playback;
            speech["synthesisMs"] = stats.synthesisMs;
            speech["playbackMs"] = stats.playbackMs;
            speech["released"] = stats.released;
            ctx->sendSuccess(request, data);
            return;
        }
        if (command != "cancel" && (!mgr.shouldEnable("voiceChat") ||
            !mgr.shouldEnable("audio") || !audio.enabled())) {
            ctx->sendError(request, 409, "VOICE_DISABLED"); return;
        }
        const bool persistent = request->hasParam("persistent", true);
        if (persistent && (request->getParam("persistent", true)->value() != "true" ||
            (command != "prepare" && command != "open"))) {
            ctx->sendBadRequest(request, "VOICE_INVALID_COMMAND"); return;
        }
        const size_t fields = persistent ? 2 : 1;
        if (command == "prepare" && request->params() == fields) {
            char challenge[65]{};
            if (!audio.prepareVoice(challenge, persistent)) {
                ctx->sendError(request, 409, "VOICE_NOT_READY"); return;
            }
            data["challenge"] = String(challenge);
            data["origin"] = "https://" FASTBEE_VOICE_SERVER_HOST;
        } else if ((command == "open" || command == "cancel") && request->params() == fields + 1 &&
                   request->hasParam("challenge", true)) {
            const String challenge = request->getParam("challenge", true)->value();
            if (challenge.length() != 64 || strspn(challenge.c_str(), "0123456789abcdef") != 64) {
                ctx->sendBadRequest(request, "VOICE_INVALID_CHALLENGE"); return;
            }
            const bool ok = command == "open" ? audio.openVoice(challenge.c_str(), persistent) :
                                                audio.cancelVoice(challenge.c_str());
            if (!ok) { ctx->sendError(request, 409, "VOICE_NOT_ACCEPTED"); return; }
            data["accepted"] = true;
        } else { ctx->sendBadRequest(request, "VOICE_INVALID_COMMAND"); return; }
        ctx->sendSuccess(request, data);
    });
#endif
    server->on("/api/features/status", HTTP_GET,
               [this](AsyncWebServerRequest* request) { handleStatus(request); });

    server->on("/api/features/config", HTTP_POST,
               [this](AsyncWebServerRequest* request) { handleConfig(request); },
               nullptr,
               [this](AsyncWebServerRequest* request, uint8_t* data, size_t len,
                      size_t index, size_t total) {
                   accumulateBody(request, data, len, index, total);
               });

    server->on("/api/features/apply", HTTP_POST,
               [this](AsyncWebServerRequest* request) { handleApply(request); },
               nullptr,
               [this](AsyncWebServerRequest* request, uint8_t* data, size_t len,
                      size_t index, size_t total) {
                   accumulateBody(request, data, len, index, total);
               });

    server->on("/api/features/estimate", HTTP_POST,
               [this](AsyncWebServerRequest* request) { handleEstimate(request); },
               nullptr,
               [this](AsyncWebServerRequest* request, uint8_t* data, size_t len,
                      size_t index, size_t total) {
                   accumulateBody(request, data, len, index, total);
               });
}

void FeatureRouteHandler::accumulateBody(AsyncWebServerRequest* request, uint8_t* data,
                                         size_t len, size_t index, size_t total) {
    BodyBuffer* body = bodyOf(request);
    if (!body) {
        const size_t expected = request->contentLength();
        if (!expected || expected > kMaxBodyBytes) return;
        void* block = malloc(sizeof(BodyBuffer) + expected);
        if (!block) return;
        body = new (block) BodyBuffer{expected, 0};
        request->_tempObject = body;
    }
    // An invalid fragment poisons the whole request, even if another
    // first fragment or the missing bytes arrive later.
    if (!data || !len || !body->expected || total != body->expected ||
        index != body->used || index > total || len > total - index) {
        body->expected = 0;
        return;
    }
    memcpy(reinterpret_cast<uint8_t*>(body + 1) + index, data, len);
    body->used += len;
}

bool FeatureRouteHandler::parseBody(AsyncWebServerRequest* request, JsonDocument& doc) {
    const BodyBuffer* body = bodyOf(request);
    const size_t size = request->contentLength();
    if (size && size <= kMaxBodyBytes && !body) {
        ctx->sendError(request, 503, "Feature body unavailable");
        return false;
    }
    if (!body || !size || size != body->expected || body->used != size) {
        releaseBody(request);
        ctx->sendBadRequest(request, "Missing or incomplete JSON body");
        return false;
    }
    // Only the const ArduinoJson input overload copies strings into the
    // document. Release the wire buffer before storage or driver callbacks.
    const char* bytes = reinterpret_cast<const char*>(body + 1);
    DeserializationError err = deserializeJson(doc, bytes, size);
    releaseBody(request);
    if (err == DeserializationError::NoMemory || doc.overflowed()) {
        ctx->sendError(request, 503, "Feature JSON unavailable");
        return false;
    }
    if (err) {
        ctx->sendBadRequest(request, String("Invalid JSON: ") + err.c_str());
        return false;
    }
    return true;
}

FeatureRouteHandler::PersistResult FeatureRouteHandler::persistFeatureUpdate(
    const JsonDocument& doc) {
    auto& mgr = FastBee::RuntimeFeatureManager::instance();
    std::unique_lock<std::recursive_mutex> transaction(FastBee::ConfigTransaction::mutex());
#if FASTBEE_ENABLE_CAMERA
    const auto camera = doc["features"]["camera"];
    if (!camera.isUnbound() && !camera["enabled"].is<bool>()) return PersistResult::NO_VALID_ENTRIES;
    const auto* slot = camera.isUnbound() ? nullptr : FastBee::Camera::compiledSlot();
    const bool cameraEnabled = camera["enabled"].as<bool>();
    // Block new work before storage I/O. A failed disable remains in force
    // until an explicit save. A tentative enable must survive both writes.
    if (slot && (!cameraEnabled || !mgr.isUserEnabled("camera")))
        slot->owner->holdForDisable(!cameraEnabled);
#endif
    const bool previousMDNS = mgr.isUserEnabled("mdns");
#if FASTBEE_ENABLE_SCREEN_UI
    const bool previousScreenPanel = mgr.isUserEnabled("screenPanel");
#endif
    FastBee::RuntimeFeatureManager::UserConfigSnapshot pending;
    bool configuredMDNS = previousMDNS;
    const auto updateResult = mgr.savePendingUpdate(doc, pending, &configuredMDNS);
    if (updateResult == FastBee::RuntimeFeatureManager::ConfigUpdateResult::NO_VALID_ENTRIES) {
        return PersistResult::NO_VALID_ENTRIES;
    }
    if (updateResult == FastBee::RuntimeFeatureManager::ConfigUpdateResult::SAVE_FAILED) {
        return PersistResult::FEATURE_SAVE_FAILED;
    }

    bool mirrorChanged = false;
    auto applyRuntimeSideEffects = [&]() {
#if FASTBEE_ENABLE_CAMERA
        if (slot) slot->owner->featureSaved(cameraEnabled);
#endif
        transaction.unlock();
        if (mirrorChanged) ctx->networkManager->applyMDNSConfig();
        // Apply only after both persistent configuration writes succeed.
        // The registry changes immediately, so the logger must follow it even
        // when screenPanel did not change. shouldEnable retains memory guards.
        LOGGER.enableLogViewer(mgr.shouldEnable("logViewer"));
        LOGGER.enableFileLogging(mgr.shouldEnable("fileLogging"));
#if FASTBEE_ENABLE_AUDIO
        FastBee::AudioService::instance().configure(mgr.isUserEnabled("audio"));
#if FASTBEE_ENABLE_VOICE_CHAT
        FastBee::AudioService::instance().configureVoice(mgr.shouldEnable("voiceChat"));
#endif
#endif
#if FASTBEE_ENABLE_RULE_SCRIPT
        auto& scripts = RuleScriptManager::getInstance();
        if (mgr.shouldEnable("ruleScript")) {
            // Failure retains persisted intent; a later explicit apply retries.
            scripts.initialize();
        } else {
            scripts.stop();
        }
#endif
#if FASTBEE_ENABLE_SCREEN_UI
        const bool screenPanelEnabled = mgr.isUserEnabled("screenPanel");
        if (screenPanelEnabled == previousScreenPanel) return;

        String screenError;
        auto& runtime = FastBee::Screen::ScreenRuntime::instance();
        if (screenPanelEnabled) {
            const bool started = runtime.start(screenError);
            ScreenPanelManager::instance().reportApplication(
                started, false, screenError);
        } else {
            const bool stopped = runtime.stop(&screenError);
            ScreenPanelManager::instance().reportApplication(
                false, false, stopped ? String() : screenError);
        }
#endif
    };

    const bool mirrored = ctx && ctx->networkManager
        ? ctx->networkManager->saveMDNSMirror(configuredMDNS, mirrorChanged)
        : configuredMDNS == previousMDNS;
    if (mirrored) {
        if (!mgr.restoreUserConfig(pending)) {
            mgr.loadConfig();
            return PersistResult::FEATURE_SAVE_FAILED;
        }
        applyRuntimeSideEffects();
        return PersistResult::SAVED;
    }

    // Live admission never changed. Restore that snapshot on disk and re-read
    // the surviving generation only if the rollback write also failed.
    if (!mgr.saveCurrentConfig()) {
        LOGGER.error("[FeatureCfg] Failed to roll back after mDNS mirror save failure");
        mgr.loadConfig();
    }
    return PersistResult::MDNS_MIRROR_FAILED;
}

void FeatureRouteHandler::handleStatus(AsyncWebServerRequest* request) {
    if (!ctx->requireAuth(request)) return;

    // Capture once and preflight every bounded fragment before sending headers.
    // A full list of serialized Strings used ~13 KB of scarce internal DRAM.
    auto* response = new (std::nothrow) FastBee::FeatureStatusResponse(
        FastBee::RuntimeFeatureManager::instance());
    if (!response || !response->_sourceValid()) {
        delete response;
        HandlerUtils::sendJsonError(request, 503,
                                    "Feature status temporarily unavailable (snapshot allocation failed)", 5);
        return;
    }
    response->addHeader("Connection", "close");
    request->send(response);
}

void FeatureRouteHandler::handleConfig(AsyncWebServerRequest* request) {
    handleUpdate(request, false);
}

void FeatureRouteHandler::handleApply(AsyncWebServerRequest* request) {
    handleUpdate(request, true);
}

void FeatureRouteHandler::handleUpdate(AsyncWebServerRequest* request, bool reboot) {
    if (!ctx->requireAuth(request)) {
        releaseBody(request);
        return;
    }

    JsonDocument doc;
    if (!parseBody(request, doc)) return;

#if FASTBEE_ENABLE_CAMERA
    if (!doc["features"]["camera"].isUnbound() &&
        (!ctx->requireSameOrigin(request) || !ctx->requireDeveloperMode(request))) return;
#endif
#if FASTBEE_ENABLE_WIFI_CSI
    if (!doc["features"]["wifiCsi"].isUnbound() && !ctx->requireSameOrigin(request)) return;
#elif FASTBEE_ENABLE_ESP_NOW
    if (!doc["features"]["espNow"].isUnbound() && !ctx->requireSameOrigin(request)) return;
#endif
    const PersistResult result = persistFeatureUpdate(doc);
#if FASTBEE_ENABLE_CAMERA
    const auto* stopping = doc["features"]["camera"]["enabled"].is<bool>() &&
                           !doc["features"]["camera"]["enabled"].as<bool>()
        ? FastBee::Camera::compiledSlot() : nullptr;
#endif
    const char* errorMessage = nullptr;
    if (result == PersistResult::NO_VALID_ENTRIES) {
        errorMessage = "No valid feature entries";
    } else if (result == PersistResult::FEATURE_SAVE_FAILED) {
        errorMessage = "Failed to save feature config";
    } else if (result == PersistResult::MDNS_MIRROR_FAILED) {
        errorMessage = "Failed to synchronize mDNS compatibility config";
    }
    if (errorMessage) {
#if FASTBEE_ENABLE_CAMERA
        if (stopping) errorMessage = "CAMERA_DISABLE_NOT_SAVED";
#endif
        ctx->sendError(request, result == PersistResult::NO_VALID_ENTRIES ? 400 : 500,
                       errorMessage);
        return;
    }

    // Both endpoints use the same persistence and response path. Reuse the
    // parsed document after committing, without retaining request fields or
    // allocating a second JSON document on memory-constrained targets.
    doc.clear();
    doc["success"] = true;
    JsonObject data = doc["data"].to<JsonObject>();
    if (reboot) {
        data["rebootIn"] = 3;
    } else {
        // Report all pending owners, including an earlier save in this boot.
        // No pending restart is not a claim that an instance was released.
        bool restart = FastBee::RuntimeFeatureManager::instance().hasPendingRestart();
#if FASTBEE_ENABLE_CAMERA
        if (stopping) {
            restart = restart || stopping->owner->releaseStuck();
            data["camera"]["requested"] = false;
            data["camera"]["cleanupPending"] = !stopping->owner->disableComplete();
        }
#endif
        doc["message"] = restart ? "Feature config saved (reboot required to apply)" : "Feature config saved";
        data["requiresRestart"] = restart;
    }
    appendFileLoggingApplyState(data);
#if FASTBEE_ENABLE_RULE_SCRIPT
    appendRuleScriptApplyState(data);
#endif
    HandlerUtils::sendJsonStream(request, doc);

    // HTTP 响应已发送，调度 3 秒后重启使配置生效
    if (reboot) {
        SystemRebooter::scheduleReboot("Feature config applied", 3000,
                                       RestartReason::USER_COMMAND);
    }
}

void FeatureRouteHandler::handleEstimate(AsyncWebServerRequest* request) {
    if (!ctx->requireAuth(request)) {
        releaseBody(request);
        return;
    }

    JsonDocument doc;
    if (!parseBody(request, doc)) return;

    uint32_t flashKB = 0;
    uint32_t ramB = 0;
    FastBee::RuntimeFeatureManager::instance().estimateFromJson(doc, flashKB, ramB);

    auto respDoc = FastBee::makeJsonDocument();
    respDoc["success"] = true;
    respDoc["data"]["flashKB"] = flashKB;
    respDoc["data"]["ramB"] = ramB;
    HandlerUtils::sendJsonStream(request, respDoc);
}
