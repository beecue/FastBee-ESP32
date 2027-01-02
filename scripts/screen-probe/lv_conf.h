#ifndef LV_CONF_H
#define LV_CONF_H

// Off-device comparison only. The fixed pool is a measurement ceiling, not
// an ESP32 allocation request. Report its reservation separately from usage.
#define LV_COLOR_DEPTH 16
#define LV_USE_OS LV_OS_NONE
#define LV_MEM_SIZE (2U * 1024U * 1024U)
// Transformed indexed launcher icons need a complete decoded source.
#define LV_BIN_DECODER_RAM_LOAD 1
#define LV_USE_SNAPSHOT 1
#define LV_FONT_MONTSERRAT_22 1
#define LV_USE_STDLIB_STRING LV_STDLIB_CLIB
#define LV_USE_STDLIB_SPRINTF LV_STDLIB_CLIB
#define LV_USE_ASSERT_MALLOC 1
#define LV_USE_ASSERT_NULL 1
#define LV_ASSERT_HANDLER_INCLUDE <stdlib.h>
#define LV_ASSERT_HANDLER abort();

#endif
