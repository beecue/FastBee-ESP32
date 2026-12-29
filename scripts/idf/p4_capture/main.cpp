// Dedicated bench application. No network, storage, C5 reset or FastBee feature flags.
#include "sdkconfig.h"
#include "camera/boards/HiwonderP4C5Cam.h"
#include "camera/p4/CsiSource.h"
#include "peripherals/drivers/P4CameraDriver.h"
#include "driver/i2c_master.h"
#include "driver/usb_serial_jtag.h"
#include "driver/usb_serial_jtag_vfs.h"
#include "esp_app_desc.h"
#include "esp_chip_info.h"
#include "esp_heap_caps.h"
#include "esp_psram.h"
#include "esp_rom_crc.h"
#include "esp_timer.h"
#include "freertos/task.h"
#include <cstring>
#include <initializer_list>

#ifdef P4_BENCH_PERSON
uint32_t measurePerson(FastBee::Camera::P4::VideoCapture& camera,
                       bool (*result)(uint32_t, const uint32_t*, size_t));
#endif

namespace {
using Board = FastBee::Camera::Boards::HiwonderP4C5Cam;
using namespace FastBee::Camera::P4;
constexpr size_t pixels = H264Encoder::Width * H264Encoder::Height * 2;
constexpr uint32_t dram = MALLOC_CAP_INTERNAL | MALLOC_CAP_8BIT;
constexpr uint32_t dma = MALLOC_CAP_INTERNAL | MALLOC_CAP_DMA;
constexpr uint32_t psram = MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT;
constexpr uint32_t frames = 90;
static_assert(CONFIG_CAMERA_GC2145_MIPI_DEFAULT_FMT_RGB565_640X480_15FPS);
static_assert(CONFIG_ESP_CONSOLE_USB_SERIAL_JTAG && CONFIG_ESP_CONSOLE_SECONDARY_NONE);

bool sendBytes(const void* data, size_t length) {
    const int64_t deadline = esp_timer_get_time() + 8000000;
    auto* p = static_cast<const uint8_t*>(data);
    while (length) {
        const int n = length > 1024 ? 1024 : int(length);
        if (esp_timer_get_time() > deadline ||
            usb_serial_jtag_write_bytes(p, n, pdMS_TO_TICKS(500)) != n) return false;
        p += n;
        length -= n;
    }
    return true;
}

// Little-endian header. CRC includes metadata as well as the complete payload.
bool record(char kind, uint32_t seq, const void* data, uint32_t length, uint64_t stamp = 0) {
    uint32_t header[] = {0x34434246, uint32_t(kind), seq, length, uint32_t(stamp), uint32_t(stamp >> 32), 0};
    auto crc = esp_rom_crc32_le(0, reinterpret_cast<uint8_t*>(header), sizeof(header) - 4);
    header[6] = esp_rom_crc32_le(crc, static_cast<const uint8_t*>(data), length);
    return sendBytes(header, sizeof(header)) && sendBytes(data, length);
}

bool report(uint32_t stage, uint32_t pid, uint32_t count, uint32_t elapsed) {
    esp_chip_info_t chip{};
    esp_chip_info(&chip);
    const uint32_t fields[] = {
        chip.revision, pid, count, elapsed, esp_psram_get_size(),
        heap_caps_get_free_size(dram), heap_caps_get_minimum_free_size(dram),
        heap_caps_get_largest_free_block(dram), heap_caps_get_free_size(dma),
        heap_caps_get_largest_free_block(dma), heap_caps_get_free_size(psram),
        heap_caps_get_minimum_free_size(psram), heap_caps_get_largest_free_block(psram),
        uint32_t(uxTaskGetStackHighWaterMark(nullptr)), uint32_t(uxTaskGetNumberOfTasks())
    };
    return record('M', stage, fields, sizeof(fields), esp_timer_get_time());
}

// Read only the two GC2145 product-ID registers. Release the bus before the
// camera driver creates its own SCCB instance and checks the PID again.
bool identify(uint32_t& pid, bool& released) {
    i2c_master_bus_config_t config{};
    config.i2c_port = Board::sccbPort;
    config.sda_io_num = gpio_num_t(Board::sda);
    config.scl_io_num = gpio_num_t(Board::scl);
    config.clk_source = I2C_CLK_SRC_DEFAULT;
    config.glitch_ignore_cnt = 7;
    i2c_master_bus_handle_t bus = nullptr;
    if (i2c_new_master_bus(&config, &bus) != ESP_OK) return false;
    i2c_device_config_t device{};
    device.dev_addr_length = I2C_ADDR_BIT_LEN_7;
    device.device_address = 0x3c;
    device.scl_speed_hz = Board::sccbHz;
    i2c_master_dev_handle_t dev = nullptr;
    bool ok = i2c_master_bus_add_device(bus, &device, &dev) == ESP_OK;
    for (uint8_t reg : {0xf0, 0xf1}) {
        uint8_t value = 0;
        if (!ok || i2c_master_transmit_receive(dev, &reg, 1, &value, 1, 100) != ESP_OK) {
            ok = false;
            break;
        }
        pid = (pid << 8) | value;
    }
    released = !dev || i2c_master_bus_rm_device(dev) == ESP_OK;
    if (released) released = i2c_del_master_bus(bus) == ESP_OK;
    return released && ok && pid == 0x2145;
}

struct Session {
    CsiSource<Board> source;
    VideoCapture camera;
    H264Encoder encoder;
    uint8_t *input = nullptr, *output = nullptr, *snapshot = nullptr;
    uint32_t pid = 0, count = 0;
    uint64_t start = 0, last = 0;
    bool busReleased = true;

    bool metrics(uint32_t stage) const {
        return report(stage, pid, count, uint32_t(last - start)) &&
               usb_serial_jtag_wait_tx_done(pdMS_TO_TICKS(1000)) == ESP_OK;
    }

    uint32_t run(bool soak) {
        if (!metrics(0) || esp_psram_get_size() != 32U * 1024 * 1024) return 1;
        if (!identify(pid, busReleased)) return 2;
        if (!metrics(1) || !source.openSlot()) return 3;
        if (!metrics(10)) return 5;
        if (!camera.start(source.devicePath(), 640, 480, VideoCapture::Layout::RGB565LE)) return 4;
        if (!metrics(2)) return 5;
#ifdef P4_BENCH_PERSON
        return measurePerson(camera, [](uint32_t index, const uint32_t* fields, size_t size) {
            return record('P', index, fields, size, esp_timer_get_time());
        });
#else
        // Never overwrite a borrowed CSI buffer. Encode a private DMA copy after QBUF.
        input = static_cast<uint8_t*>(heap_caps_aligned_alloc(64, pixels, psram | MALLOC_CAP_DMA));
        output = static_cast<uint8_t*>(heap_caps_aligned_alloc(64, H264Encoder::FrameBytes, psram | MALLOC_CAP_DMA));
        snapshot = static_cast<uint8_t*>(heap_caps_malloc(pixels, psram));
        if (!input || !output || !snapshot) return 6;
        if (!metrics(11)) return 5;
        if (encoder.start() != ESP_H264_ERR_OK || !metrics(3)) return 7;
        for (unsigned i = 0; i < 6; ++i) {
            if (camera.consume([](uint8_t*, uint32_t) noexcept { return true; }) !=
                VideoCapture::Result::Consumed) return 8;
        }
        while (count < frames || (soak && last - start < 1800000000ULL)) {
            uint64_t stamp = 0;
            const auto result = camera.consume([&](uint8_t* raw, uint32_t size) noexcept {
                if (size != pixels) return false;
                stamp = esp_timer_get_time();
                std::memcpy(input, raw, pixels);
                return true;
            });
            if (result != VideoCapture::Result::Consumed) return 10 + uint32_t(result);
            if (!count) {
                start = stamp;
                std::memcpy(snapshot, input, pixels);
            }
            last = stamp;
            if (!Detail::packRgb565LE(input, pixels)) return 20;
            uint32_t length = 0;
            if (encoder.encodePacked420(input, H264Encoder::FrameBytes, output, H264Encoder::FrameBytes,
                                        uint32_t((stamp - start) * 9 / 100), length) != ESP_H264_ERR_OK) return 21;
            if (count < frames && !record('V', count, output, length, stamp)) return 22;
            ++count;
            if (count % 75 == 0 && !metrics(4)) return 23;
            if (count > 36000) return 24;
            vTaskDelay(1);
        }
        return metrics(5) ? 0 : 25;
#endif
    }

    bool finish(uint32_t& error) {
        const bool stopped = encoder.stop();
        const bool closed = camera.stop() && source.closeSlot();
        if (stopped) {
            heap_caps_free(input);
            heap_caps_free(output);
        }
        const bool released = stopped && closed && busReleased;
        if (!released) error = 30;
        if (!error && snapshot && !record('R', 0, snapshot, pixels, start)) error = 31;
        heap_caps_free(snapshot);
        // A failed run or disconnected host must not prevent a fresh handshake.
        if (!metrics(6) && !error) error = 32;
        record('E', count, &error, sizeof(error), esp_timer_get_time());
        return released;
    }
};
}  // namespace

extern "C" void app_main() {
    usb_serial_jtag_driver_config_t usb{};
    usb.tx_buffer_size = 8192;
    usb.rx_buffer_size = 128;
    if (!usb_serial_jtag_is_driver_installed() && usb_serial_jtag_driver_install(&usb) != ESP_OK) return;
    usb_serial_jtag_vfs_use_driver();
    // Only an explicit host request after matching the application hash can start a run.
    for (int cycle = 0; cycle < 8; ++cycle) {
        char command[8]{};
        bool ready = false;
        for (int wait = 0; wait < 600 && !ready; ++wait) {
            if (!usb_serial_jtag_is_connected()) {
                vTaskDelay(pdMS_TO_TICKS(1000));
                continue;
            }
            record('H', cycle, esp_app_get_description()->app_elf_sha256, 32);
            const int n = usb_serial_jtag_read_bytes(command, sizeof(command), pdMS_TO_TICKS(1000));
#ifdef P4_BENCH_PERSON
            ready = n == 8 && !std::memcmp(command, "PERSON!!", 8);
#else
            ready = n == 8 && (!std::memcmp(command, "CAPTURE!", 8) || !std::memcmp(command, "SOAK30M!", 8));
#endif
        }
        if (!ready) return;
        Session session;
        auto error = session.run(command[0] == 'S');
        if (!session.finish(error)) {
            // If a driver still owns a buffer, keep the objects alive until manual reset.
            for (;;) vTaskDelay(pdMS_TO_TICKS(1000));
        }
    }
}
