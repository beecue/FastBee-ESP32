#pragma once
// The sketch and firmware must use the same wire layout. Arduino CLI builds
// that stage the sketch outside this tree should add the repository include path.
#if __has_include("network/EspNowTelemetry.h")
#include "network/EspNowTelemetry.h"
#else
#include "../../include/network/EspNowTelemetry.h"
#endif
namespace Telemetry = FastBee::EspNowTelemetry;
