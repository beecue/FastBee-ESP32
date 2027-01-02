#ifndef LV_CONF_H
#define LV_CONF_H

// Single owner, synchronous canvas draws. No RTOS, image decoder task or
// display flush. Reserve the entire pool before allowing LVGL to initialize.
#define LV_COLOR_DEPTH 16
#define LV_USE_OS LV_OS_NONE
#define LV_USE_THEME_DEFAULT 0
#define LV_USE_THEME_SIMPLE 0
#define LV_USE_THEME_MONO 0
#define LV_USE_STDLIB_STRING LV_STDLIB_CLIB
#define LV_USE_STDLIB_SPRINTF LV_STDLIB_CLIB
#define LV_DRAW_BUF_STRIDE_ALIGN 1
#define LV_MEM_SIZE (96U * 1024U)
#define LV_MEM_POOL_ALLOC(size) fastbee_lv_pool
#ifdef __cplusplus
extern "C" {
#endif
extern void* fastbee_lv_pool;
#ifdef __cplusplus
}
#endif
#endif
