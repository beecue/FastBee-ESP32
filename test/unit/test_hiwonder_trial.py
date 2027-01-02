"""Exercise the isolated Hiwonder board policy with scripted IDF results."""
from pathlib import Path
import subprocess
import tempfile
import unittest


ROOT = Path(__file__).resolve().parents[2]


class HiwonderTrial(unittest.TestCase):
    def test_hardware_and_entropy(self):
        (ROOT / 'tmp').mkdir(exist_ok=True)
        with tempfile.TemporaryDirectory(dir=ROOT / 'tmp', prefix='fastbee-hiwonder-') as temp:
            folder = Path(temp)
            for name in ('camera/boards/HiwonderP4C5Cam.h', 'camera/p4/CameraPlatform.h',
                         'bootloader_random.h', 'esp_chip_info.h', 'esp_flash.h',
                         'esp_private/adc_share_hw_ctrl.h', 'esp_psram.h'):
                path = folder / name
                path.parent.mkdir(parents=True, exist_ok=True)
                path.touch()
            source = folder / 'trial.cpp'
            source.write_text(r"""
#include <cassert>
#include <cstdint>
#define FASTBEE_HIWONDER_CAMERA_TRIAL 1
#define FASTBEE_BOARD_HIWONDER_P4C5_CAM 1
#define CONFIG_IDF_TARGET_ESP32P4 1
constexpr int CONFIG_ESPTOOLPY_FLASHMODE_DIO=1, CONFIG_ESPTOOLPY_FLASHFREQ_40M=1,
    CONFIG_SPIRAM_MODE_HEX=1, CONFIG_SPIRAM_SPEED=200, CONFIG_ESP_HOSTED_CP_TARGET_ESP32C5=1,
    CONFIG_ESP_HOSTED_SDIO_SLOT=1, CONFIG_ESP_HOSTED_SDIO_BUS_WIDTH=4,
    CONFIG_ESP_HOSTED_SDIO_GPIO_RESET_SLAVE=50, CONFIG_ESP_HOSTED_SDIO_PIN_CMD=19,
    CONFIG_ESP_HOSTED_SDIO_PIN_CLK=18, CONFIG_ESP_HOSTED_SDIO_PIN_D0=14, CONFIG_ESP_HOSTED_SDIO_PIN_D1=15,
    CONFIG_ESP_HOSTED_SDIO_PIN_D2=16, CONFIG_ESP_HOSTED_SDIO_PIN_D3=17,
    CONFIG_CAMERA_GC2145_AUTO_DETECT_MIPI_INTERFACE_SENSOR=1,
    CONFIG_CAMERA_GC2145_MIPI_DEFAULT_FMT_RGB565_640X480_15FPS=1, CONFIG_CAMERA_GC2145_MIPI_DATA_SHORT_SWAPPED=1;
namespace FastBee::Camera::Boards {
struct HiwonderP4C5Cam {
    static constexpr int sdioSlot=1,slaveReset=50,cmd=19,clk=18,data[]={14,15,16,17};
    static constexpr int sccbPort=0,sda=28,scl=29,sccbHz=100000;
};
}
namespace FastBee::Camera::P4 {
template<class> class CameraPlatform {};
enum class Stage { Capture, Detection, Encoder };
struct Resources { uint32_t internal,largest,dmaBlock,psram,psramBlock,stack; };
struct CameraLimits {
    bool verified,exclusiveCsi,writableRgb565LE;
    bool (*startEntropy)();
    void (*stopEntropy)();
    uint32_t workerBytes;
    Resources worker,terminal[2],stages[3][2];
};
}
constexpr int ADC_UNIT_1=1, ADC_UNIT_2=2, CHIP_ESP32P4=18, ESP_OK=0;
struct esp_chip_info_t { int model,revision; };
esp_chip_info_t chipInfo{18,103};
uint32_t flashSize=16<<20, ramSize=32<<20;
void esp_chip_info(esp_chip_info_t* p) { *p=chipInfo; }
uint32_t esp_psram_get_size() { return ramSize; }
int esp_flash_get_physical_size(void*, uint32_t* size) { *size=flashSize; return ESP_OK; }
int busy=0, held=0;
bool entropy=false;
int adc_lock_try_acquire(int unit) {
    if (busy==unit) return -1;
    held|=unit;
    return ESP_OK;
}
void adc_lock_release(int unit) { assert(!entropy && (held&unit)); held&=~unit; }
void bootloader_random_enable() { assert(held==3); entropy=true; }
void bootloader_random_disable() { assert(held==3 && entropy); entropy=false; }
#include "camera/p4/HiwonderTrial.h"
int main() {
    using namespace FastBee::Camera::P4::HiwonderTrial;
    chipInfo.revision=301;
    assert(!limits().verified);
    chipInfo.revision=103;
    flashSize=32*MiB;
    assert(!limits().verified);
    flashSize=16*MiB;
    ramSize=16*MiB;
    assert(!limits().verified);
    ramSize=32*MiB;
    const auto cfg=limits();
    assert(cfg.verified && cfg.exclusiveCsi && cfg.writableRgb565LE);
    assert(cfg.worker.internal+cfg.workerBytes>=256*KiB);
    for (const auto& stage:cfg.stages) {
        assert(stage[0].internal>stage[1].internal && stage[1].internal>=96*KiB);
        assert(stage[0].psramBlock>=stage[1].psramBlock && stage[1].stack>=4096);
    }
    for (busy=1;busy<=2;++busy) assert(!cfg.startEntropy() && !held && !entropy);
    busy=0;
    for (int i=0;i<2;++i) {
        assert(cfg.startEntropy() && held==3 && entropy);
        cfg.stopEntropy();
        assert(!held && !entropy);
    }
}
""", encoding='utf-8')
            exe = folder / 'trial.exe'
            subprocess.run(['g++', '-std=c++17', '-I', temp, '-I', str(ROOT / 'include'),
                            str(source), '-o', str(exe)], check=True, timeout=30)
            subprocess.run([str(exe)], check=True, timeout=5)


if __name__ == '__main__':
    unittest.main()
