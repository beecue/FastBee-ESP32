#pragma once

#ifdef ESP_PLATFORM
#include <esp_random.h>
#include <mbedtls/md.h>
#include <string_view>

namespace FastBee::Camera::Gb {

// Call only after the network owner has enabled a hardware entropy source.
struct EspDigestCrypto {
    bool random(unsigned char* dest, size_t length) const {
        esp_fill_random(dest, length);
        return true;
    }
    bool hash(bool sha256, std::string_view text, unsigned char (&out)[32]) const {
        const auto* md = mbedtls_md_info_from_type(sha256 ? MBEDTLS_MD_SHA256 : MBEDTLS_MD_MD5);
        return md && mbedtls_md(md, reinterpret_cast<const unsigned char*>(text.data()),
                                text.size(), out) == 0;
    }
};

}  // namespace FastBee::Camera::Gb
#endif
