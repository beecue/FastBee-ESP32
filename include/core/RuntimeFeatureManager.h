/**
 * @file RuntimeFeatureManager.h
 * @brief 运行时功能配置管理器（双层控制架构的运行层）
 *
 * 功能启用采用 编译时宏 + 运行时配置 双层控制：
 *   决策链: compiled(编译宏) AND userEnabled(features.json) AND budgetPassed(FeatureBudget)
 *
 * - 用户配置完整持久化于 LittleFS /config/features.json
 * - 文件不存在 -> generateDefaults() 生成默认配置并写入
 * - 旧版稀疏配置 -> 保留已有值并补齐缺失项；缺少 mDNS 时等待网络兼容迁移后规范化
 * - JSON 损坏   -> 回退默认配置、修复完整快照并记录警告
 * - 各驱动初始化入口通过 shouldEnable(key) 门控，未启用则跳过初始化（节省 RAM）
 */

#ifndef FASTBEE_RUNTIME_FEATURE_MANAGER_H
#define FASTBEE_RUNTIME_FEATURE_MANAGER_H

#include <ArduinoJson.h>
#include <atomic>
#include <cstring>
#include <stddef.h>
#include <stdint.h>
#include "core/FeatureInstanceRegistry.h"
#if FASTBEE_CUSTOM_FEATURES
#include "core/FeatureFlags.h"
#endif

namespace FastBee {

class FeatureBudgetRegistry;  // recheck() 需同步 budgetPassed（见 FastBeeFramework.cpp）

class RuntimeFeatureManager {
public:
    enum class ConfigUpdateResult : uint8_t {
        SAVED,
        NO_VALID_ENTRIES,
        SAVE_FAILED
    };

    struct UserConfigSnapshot {
        uint32_t enabledMask = 0;
        uint32_t explicitMask = 0;
        uint8_t featureCount = 0;

        bool enabled(size_t index) const { return (enabledMask >> index) & 1U; }
        bool isExplicit(size_t index) const { return (explicitMask >> index) & 1U; }
        void set(size_t index, bool value, bool configured = true) {
            const uint32_t bit = uint32_t{1} << index;
            enabledMask = value ? enabledMask | bit : enabledMask & ~bit;
            explicitMask = configured ? explicitMask | bit : explicitMask & ~bit;
        }
    };

    static RuntimeFeatureManager& instance() {
        static RuntimeFeatureManager mgr;
        return mgr;
    }

    // 启动时从 /config/features.json 加载用户配置
    // 文件不存在 -> 调用 generateDefaults() 生成默认配置并写入
    // 文件损坏 (主文件和备份均无法解析) -> 回退默认配置并修复完整快照
    // 暂时不可读 -> 保留现场和上一次有效状态，成功重读前禁止自动覆盖
    bool loadConfig();
    bool configReadBlocked() const { return configReadBlocked_; }

    // 三层判断: compiled AND userEnabled AND budgetPassed
    // 任一为 false 则功能不初始化
    // 附加: requiresNetwork 的功能在网络子系统就绪前一律返回 false（错峰启动）
    bool shouldEnable(const char* featureName) const;

    // 查询/修改用户期望状态（不包含内存预算和运行期降级结果）。
    // setUserEnabled 用于兼容入口同步到 features.json；changed 可选返回值
    // 表示状态是否发生变化。
    bool isUserEnabled(const char* featureName) const;
    // For exact snapshot round trips only. A missing camera slot must not
    // count as a registered, user-enabled or available feature.
    bool matchesDormantCameraChoice(bool enabled) const {
        return savedCameraIntent_ == static_cast<int8_t>(enabled);
    }
    static bool isRadioTrial(const char* key) {
        return !std::strcmp(key, "wifiCsi") || !std::strcmp(key, "espNow");
    }
    bool matchesDormantRadioChoice(const char* key, bool enabled) const {
        return (!std::strcmp(key, "wifiCsi") && savedWifiCsiIntent_ == static_cast<int8_t>(enabled)) ||
               (!std::strcmp(key, "espNow") && savedEspNowIntent_ == static_cast<int8_t>(enabled));
    }
    bool matchesDormantExtensionChoice(const char* key, bool enabled) const;
    static bool isLocalExtension(const char* key);
    // A saved choice can block new work immediately while an existing owner
    // still holds memory or hardware until the next boot.
    bool hasPendingRestart() const;
    bool hasExplicitSetting(const char* featureName) const;
    // 仅补齐旧版网络文件中的选择，不授予当前镜像缺失的运行能力。
    bool migrateLegacyMDNS(bool enabled);
    bool setUserEnabled(const char* featureName, bool enabled, bool* changed = nullptr);

    // 恢复注册表默认状态并持久化完整配置，供恢复出厂设置使用。
    bool resetToDefaults();

    // Runtime-only safety override.  This never changes the user's
    // features.json value; it records an automatic degradation decision so
    // the Web UI can distinguish "user disabled" from "disabled for memory".
    void setRuntimeDisabled(const char* featureName, const char* reason);
    void clearRuntimeDisabled(const char* featureName);
    bool isRuntimeDisabled(const char* featureName) const;
    const char* runtimeDisableReason(const char* featureName) const;
    bool hasRuntimeDegradation() const { return runtimeDegraded_; }

    // ── 延迟初始化（deferred init）支持 ──
    // 标记网络子系统已就绪（由 FastBeeFramework 在 network->initialize() 之后调用）。
    // requiresNetwork=true 的功能在此之前被 shouldEnable() 门控为 false，
    // 从而把重型外设/协议的内存分配错峰到 WiFi 启动之后，抬高启动期可用 DRAM。
    void setNetworkReady(bool ready) { networkReady_ = ready; }
    bool networkReady() const { return networkReady_; }

    // 获取所有功能的完整状态 (供 /api/features/status)
    // 返回每个功能: { key, name, group, compiled, userEnabled, active,
    //                 flashKB, ramB, hwDep, dependsOn }
    void getStatusJson(JsonVariant dst) const;

    // 低内存 Web 响应按项序列化接口。字段与 getStatusJson() 完全一致，
    // 避免无 PSRAM 设备为完整功能列表同时持有大 JsonDocument 和响应副本。
    bool getFeatureStatusJson(size_t index, JsonObject dst) const;
    void getStatusSummaryJson(JsonObject dst) const;

    // 用请求 JSON 中的 features 字段更新内存中的 userEnabled 状态
    // 请求格式: { "features": { "<key>": { "enabled": bool } } }
    bool updateFromJson(const JsonDocument& doc);

    // 原子化内存语义：配置写盘失败时恢复调用前的用户状态。
    // previousState 可用于调用方在后续兼容镜像保存失败时回滚已落盘配置。
    ConfigUpdateResult updateAndSave(const JsonDocument& doc,
                                     UserConfigSnapshot* previousState = nullptr);
    // The caller holds ConfigTransaction until it publishes pending via
    // restoreUserConfig() or rolls the file back via saveCurrentConfig().
    ConfigUpdateResult savePendingUpdate(const JsonDocument& doc, UserConfigSnapshot& pending,
                                         bool* pendingMDNS = nullptr);
    UserConfigSnapshot captureUserConfig() const;
    bool restoreUserConfig(const UserConfigSnapshot& snapshot);
    // Managed preflight must compare the same dependent switches that a save
    // would persist, without changing live admission or writing a file.
    bool previewUserConfig(const JsonDocument& doc, UserConfigSnapshot& next) const {
        next = captureUserConfig();
        return stageUserConfig(doc, next, true);
    }

    // 将指定文档写入 /config/features.json（写临时文件+验证+原子替换，见计划 12.4）
    bool saveConfig(const JsonDocument& doc);

    // 将当前内存状态序列化并持久化（首次运行/配置变更后调用）
    bool saveCurrentConfig();

    // Flash 按编入的功能估算，RAM 按保存的启用意愿估算，均非实际测量值。
    uint32_t estimateFlashKB() const;
    uint32_t estimateRamB() const;

    // 预估变更后的 RAM 需求，Flash 估值只随编译配置变化。
    void estimateFromJson(const JsonDocument& doc, uint32_t& flashKB, uint32_t& ramB) const;

    // 功能元数据
    struct FeatureMeta {
        // Preserve the registration order while grouping fields by alignment.
        // The registry and status snapshots both store these records by value.
        FeatureMeta() = default;
        constexpr FeatureMeta(const char* id, const char* name, const char* category,
                              uint16_t flash, uint32_t ram, bool included, bool enabled,
                              const char* hardware = nullptr, const char* parent = nullptr,
                              uint16_t minDram = 0, bool network = false, bool restart = false)
            : key(id), displayName(name), group(category), ramB(ram), hwDep(hardware),
              dependsOn(parent), flashKB(flash), minDramKB(minDram), compiled(included),
              defaultEnabled(enabled), requiresNetwork(network), requiresRestart(restart) {}

        const char* key;           // camelCase API 键名 (与 features.json 一致)
        const char* displayName;   // 显示名称
        const char* group;         // 分组: "peripheral" / "protocol" / "network" / "system"
        uint32_t ramB;             // 预估 RAM 占用
        const char* hwDep;         // 硬件依赖描述 (可 nullptr)
        const char* dependsOn;     // 依赖的其他功能 key (可 nullptr)
        uint16_t flashKB;          // 预估 Flash 占用
        uint16_t minDramKB;        // 最低 DRAM 要求 (KB, 0=无要求)
        bool compiled;             // 编译时是否编入 (FASTBEE_ENABLE_xxx)
        bool defaultEnabled;       // 缺少用户配置时的初始选择
        bool requiresNetwork = false;  // 等待网络就绪
        bool requiresRestart = false;  // 完整初始化或释放资源需重启
    };
    static_assert(sizeof(void*) != 4 || sizeof(FeatureMeta) <= 32,
                  "Feature metadata exceeds the 32-bit target budget");

    static constexpr size_t kMaxFeatures = 32;  // 覆盖所有 A/B/C/D 类功能
    static_assert(kMaxFeatures <= 32, "UserConfigSnapshot masks must cover every feature");

    bool loaded() const { return loaded_; }
    size_t featureCount() const { return count_; }

    // 按索引获取功能元数据（供 /api/system/status 等精简状态遍历使用）
    // 返回 nullptr 表示索引越界
    const FeatureMeta* getFeatureAt(size_t index) const {
        return index < count_ ? &features_[index].meta : nullptr;
    }

private:
    // User toggles, budget admission and runtime suspension are read by
    // workers without the flash transaction lock, including audio DMA feeds.
#if FASTBEE_ENABLE_SD_BACKGROUND || FASTBEE_ENABLE_SD_AUDIO || FASTBEE_ENABLE_BLE || FASTBEE_ENABLE_ROBOT_CONSOLE || \
    FASTBEE_MODBUS_SLAVE_ENABLE || FASTBEE_ENABLE_UART_FRAMES || FASTBEE_ENABLE_LORA_UART
    using AdmissionFlag = std::atomic<bool>;
#else
    using AdmissionFlag = bool;
#endif
    static constexpr size_t kReasonBytes = 96;
#if FASTBEE_CUSTOM_FEATURES
    // Keep all keys/bit positions and saved intent. Only compiled entries
    // need writable reasons. Reserve the two optional slots as before.
    // otaFs is a dormant compatibility key, even on dual-slot builds.
    static constexpr size_t kReasonSlots = kMaxFeatures - 1
        - !FASTBEE_ENABLE_AUDIO - !FASTBEE_ENABLE_VOICE_CHAT - !FASTBEE_ENABLE_BLE
        - !FASTBEE_ENABLE_MODBUS - !FASTBEE_ENABLE_LCD - !FASTBEE_ENABLE_LCD_GB2312
        - !FASTBEE_ENABLE_NEOPIXEL - !FASTBEE_ENABLE_SEVEN_SEGMENT - !FASTBEE_ENABLE_RFID
        - !FASTBEE_ENABLE_IO_EXPANDER - !FASTBEE_ENABLE_I2C_SENSORS - !FASTBEE_ENABLE_DS18B20
        - !FASTBEE_ENABLE_IR_REMOTE - !FASTBEE_ENABLE_RF_LEARN - !FASTBEE_ENABLE_DS1302
        - !FASTBEE_ENABLE_LCD1602 - !FASTBEE_ENABLE_RULE_SCRIPT - !FASTBEE_ENABLE_COMMAND_SCRIPT
        - !FASTBEE_ENABLE_LOG_VIEWER - !FASTBEE_ENABLE_FILE_LOGGING - !FASTBEE_ENABLE_SCREEN_PANEL
        - !FASTBEE_ENABLE_ETHERNET - !FASTBEE_ENABLE_CELLULAR - !FASTBEE_ENABLE_DEVICE_CONTROL;
    static_assert(kReasonSlots > 0 && kReasonSlots <= kMaxFeatures, "Feature reason pool size");
    char reasons_[kReasonSlots][kReasonBytes]{};
#endif
    struct FeatureState {
        FeatureMeta meta;
        AdmissionFlag userEnabled{false};
        bool explicitlyConfigured; // 本次加载时文件/API 是否明确提供该键
        AdmissionFlag budgetPassed{false};
        AdmissionFlag runtimeDisabled{false};
#if FASTBEE_CUSTOM_FEATURES
        char* runtimeReason = nullptr;
#else
        char runtimeReason[kReasonBytes] = {0};
#endif
        void clearReason() {
#if FASTBEE_CUSTOM_FEATURES
            if (!runtimeReason) return;
#endif
            runtimeReason[0] = '\0';
        }
    };

    FeatureState features_[kMaxFeatures];
    uint8_t count_ = 0;
    bool loaded_ = false;
#if FASTBEE_ENABLE_MICRO_ROS_UDP
    std::atomic<bool> networkReady_{false};  // Also read by the UDP session worker.
#else
    bool networkReady_ = false;    // 延迟初始化: 网络子系统就绪标志
#endif
    bool runtimeDegraded_ = false;
    // A reload or rollback must not overwrite the initial boot snapshot.
    bool bootFeaturesLatched_ = false;
    bool configReadBlocked_ = false;
    int8_t savedCameraIntent_ = -1; // -1 absent, 0/1 preserved across builds without the slot
    int8_t savedWifiCsiIntent_ = -1; // no runtime permission or session on a trimmed build
    int8_t savedEspNowIntent_ = -1;
    uint8_t dormantExtensions_ = 0;
    uint8_t dormantEnabled_ = 0;
    uint32_t bootEnabledMask_ = 0;
    bool bootEnabled(size_t index) const {
        return (bootEnabledMask_ & (uint32_t{1} << index)) != 0;
    }
#if FASTBEE_ENABLE_BLE || FASTBEE_MODBUS_SLAVE_ENABLE || FASTBEE_ENABLE_UART_FRAMES || FASTBEE_ENABLE_ROBOT_CONSOLE
    // Readers run outside the flash transaction. Only the first boot load can
    // grant these permissions. A later save or rollback can only remove them.
    std::atomic<uint32_t> extensionPermits_{0};
    void retainExtensionPermits(uint32_t enabled) {
        for (size_t i = 0; i < count_; ++i) {
            const auto& meta = features_[i].meta;
            if (!meta.requiresRestart || !meta.dependsOn || !isLocalExtension(meta.key)) continue;
            const auto* parent = findFeature(meta.dependsOn);
            if (!parent || !(enabled & (uint32_t{1} << (parent - features_))))
                enabled &= ~(uint32_t{1} << i);
        }
        extensionPermits_.fetch_and(enabled);
    }
    bool extensionNeedsRestart(size_t index) const {
        const auto& meta = features_[index].meta;
        return meta.requiresRestart && !(extensionPermits_.load() & (uint32_t{1} << index)) &&
               isLocalExtension(meta.key);
    }
    bool pendingRestart(size_t index) const {
        const auto& st = features_[index];
        if (!st.meta.compiled || !st.meta.requiresRestart) return false;
        const bool selected = st.userEnabled;
        if (selected && extensionNeedsRestart(index)) return true;
        return selected != bootEnabled(index);
    }
#endif

    RuntimeFeatureManager() = default;
    static void cancelRadioTrial();
    void registerFeature(const FeatureMeta& meta);
    void generateDefaults();       // 注册所有功能并设置默认启用状态
    void latchBootFeatures();
    void syncBudgetState();        // 从 FeatureBudgetRegistry 同步 budgetPassed
    friend class FeatureBudgetRegistry;
    FeatureState* findFeature(const char* key);
    const FeatureState* findFeature(const char* key) const;
    // Admission is permission to initialize/use, never proof of a live instance.
    // Bounded dependency traversal also rejects missing parents and cycles.
    const char* admissionState(const FeatureState& feature) const;
    bool stageUserConfig(const JsonDocument& doc, UserConfigSnapshot& next,
                         bool managedPreview = false) const;
    bool saveUserConfig(const UserConfigSnapshot& state);
    void buildConfigDoc(JsonDocument& doc, const UserConfigSnapshot& state) const;
    void normalizeDependencies(UserConfigSnapshot& state) const;
    // 同步依赖项。无显示名称的附属能力自动跟随父功能，返回是否修改了状态。
    bool applyDependencyRules();
    // 旧配置曾允许组合成员独立开关；升级时按“任一开启”保留用户意图。
    bool mergeLegacyFeatureBundles();
};

}  // namespace FastBee

#endif  // FASTBEE_RUNTIME_FEATURE_MANAGER_H
