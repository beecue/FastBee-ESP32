#pragma once

#include "geometry.h"
#include "esp_err.h"

namespace Jc {
esp_err_t beginDisplay(const Chart& chart);
esp_err_t draw(const Chart& chart);
esp_err_t illuminate(bool on);
bool stopDisplay();
#if JC_STAGE == 5
esp_err_t runTouch();
#endif
}  // namespace Jc
