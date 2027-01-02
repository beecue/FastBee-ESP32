#pragma once

#include "ChannelConfig.h"
#include <cstdio>

namespace FastBee::Camera {

// One private record. Never pass the storage document to an HTTP response,
// a migration bundle or telemetry. The public view has no credential field.
struct ChannelSettings {
    static constexpr size_t MaxBytes = 2048;
    ChannelConfig config;
    uint32_t revision = 0;
    char password[129]{};

    ~ChannelSettings() {
        volatile char* p = password;
        for (size_t i = 0; i < sizeof(password); ++i) p[i] = 0;
    }

    bool publicView(JsonDocument& result) const {
        result.clear();
        char version[11];
        std::snprintf(version, sizeof(version), "%lu", static_cast<unsigned long>(revision));
        return result["revision"].set(version) && result["passwordConfigured"].set(password[0] != 0) &&
               config.encode(result["config"].to<JsonObject>()) && !result.overflowed();
    }

    bool store(JsonDocument& doc) const {
        doc.clear();
        // Keep the revision after an explicit unlink. Erasing the key would
        // let a previously issued revision "0" create a new binding.
        if (!config.peripheralId[0]) {
            return revision && !password[0] && !config.video && !config.person &&
                   doc["schema"].set(1) && doc["revision"].set(revision) &&
                   doc["unlinked"].set(true) && !doc.overflowed();
        }
        return revision && doc["schema"].set(1) && doc["revision"].set(revision) &&
               doc["password"].set(JsonString(password, std::strlen(password), false)) && config.encode(doc["config"].to<JsonObject>()) &&
               !doc.overflowed() && measureJson(doc) <= MaxBytes;
    }

    bool restore(JsonObjectConst doc) {
        if (doc.size() == 3 && doc["schema"].is<uint8_t>() && doc["schema"] == 1 &&
            doc["unlinked"].is<bool>() && doc["unlinked"].as<bool>() &&
            doc["revision"].is<uint32_t>() && doc["revision"].as<uint32_t>()) {
            config = {};
            std::memset(password, 0, sizeof(password));
            revision = doc["revision"].as<uint32_t>();
            return true;
        }
        return doc.size() == 4 && doc["schema"].is<uint8_t>() && doc["schema"] == 1 &&
            ChannelConfig::readField(doc["revision"], revision) && revision &&
            ChannelConfig::readField(doc["password"], password) &&
            !config.decode(doc["config"], true) && (!config.video || password[0]);
    }

    // Read back an existing dual-mode record losslessly, even after moving to
    // a board without measured concurrency. Check it at save and activation.
    const char* modeError(bool concurrent) const {
        return config.video && config.person && !concurrent ? "CAMERA_CONCURRENCY_UNAVAILABLE" : nullptr;
    }

    // This object is an uncommitted draft with no live references.
    const char* prepare(const ChannelSettings& old, JsonObjectConst request, bool supportsPerson,
                        bool concurrent = false) {
        char expected[11];
        std::snprintf(expected, sizeof(expected), "%lu", static_cast<unsigned long>(old.revision));
        const auto supplied = request["revision"].as<JsonString>();
        if (old.revision == UINT32_MAX || !supplied.c_str() ||
            std::string_view(supplied.c_str(), supplied.size()) != expected) return "revision";
        if (request["unlink"].is<bool>()) {
            if (request.size() != 2 || !request["unlink"].as<bool>() ||
                !old.config.peripheralId[0]) return "unlink";
            config = {};
            std::memset(password, 0, sizeof(password));
            revision = old.revision + 1;
            return nullptr;
        }
        const bool replace = request["password"].is<const char*>();
        const bool clear = request["clearPassword"].is<bool>();
        if (request.size() != size_t(2 + replace + clear)) return "schema";
        if (const auto* field = config.decode(request["config"], supportsPerson)) return field;
        if (const auto* issue = modeError(concurrent)) return issue;
        if (replace && !ChannelConfig::readField(request["password"], password)) return "password";
        if (clear && request["clearPassword"].as<bool>()) {
            if (*password || config.video) return "clearPassword";
        } else if (!*password && *old.password) {
            // Never forward the saved password to a changed authority.
            if (!config.sameAccount(old.config)) return "password";
            std::memcpy(password, old.password, sizeof(password));
        }
        if (config.video && !*password) return "password";
        revision = old.revision + 1;
        return nullptr;
    }
};

}  // namespace FastBee::Camera
