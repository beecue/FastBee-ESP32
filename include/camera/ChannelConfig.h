#pragma once

#include <ArduinoJson.h>
#include "gb/Registrar.h"
#include "gb/PlayDialog.h"
#include <cstring>
#include <cstdio>

namespace FastBee::Camera {

// No secrets or local network state in the exported channel. Keep the object
// alive and immutable until the endpoint has drained (its views borrow it).
struct ChannelConfig {
    char peripheralId[65]{}, name[97]{}, device[21]{}, channel[21]{}, server[21]{};
    char domain[64]{}, realm[65]{}, sipIp[16]{}, mediaIp[16]{}, algorithm[7]{"sha256"};
    uint16_t serverPort = 5060, sipPort = 5060, rtpPort = 30000;
    uint16_t firstMediaPort = 0, lastMediaPort = 0;
    uint32_t lease = 3600, heartbeat = 60, hours = 24, threshold = 1;
    bool video = false, person = false;

    template<size_t N>
    static bool readField(JsonVariantConst src, char (&dest)[N]) {
        if (!src.is<const char*>()) return false;
        auto text = src.as<JsonString>();
        if (text.size() >= N || std::strlen(text.c_str()) != text.size()) return false;
        std::memcpy(dest, text.c_str(), text.size() + 1);
        return true;
    }

    template<class T>
    static bool readField(JsonVariantConst src, T& dest) {
        if (!src.is<T>()) return false;
        dest = src.as<T>();
        return true;
    }

    // A single whitelist for both directions. Reject future schemas rather
    // than silently deleting fields during an edit or import.
#define FASTBEE_CHANNEL_FIELDS(X) \
    X(peripheralId) X(name) X(device) X(channel) X(server) X(domain) X(realm) X(sipIp) X(mediaIp) \
    X(algorithm) X(serverPort) X(sipPort) X(rtpPort) X(firstMediaPort) X(lastMediaPort) \
    X(lease) X(heartbeat) X(hours) X(threshold) X(video) X(person)

    template<size_t N>
    static bool writeField(JsonObject obj, const char* key, const char (&value)[N]) {
        // The HTTP result outlives the temporary draft. Never let ArduinoJson
        // select its zero-copy literal adapter for a const member array.
        return obj[key].set(JsonString(value, std::strlen(value), false));
    }

    template<class T>
    static bool writeField(JsonObject obj, const char* key, const T& value) {
        return obj[key].set(value);
    }

    bool encode(JsonObject obj) const {
#define PUT_FIELD(key) if (!writeField(obj, #key, key)) return false;
        FASTBEE_CHANNEL_FIELDS(PUT_FIELD)
#undef PUT_FIELD
        return true;
    }

    // Decode only into a draft. Persist and verify before exchanging owners.
    const char* decode(JsonObjectConst obj, bool supportsPerson) {
        if (obj.size() != 21) return "schema";
#define READ_FIELD(key) if (!readField(obj[#key], key)) return #key;
        FASTBEE_CHANNEL_FIELDS(READ_FIELD)
#undef READ_FIELD
        return validate(supportsPerson);
    }
#undef FASTBEE_CHANNEL_FIELDS

#if FASTBEE_JC_V3_GB
    static bool trustedAddress(const char* value) {
        if (!Gb::PlayOffer::ipv4(value)) return false;
        unsigned a, b;
        return std::sscanf(value, "%u.%u.", &a, &b) == 2 &&
               (a == 10 || (a == 172 && b >= 16 && b <= 31) || (a == 192 && b == 168));
    }
#endif

    const char* validate(bool supportsPerson) const {
        using namespace Gb;
        if (!*peripheralId || !Messages::validName(peripheralId)) return "peripheralId";
        if (!Messages::validName(name)) return "name";
        if (person && !supportsPerson) return "person";
        if (!hours) return "hours";
        if (!threshold) return "threshold";
#if FASTBEE_JC_V3_GB
        if (!strcmp(algorithm, "java")) {
            if (!Messages::validJavaName(name)) return "name";
            if (video && (strlen(domain) != 10 || strspn(domain, "0123456789") != 10)) return "domain";
            if (video && strcmp(domain, realm)) return "realm";
        } else
#endif
        if (strcmp(algorithm, "sha256") && strcmp(algorithm, "md5") && strcmp(algorithm, "legacy"))
            return "algorithm";
        if (!video) return nullptr; // Event-only or unarmed. No SIP connection.
        if (!PlayOffer::channelId(device)) return "device";
        if (!PlayOffer::channelId(channel)) return "channel";
        if (!PlayOffer::channelId(server)) return "server";
        if (!*domain || std::string_view(domain).find_first_not_of(
            "0123456789abcdefghijklmnopqrstuvwxyzABCDEFGHIJKLMNOPQRSTUVWXYZ.-") != std::string_view::npos)
            return "domain";
        if (!*realm) return "realm";
        for (const char* c = realm; *c; ++c)
            if (*c < 32 || *c > 126 || *c == '"' || *c == '\\' || *c == ':') return "realm";
        if (!PlayOffer::ipv4(sipIp)) return "sipIp";
        if (!PlayOffer::ipv4(mediaIp)) return "mediaIp";
#if FASTBEE_JC_V3_GB
        if (!trustedAddress(sipIp)) return "sipIp";
        if (!trustedAddress(mediaIp)) return "mediaIp";
#endif
        if (!serverPort) return "serverPort";
        if (!sipPort) return "sipPort";
        if (!rtpPort || sipPort == rtpPort) return "rtpPort";
        if (!firstMediaPort) return "firstMediaPort";
        if (lastMediaPort < firstMediaPort) return "lastMediaPort";
        if (lease < 60 || lease > 86400) return "lease";
        Registration registration;
        return registration.configure(lease, heartbeat) ? nullptr : "heartbeat";
    }

    bool sameAccount(const ChannelConfig& old) const {
        return !strcmp(peripheralId, old.peripheralId) && !strcmp(server, old.server) &&
            !strcmp(device, old.device) && !strcmp(domain, old.domain) && !strcmp(realm, old.realm) &&
            !strcmp(sipIp, old.sipIp) && serverPort == old.serverPort && !strcmp(algorithm, old.algorithm);
    }

    template<class Profile>
    bool profile(std::string_view localIp, uint64_t generation, Profile& out) const {
        using Mode = Gb::Digest::Mode;
        if (!video || validate(true) || !generation || !Gb::PlayOffer::ipv4(localIp)) return false;
        const Mode mode = !strcmp(algorithm, "sha256") ? Mode::Sha256 :
                          !strcmp(algorithm, "md5") ? Mode::Md5Auth : Mode::LegacyMd5;
        out = {{channel, server, localIp, mediaIp, sipPort, rtpPort, firstMediaPort, lastMediaPort, generation},
               device, domain, name, sipIp, serverPort, {realm, mode}};
#if FASTBEE_JC_V3_GB
        out.javaUdp = !strcmp(algorithm, "java");
#endif
        return true;
    }
};

}  // namespace FastBee::Camera
