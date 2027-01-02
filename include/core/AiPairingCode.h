#ifndef AI_PAIRING_CODE_H
#define AI_PAIRING_CODE_H

#include <Arduino.h>

struct AiPairingCodeSnapshot {
    String code;
    uint32_t expiresAt;
};

// 生成一次性配对码快照：固定 10 位、受限字符表（排除易混淆字符）、
// 自 now（millis）起 5 分钟有效；只使用 esp_fill_random，不写 Flash、不启动任务。
AiPairingCodeSnapshot generateAiPairingCode(uint32_t now);

#endif
