// FastBee T03. No Arduino autostart, NVS, filesystem, hosted C6 or user peripheral startup.
#include "camera/boards/Jc1060P470C.h"
#include "core/MemoryBudget.h"
#include "esp_app_desc.h"
#include "esp_chip_info.h"
#include "esp_flash.h"
#include "esp_partition.h"
#include "esp_psram.h"
#include "esp_system.h"
#include "esp_timer.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "spi_flash_mmap.h"

#include <cstdio>
#include <cstring>

namespace {
using Board = FastBee::Camera::Boards::Jc1060P470C;
using Budget = FastBee::MemoryBudget;

static_assert(CONFIG_ESP32P4_REV_MIN_FULL == 301 && CONFIG_ESP32P4_REV_MAX_FULL == 399);
static_assert(CONFIG_PARTITION_TABLE_OFFSET == 0x10000 && CONFIG_PARTITION_TABLE_MD5);
static_assert(CONFIG_ESP_CONSOLE_USB_SERIAL_JTAG);
#if CONFIG_ESP_COREDUMP_ENABLE_TO_FLASH
#error "JC T03 does not store crash dumps"
#endif
static_assert(CONFIG_SPIRAM_MODE_HEX && CONFIG_SPIRAM_BOOT_INIT && CONFIG_SPIRAM_MEMTEST);
static_assert(!FASTBEE_ENABLE_AUDIO && !FASTBEE_JC_P4_DISPLAY && !FASTBEE_ENABLE_SCREEN_PANEL);

struct Region {
    const char* label;
    esp_partition_type_t type;
    esp_partition_subtype_t subtype;
    uint32_t start;
    uint32_t size;
};
constexpr Region factory{"factory", ESP_PARTITION_TYPE_APP, ESP_PARTITION_SUBTYPE_APP_FACTORY,
                         0x20000, 0x700000};
constexpr Region layout[] = {
    {"nvs", ESP_PARTITION_TYPE_DATA, ESP_PARTITION_SUBTYPE_DATA_NVS, 0x11000, 0x6000},
    {"phy_init", ESP_PARTITION_TYPE_DATA, ESP_PARTITION_SUBTYPE_DATA_PHY, 0x17000, 0x1000},
    factory,
    {"storage", ESP_PARTITION_TYPE_DATA, ESP_PARTITION_SUBTYPE_DATA_SPIFFS, 0x720000, 0x800000},
};

bool matchesLayout() {
    auto it = esp_partition_find(ESP_PARTITION_TYPE_ANY, ESP_PARTITION_SUBTYPE_ANY, nullptr);
    for (const auto& region : layout) {
        if (!it) return false;
        const auto* part = esp_partition_get(it);
        if (!part || part->type != region.type || part->subtype != region.subtype ||
            part->address != region.start || part->size != region.size || part->encrypted ||
            part->readonly || std::strcmp(part->label, region.label) != 0) {
            esp_partition_iterator_release(it);
            return false;
        }
        it = esp_partition_next(it);
    }
    if (!it) return true;
    esp_partition_iterator_release(it);
    return false;
}

bool pinsReserved(const FastBee::BoardProfile& profile) {
    if (profile.id != FastBee::BoardProfileId::JC1060P470C ||
        std::strcmp(profile.key, Board::profile.key) != 0 || profile.pinCount != CHIP_MAX_GPIO + 1)
        return false;
    for (uint8_t pin = 0; pin <= CHIP_MAX_GPIO; ++pin) {
        const auto* row = FastBee::findBoardPin(profile, pin);
        if (!row || row->policy != FastBee::PinPolicy::HARD_FORBIDDEN ||
            row->capabilities != FastBee::PIN_CAP_NONE) return false;
    }
    return true;
}

const char* checkStartup(const FastBee::BoardProfile& profile) {
    esp_chip_info_t chip{};
    esp_chip_info(&chip);
    if (chip.model != CHIP_ESP32P4 || chip.revision != 302) return "chip-revision";
    uint32_t size = 0;
    if (esp_flash_get_physical_size(nullptr, &size) != ESP_OK || size != (16U << 20))
        return "flash";
    if (!esp_psram_is_initialized() || esp_psram_get_size() != (32U << 20)) return "psram";
    if (!pinsReserved(profile)) return "pin-policy";
    if (!matchesLayout()) return "partitions";
    // The app descriptor is the first segment's payload, after 24 + 8 header bytes.
    if (spi_flash_cache2phys(esp_app_get_description()) != factory.start + 32) return "app-offset";
    return nullptr;
}
}  // namespace

extern "C" void app_main() {
    const auto& profile = FastBee::getCompiledBoardProfile();
    if (const char* reason = checkStartup(profile)) {
        std::printf("FastBee T03 HOLD %s\n", reason);
        return;  // IDF deletes the main task. Never attempt repair, reformat or restart.
    }
    std::printf("FastBee T03 %s UNVERIFIED rev=302 factory=0x20000 F16R32 reset=%d\n",
                profile.key, static_cast<int>(esp_reset_reason()));
    for (;;) {
        const auto free8 = Budget::dram8Free();
        const auto largest = Budget::dram8Largest();
        const auto fragmentation = free8 && largest <= free8
            ? static_cast<uint8_t>(100U - 100U * largest / free8) : 0;
        const auto pressure = Budget::guardLevelForDram(free8, largest, fragmentation, false);
        std::printf("T03 uptime_s=%lld dram8=%lu largest=%lu pressure=%u stack_min=%u\n",
                    static_cast<long long>(esp_timer_get_time() / 1000000),
                    static_cast<unsigned long>(free8), static_cast<unsigned long>(largest),
                    static_cast<unsigned>(pressure), static_cast<unsigned>(uxTaskGetStackHighWaterMark(nullptr)));
        vTaskDelay(pdMS_TO_TICKS(10000));
    }
}
