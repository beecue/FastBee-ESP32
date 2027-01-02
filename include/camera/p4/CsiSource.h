#pragma once

#include <esp_video_device.h>
#include <esp_video_init.h>

#if !CONFIG_ESP_VIDEO_ENABLE_MIPI_CSI_VIDEO_DEVICE
#error "CsiSource requires the MIPI CSI video device"
#endif
#if !CONFIG_ESP_VIDEO_ENABLE_ISP_VIDEO_DEVICE
#error "CsiSource requires the ISP video device"
#endif

namespace FastBee::Camera::P4 {

// One serialized hardware owner. Before calling openSlot it must hold the
// exclusive video and SCCB reservations, check the board and budget, and
// arrange power. Call closeSlot only after VideoCapture::stop(). Keep the
// owner alive while cleanup is pending. No retries or sleeps in this adapter.
// esp_video 2.6.0 uses a global recursive lock and can tear down other video
// devices on init failure, so a shared esp_video instance is not supported.
template<class Wiring>
class CsiSource {
public:
    CsiSource() = default;
    CsiSource(const CsiSource&) = delete;
    CsiSource& operator=(const CsiSource&) = delete;

    bool openSlot() {
        static_assert(Wiring::xclk == -1 && Wiring::externalClockHz > 0,
                      "CSI adapter requires an independent oscillator");
        static_assert(Wiring::sda != Wiring::scl && Wiring::sccbHz > 0);
        if (pending_) return false;
        csi_.sccb_config.init_sccb = true;
        csi_.sccb_config.i2c_config.port = Wiring::sccbPort;
        csi_.sccb_config.i2c_config.sda_pin = static_cast<gpio_num_t>(Wiring::sda);
        csi_.sccb_config.i2c_config.scl_pin = static_cast<gpio_num_t>(Wiring::scl);
        csi_.sccb_config.freq = Wiring::sccbHz;
        csi_.reset_pin = static_cast<gpio_num_t>(Wiring::reset);
        csi_.pwdn_pin = static_cast<gpio_num_t>(Wiring::powerDown);
        csi_.dont_init_ldo = Wiring::externalPhySupply;
        config_.csi = &csi_;
        pending_ = true;
        // ESP_OK does not guarantee that a sensor responded. The driver
        // must still open the node and validate the actual negotiated format.
        initialized_ = esp_video_init_with_flags(&config_, initFlags) == ESP_OK;
        return initialized_;
    }

    const char* devicePath() const { return initialized_ ? ESP_VIDEO_MIPI_CSI_DEVICE_NAME : nullptr; }

    bool closeSlot() {
        if (!pending_) return true;
        initialized_ = false;
        if (esp_video_deinit_with_flags(initFlags) != ESP_OK) return false;
        pending_ = false;
        return true;
    }

private:
    // esp_video 2.6 registers the CSI processor at STREAMON even for RGB565.
    // The ISP device owns the mutex used during registration and removal.
    static constexpr unsigned initFlags = ESP_VIDEO_INIT_FLAGS_MIPI_CSI | ESP_VIDEO_INIT_FLAGS_ISP;
    esp_video_init_csi_config_t csi_{};
    esp_video_init_config_t config_{};
    bool pending_ = false;
    bool initialized_ = false;
};

}  // namespace FastBee::Camera::P4
