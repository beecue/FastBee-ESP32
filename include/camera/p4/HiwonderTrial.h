#pragma once

#include "core/ChipConfig.h"

#if !FASTBEE_HIWONDER_CAMERA_TRIAL || !FASTBEE_BOARD_HIWONDER_P4C5_CAM || !CHIP_IS_ESP32P4
#error "The integrated camera trial is limited to the Hiwonder P4+C5 module"
#endif

#include "camera/boards/HiwonderP4C5Cam.h"
#include "camera/p4/CameraPlatform.h"
#include <bootloader_random.h>
#include <esp_chip_info.h>
#include <esp_flash.h>
#include <esp_private/adc_share_hw_ctrl.h>
#include <esp_psram.h>
#include <new>

namespace FastBee::Camera::P4::HiwonderTrial {

using Board = Boards::HiwonderP4C5Cam;
using Port = CameraPlatform<Board>;
static_assert(CONFIG_ESPTOOLPY_FLASHMODE_DIO && CONFIG_ESPTOOLPY_FLASHFREQ_40M &&
              CONFIG_SPIRAM_MODE_HEX && CONFIG_SPIRAM_SPEED == 200);
static_assert(CONFIG_ESP_HOSTED_CP_TARGET_ESP32C5 && CONFIG_ESP_HOSTED_SDIO_SLOT == Board::sdioSlot &&
              CONFIG_ESP_HOSTED_SDIO_BUS_WIDTH == 4 && CONFIG_ESP_HOSTED_SDIO_GPIO_RESET_SLAVE == Board::slaveReset &&
              CONFIG_ESP_HOSTED_SDIO_PIN_CMD == Board::cmd && CONFIG_ESP_HOSTED_SDIO_PIN_CLK == Board::clk &&
              CONFIG_ESP_HOSTED_SDIO_PIN_D0 == Board::data[0] && CONFIG_ESP_HOSTED_SDIO_PIN_D1 == Board::data[1] &&
              CONFIG_ESP_HOSTED_SDIO_PIN_D2 == Board::data[2] && CONFIG_ESP_HOSTED_SDIO_PIN_D3 == Board::data[3]);
static_assert(CONFIG_CAMERA_GC2145_AUTO_DETECT_MIPI_INTERFACE_SENSOR &&
              CONFIG_CAMERA_GC2145_MIPI_DEFAULT_FMT_RGB565_640X480_15FPS &&
              CONFIG_CAMERA_GC2145_MIPI_DATA_SHORT_SWAPPED && Board::sccbPort == 0 &&
              Board::sda == 28 && Board::scl == 29 && Board::sccbHz == 100000);

// ESP-IDF 5.5.4 bootloader_random_esp32p4.c resets the digital ADC and
// changes both calibration registers on shutdown. C5 RF does not seed P4.
// This profile exposes no user ADC pins. Acquire and release on the same task.
inline bool startEntropy() {
    if (adc_lock_try_acquire(ADC_UNIT_1) != ESP_OK) return false;
    if (adc_lock_try_acquire(ADC_UNIT_2) != ESP_OK) {
        adc_lock_release(ADC_UNIT_1);
        return false;
    }
    bootloader_random_enable();
    return true;
}

inline void stopEntropy() {
    bootloader_random_disable();
    adc_lock_release(ADC_UNIT_2);
    adc_lock_release(ADC_UNIT_1);
}

constexpr uint32_t KiB = 1024, MiB = 1024 * KiB;
constexpr Resources reserve{96 * KiB, 48 * KiB, 32 * KiB, 8 * MiB, 4 * MiB, 4096};
constexpr Resources preModel{192 * KiB, 96 * KiB, 48 * KiB, 16 * MiB, 8 * MiB, 8192};

#if FASTBEE_ENABLE_CAMERA_PERSON
static_assert(CONFIG_PEDESTRIAN_DETECT_PICO_S8_V1 && CONFIG_FLASH_PEDESTRIAN_DETECT_PICO_S8_V1 &&
              CONFIG_PEDESTRIAN_DETECT_MODEL_IN_FLASH_RODATA);
// Accessed only by the inference task. stopModel also handles a
// partially initialized wrapper after a failed tensor or resource check.
inline PedestrianDetect* model = nullptr;

inline bool healthy() {
    if (!model || !Port::resources().meets(reserve)) return false;
    auto* raw = model->get_raw_model();
    if (!raw || raw->get_inputs().empty() || raw->get_outputs().empty()) return false;
    for (const auto& item : raw->get_inputs()) if (!item.second) return false;
    for (const auto& item : raw->get_outputs()) if (!item.second) return false;
    return Port::resources().meets(reserve);
}

inline bool startModel() {
    if (model || !Port::resources().meets(preModel)) return false;
    model = new (std::nothrow) PedestrianDetect(PedestrianDetect::PICO_S8_V1);
    return healthy();
}

inline bool infer(uint8_t* sample, bool& occupied) {
    return model && inferPedestrian(*model, sample, occupied, healthy);
}

inline bool stopModel() {
    delete model;
    model = nullptr;
    return true;
}
#endif

inline CameraLimits limits() {
    CameraLimits result{};
    esp_chip_info_t chip{};
    esp_chip_info(&chip);
    uint32_t flash = 0;
    if (chip.model != CHIP_ESP32P4 || chip.revision != 103 || esp_psram_get_size() != 32 * MiB ||
        esp_flash_get_physical_size(nullptr, &flash) != ESP_OK || flash != 16 * MiB) return result;

    // Only this physical revision, wiring and RGB565 profile may enter the
    // concurrent trial. Admission still checks each allocation at run time.
    result.verified = true;
    result.exclusiveCsi = true;
    result.writableRgb565LE = true;
    result.startEntropy = startEntropy;
    result.stopEntropy = stopEntropy;
    // Trial floors, not combined-load measurements. See the P4+C5 plan §16.
    // Capture + H.264 consumed 54,504 internal bytes and 4,004,544 external.
    // Person load peak cost 82,476 internal. Keep 96 KiB for existing work
    // and check again after every acquisition including the worker stack.
    result.workerBytes = 32 * KiB;
    result.worker = {224 * KiB, 96 * KiB, 64 * KiB, 20 * MiB, 12 * MiB, 8192};
    result.terminal[0] = result.worker;
    result.terminal[1] = reserve;
    result.stages[unsigned(Stage::Capture)][0] = {192 * KiB, 96 * KiB, 64 * KiB, 20 * MiB, 12 * MiB, 8192};
    result.stages[unsigned(Stage::Detection)][0] = preModel;
    result.stages[unsigned(Stage::Encoder)][0] = {160 * KiB, 80 * KiB, 48 * KiB, 12 * MiB, 6 * MiB, 8192};
    for (auto& stage : result.stages) stage[1] = reserve;
#if FASTBEE_ENABLE_CAMERA_PERSON
    result.startModel = startModel;
    result.infer = infer;
    result.stopModel = stopModel;
    result.concurrentTrial = true;
#endif
    return result;
}

}  // namespace FastBee::Camera::P4::HiwonderTrial
