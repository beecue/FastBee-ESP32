"""Check the effective, generated application and bootloader configurations."""

import re


def header(path):
    text = path.read_text(encoding="utf-8-sig")
    pairs = re.findall(r"^#define (CONFIG_\w+)[ \t]+(.*)$", text, re.M)
    settings = dict(pairs)
    if len(settings) != len(pairs):
        raise ValueError(f"Duplicate SDK setting: {path}")
    return settings


def require(settings, expected, name):
    wrong = [key for key, value in expected.items() if settings.get(key) != value]
    if wrong:
        raise ValueError(f"{name} SDK configuration mismatch: {wrong}")


def check_flash(settings, chip, mode, clock, size, label):
    # QIO builds also encode DIO in the ROM header. The second-stage loader
    # applies the selected bus mode. Check both fields and Kconfig choices.
    expected = {"CONFIG_IDF_TARGET": f'"{chip}"', "CONFIG_PARTITION_TABLE_OFFSET": "0x8000",
                "CONFIG_BOOTLOADER_OFFSET_IN_FLASH": "0x1000" if chip == "esp32" else "0x0",
                "CONFIG_BOOTLOADER_APP_ROLLBACK_ENABLE": "1", "CONFIG_BOOTLOADER_APP_ANTI_ROLLBACK": None}
    for option, choice, value in (("FLASHMODE", mode, "dio"), ("FLASHFREQ", f"{clock}M", f"{clock}m"),
                                  ("FLASHSIZE", f"{size}MB", f"{size}MB")):
        key = "CONFIG_ESPTOOLPY_" + option
        expected[key] = f'"{value}"'
        expected[f"{key}_{choice}"] = "1"
        if any(k.startswith(key + "_") and k != f"{key}_{choice}" for k in settings):
            raise ValueError(f"Ambiguous {label} {option}")
    require(settings, expected, label)


def verify_sdk(env, profile, pio, idf, boot, changes):
    chip, suffix = env.split("-F")
    size = int(suffix.split("R")[0])
    dual = chip in ("esp32", "esp32s3")
    clock = 40 if chip == "esp32" else 80
    mode = "DIO" if chip == "esp32" else "QIO"
    if profile["flashMHz"] != clock or profile["mode"] != mode:
        raise ValueError("Board Flash profile mismatch")
    # The packaged SDK is shared across Flash capacities. PIO supplies the
    # board-specific capacity and clock separately when building the images.
    stock_size = 16 if chip == "esp32s3" else 4
    check_flash(pio, chip, mode, 80, stock_size, "PIO stock")
    check_flash(idf, chip, mode, clock, size, "IDF app")
    check_flash(boot, chip, mode, clock, size, "IDF boot")
    require(idf, {"CONFIG_PARTITION_TABLE_CUSTOM": "1", "CONFIG_PARTITION_TABLE_MD5": "1",
                  "CONFIG_PARTITION_TABLE_FILENAME": '"partitions.csv"'}, "IDF app")
    baseline_idle = 1024 if dual else 2304
    for settings, label, idle, ipc in ((pio, "PIO stock", baseline_idle, 1024),
                                       (idf, "IDF app", profile["idleBytes"], profile["ipcBytes"])):
        require(settings, {"CONFIG_FREERTOS_IDLE_TASK_STACKSIZE": str(idle),
                           "CONFIG_ESP_IPC_TASK_STACK_SIZE": str(ipc),
                           "CONFIG_IPC_TASK_STACK_SIZE": "CONFIG_ESP_IPC_TASK_STACK_SIZE",
                           "CONFIG_ARDUINO_RUNNING_CORE": "1" if dual else "0",
                           "CONFIG_COMPILER_OPTIMIZATION_SIZE": "1",
                           "CONFIG_ESP_DEFAULT_CPU_FREQ_MHZ": "240" if chip == "esp32s3" else "160"}, label)
        if dual:
            bus = "OCT" if env == "esp32s3-F16R8" else "QUAD"
            speed = clock if settings is idf else 80
            require(settings, {"CONFIG_SPIRAM": "1", f"CONFIG_SPIRAM_MODE_{bus}": "1",
                               "CONFIG_SPIRAM_MODE_" + ("QUAD" if bus == "OCT" else "OCT"): None,
                               "CONFIG_SPIRAM_SPEED": str(speed), f"CONFIG_SPIRAM_SPEED_{speed}M": "1",
                               f"CONFIG_SPIRAM_SPEED_{80 if speed == 40 else 40}M": None}, label)
            if chip == "esp32":
                require(settings, {"CONFIG_SPIRAM_OCCUPY_HSPI_HOST": "1" if speed == 80 else None}, label)
        elif "CONFIG_SPIRAM" in settings:
            raise ValueError(f"Unexpected {label} PSRAM")
        if env == "esp32s3-F16R8":
            require(settings, {"CONFIG_TINYUSB_ENABLED": "1", "CONFIG_TINYUSB_CDC_ENABLED": "1"}, label)

    # Only exact, checked transitions are accepted. Preserve their old and
    # new values in sdkDiff along with the remaining non-critical menu deltas.
    allowed = {"CONFIG_FREERTOS_IDLE_TASK_STACKSIZE", "CONFIG_ESP_IPC_TASK_STACK_SIZE"}
    if chip == "esp32":
        allowed.update({"CONFIG_SPIRAM_SPEED", "CONFIG_SPIRAM_SPEED_80M", "CONFIG_SPIRAM_SPEED_40M",
                        "CONFIG_SPIRAM_OCCUPY_HSPI_HOST"})
    critical = ("CONFIG_FREERTOS_", "CONFIG_ESP_TASK_WDT", "CONFIG_ESP_WIFI_", "CONFIG_LWIP_",
                "CONFIG_COMPILER_", "CONFIG_SPIRAM", "CONFIG_MBEDTLS_", "CONFIG_ESP_DEFAULT_CPU_FREQ",
                "CONFIG_ARDUINO_LOOP_", "CONFIG_ARDUINO_RUNNING_", "CONFIG_ESP_IPC_", "CONFIG_STDATOMIC_",
                "CONFIG_ESP_MAIN_", "CONFIG_ESP_CONSOLE_", "CONFIG_BOOTLOADER_", "CONFIG_ESP_TIMER_")
    if env == "esp32s3-F16R8":
        critical += ("CONFIG_TINYUSB_",)
    unexpected = [key for key in changes if key.startswith(critical) and key not in allowed]
    if unexpected:
        raise ValueError(f"Critical SDK differences: {unexpected}")
    return dict(board=profile, stockFlashMiB=stock_size, stockFlashMHz=80, imageMode="dio",
                baselineIdleBytes=baseline_idle, baselineIpcBytes=1024,
                cpuDefaultMHz=int(idf["CONFIG_ESP_DEFAULT_CPU_FREQ_MHZ"]),
                cpuArduinoMHz=240 if dual else 160, runtime="NOT_RUN")
