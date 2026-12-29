#pragma once

#include "PlayOffer.h"

namespace FastBee::Camera::Gb {

// UTF-8, one IPC. The SIP layer must authenticate the peer and verify the
// Content-Type and Content-Length before passing the exact body here.
class Messages {
public:
    static constexpr size_t MaxBody = 1536;

    struct Channel {
        std::string_view device;
        std::string_view id;
        std::string_view name;
        bool online;
    };

    std::string_view heartbeat(std::string_view device, std::string_view sn) {
        used_ = 0;
        if (!PlayOffer::channelId(device) || !serial(sn)) return {};
        append(Declaration);
        append("<Notify><CmdType>Keepalive</CmdType><SN>");
        append(sn);
        append("</SN><DeviceID>");
        append(device);
        append("</DeviceID><Status>OK</Status></Notify>");
        return body();
    }

    // Deliberately limited to the plain three-field query form. Reject
    // duplicate tags, nested markup, entities, trailing documents and DTDs.
    std::string_view respond(std::string_view query, const Channel& channel) {
        used_ = 0;
        if (query.empty() || query.size() > MaxBody || !PlayOffer::channelId(channel.device)) return {};
        trim(query);
        if (query.substr(0, 5) == "<?xml") {
            const auto end = query.find("?>");
            if (end == query.npos || end > 96 || query.substr(1, end).find_first_of("<>") != query.npos)
                return {};
            query.remove_prefix(end + 2);
        }
        if (!consume(query, "<Query>")) return {};
        std::string_view cmd, sn, device;
        for (unsigned i = 0; i < 3; ++i) {
            if (field(query, "<CmdType>", "</CmdType>", cmd)) continue;
            if (field(query, "<SN>", "</SN>", sn)) continue;
            if (field(query, "<DeviceID>", "</DeviceID>", device)) continue;
            return {};
        }
        if (!consume(query, "</Query>") || !query.empty() || device != channel.device ||
            !serial(sn) || (cmd != "Catalog" && cmd != "DeviceInfo" && cmd != "DeviceStatus"))
            return {};
        append(Declaration);
        append("<Response><CmdType>");
        append(cmd);
        append("</CmdType><SN>");
        append(sn);
        append("</SN><DeviceID>");
        append(device);
        append("</DeviceID>");
        if (cmd == "Catalog") {
            if (!PlayOffer::channelId(channel.id) || !validName(channel.name)) return {};
            append("<SumNum>1</SumNum><DeviceList Num=\"1\"><Item><DeviceID>");
            append(channel.id);
            append("</DeviceID><Name>");
            for (char c : channel.name) {
                switch (c) {
                    case '&': append("&amp;"); break;
                    case '<': append("&lt;"); break;
                    case '>': append("&gt;"); break;
                    case '"': append("&quot;"); break;
                    case '\'': append("&apos;"); break;
                    default: append({&c, 1}); break;
                }
            }
            append("</Name><Parental>0</Parental><ParentID>");
            append(device);
            append("</ParentID><SafetyWay>0</SafetyWay><RegisterWay>1</RegisterWay><Status>");
            append(channel.online ? "ON" : "OFF");
            append("</Status></Item></DeviceList>");
        } else if (cmd == "DeviceInfo") {
            append("<Result>OK</Result><DeviceType>IPC</DeviceType><Channel>1</Channel>");
        } else {
            append("<Result>OK</Result><Online>ONLINE</Online><Status>");
            append(channel.online ? "OK" : "ERROR");
            append("</Status>");
        }
        append("</Response>");
        return body();
    }

private:
    static constexpr std::string_view Declaration = "<?xml version=\"1.0\" encoding=\"UTF-8\"?>\r\n";
    static bool serial(std::string_view sn) {
        return !sn.empty() && sn.size() <= 10 && sn.find_first_not_of("0123456789") == sn.npos;
    }
    static void trim(std::string_view& text) {
        auto pos = text.find_first_not_of(" \t\r\n");
        text.remove_prefix(pos == text.npos ? text.size() : pos);
    }
    static bool consume(std::string_view& text, std::string_view token) {
        trim(text);
        if (text.substr(0, token.size()) != token) return false;
        text.remove_prefix(token.size());
        trim(text);
        return true;
    }
    static bool field(std::string_view& text, std::string_view open, std::string_view close,
                      std::string_view& value) {
        if (!value.empty() || !consume(text, open)) return false;
        const auto end = text.find('<');
        if (end == text.npos || !end) return false;
        value = text.substr(0, end);
        text.remove_prefix(end);
        return consume(text, close);
    }
public:
    static bool validName(std::string_view name) {
        if (name.empty() || name.size() > 96) return false;
        for (size_t i = 0; i < name.size();) {
            const unsigned char a = name[i++];
            if (a < 32) return false;
            if (a < 128) continue;
            if (a < 0xc2 || a > 0xf4) return false;
            const unsigned n = a < 0xe0 ? 1 : a < 0xf0 ? 2 : 3;
            if (name.size() - i < n) return false;
            const unsigned char b = name[i];
            if ((a == 0xe0 && b < 0xa0) || (a == 0xed && b >= 0xa0) ||
                (a == 0xf0 && b < 0x90) || (a == 0xf4 && b >= 0x90) ||
                (a == 0xef && b == 0xbf && static_cast<unsigned char>(name[i + 1]) >= 0xbe))
                return false;
            for (unsigned j = 0; j < n; ++j)
                if ((static_cast<unsigned char>(name[i++]) & 0xc0) != 0x80) return false;
        }
        return true;
    }
private:
    void append(std::string_view part) {
        if (used_ > MaxBody || part.size() > MaxBody - used_) {
            used_ = MaxBody + 1;
            return;
        }
        part.copy(buffer_ + used_, part.size());
        used_ += part.size();
    }
    std::string_view body() const {
        return used_ > MaxBody ? std::string_view{} : std::string_view(buffer_, used_);
    }
    size_t used_ = 0;
    char buffer_[MaxBody]{};
};

}  // namespace FastBee::Camera::Gb
