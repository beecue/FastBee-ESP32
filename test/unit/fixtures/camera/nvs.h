#pragma once
#include <cstring>
#include <string>

using nvs_handle_t = unsigned;
enum { ESP_OK, ESP_ERR_NVS_NOT_FOUND, NVS_READONLY, NVS_READWRITE, ERROR_IO };
namespace FakeNvs {
inline bool failSet, failCommit, corrupt;
inline bool absent, failOpen, failRead, failErase, retainAfterErase;
inline std::string value;
}
inline int nvs_open(const char* name, int mode, unsigned* h) {
    if (FakeNvs::failOpen || std::strcmp(name, "fb_camera")) return ERROR_IO;
    if (FakeNvs::absent) return mode == NVS_READONLY ? ESP_ERR_NVS_NOT_FOUND : ERROR_IO;
    *h = 1;
    return ESP_OK;
}
inline void nvs_close(unsigned) {}
inline int nvs_erase_key(unsigned, const char* key) {
    if (FakeNvs::failErase || std::strcmp(key, "channel")) return ERROR_IO;
    if (FakeNvs::value.empty()) return ESP_ERR_NVS_NOT_FOUND;
    if (!FakeNvs::retainAfterErase) FakeNvs::value.clear();
    return ESP_OK;
}
inline int nvs_get_blob(unsigned, const char* key, void* dest, size_t* n) {
    if (FakeNvs::failRead || std::strcmp(key, "channel")) return ERROR_IO;
    if (FakeNvs::value.empty()) return ESP_ERR_NVS_NOT_FOUND;
    if (!dest) { *n = FakeNvs::value.size(); return ESP_OK; }
    if (FakeNvs::value.size() > *n) return ERROR_IO;
    *n = FakeNvs::value.size();
    std::memcpy(dest, FakeNvs::value.data(), *n);
    if (FakeNvs::corrupt) static_cast<char*>(dest)[0] = 0;
    return ESP_OK;
}
inline int nvs_set_blob(unsigned, const char*, const void* s, size_t n) {
    if (FakeNvs::failSet) return ERROR_IO;
    FakeNvs::value.assign(static_cast<const char*>(s), n);
    return ESP_OK;
}
inline int nvs_commit(unsigned) { return FakeNvs::failCommit ? ERROR_IO : ESP_OK; }
