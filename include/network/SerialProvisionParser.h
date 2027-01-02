#pragma once

#include "network/SerialProvisionTypes.h"
#include <stddef.h>

bool parseSerialProvisionFrame(const char* data, size_t length, SerialProvisionPayload& out);
