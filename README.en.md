[Simplified Chinese](./README.md) | [English](./README.en.md)

# FastBee-ESP32

> Zero-code Web IoT firmware for the ESP32 family. After flashing, configure networking, peripherals, protocols, and automation rules from a browser.

[![License: AGPL-3.0](https://img.shields.io/badge/License-AGPL%203.0-blue.svg)](LICENSE)

[Quick start](#quick-start) · [Release environments](#release-environments) · [Device examples](docs/examples/README.md) · [Development and testing](scripts/README.md) · [Source](https://gitee.com/beecue/fastbee-esp32) · [CI](.github/workflows/ci.yml)

## Onboarding and AI-assisted configuration

Start with the [onboarding wizard](https://www.fastbee.cn/doc/en/device-onboarding.html) for a new board. Serial WiFi provisioning requires a ready response during the startup window. Before upgrading a configured board, back up its settings and check the chip, memory, partitions and active application slot.

All ten standard builds include **Device Configuration → MCP Configuration**. Keep device management open while pairing with the [Hardware AI Assistant](https://www.fastbee.cn/doc/en/ai-assistant.html). Check the device number, preview changes and verify the readback. All ten builds use online chat only. Never paste pairing codes or passwords into a chat.

## Capabilities

- **Browser management**: local Web console for device status, networking, peripherals, protocols, logs, and configuration backup.
- **Networking**: every release target supports WiFi AP/STA. Selected ESP32 and ESP32-S3 targets also support W5500 Ethernet and EC801E-CN cellular when the hardware is present and the feature is enabled.
- **Peripherals**: GPIO, ADC/PWM, DHT, DS18B20, AHT20, SHT31, BH1750, BMP280, MPU6050, OLED, LCD1602, TM1637, NeoPixel, servos, stepper motors, RFID, infrared, 433 MHz RF, and Modbus devices.
- **Local automation**: platform, timer, event, and polling triggers with GPIO, display, motor, Modbus, script, and reporting actions.
- **The screen designer** lets you arrange pages, bind data and preview layouts in the browser on supported builds. Previewing a layout sends no commands to hardware. Verify touch input and physical outputs on the matching board.
- **Maintenance**: authentication, health monitoring, low-memory protection, SSE updates, configuration transfer, and OTA on A/B-partition targets.

The release firmware exposes **MQTT/MQTTS and Modbus RTU master** as device communication protocols. The management Web server, HTTP NTP, and HTTP OTA are not a generic HTTP telemetry protocol; raw TCP, Modbus TCP, CoAP, and a generic outbound HTTP client are not release capabilities.

## Runtime Model

Release targets share the `unified_flags` feature baseline. Hardware-dependent capabilities such as OTA, Ethernet, cellular, and infrared can still be overridden or compiled out per environment. Runtime configuration and memory protection then decide whether a compiled feature is active.

## Release Environments

Build environments are defined by [`platformio.ini`](platformio.ini); the merged-image list is maintained in FastBee-doc at `docs/device/fim/manifest.json` (see the release-sync guidance in `AGENTS.md`):

| Environment | Chip | Flash | PSRAM | OTA |
| --- | --- | ---: | ---: | :---: |
| `esp32-F4R0` | ESP32 | 4MB | None | No |
| `esp32-F8R0` | ESP32 | 8MB | None | Yes |
| `esp32-F8R8` | ESP32 | 8MB | 8MB | Yes |
| `esp32c3-F4R0` | ESP32-C3 | 4MB | None | No |
| `esp32c6-F4R0` | ESP32-C6 | 4MB | None | No |
| `esp32c6-F8R0` | ESP32-C6 | 8MB | None | Yes |
| `esp32s3-F8R0` | ESP32-S3 | 8MB | None | Yes |
| `esp32s3-F8R8` | ESP32-S3 | 8MB | 8MB | Yes |
| `esp32s3-F16R0` | ESP32-S3 | 16MB | None | Yes |
| `esp32s3-F16R8` | ESP32-S3 | 16MB | 8MB | Yes |

`F` and `R` identify Flash and PSRAM capacity. `R0` means no PSRAM. The standard release matrix has ten environments and no longer uses `F8R4`.

The separate development target `esp32s3-F4R0` provides the local configuration UI for a 4 MiB S3 without PSRAM. The [standalone serial telemetry builds](docs/robot-micro-ros-build.md) `esp32s3-F4R0-ros` and `esp32s3-F4R2-ros` require their own hardware review. All three are excluded from the release and online flashing lists.

The naming scheme covers five chip families and twelve environments. Two ESP32-P4 targets await board validation. Hiwonder P4+C5 maps to `esp32p4-F16R32`. Waveshare 7B and 7B-C map to `esp32p4-F32R32` with separate hardware profiles. Check the actual memory capacity on other P4+C6 boards. OSPTek 4 Pro uses `esp32s3-F16R8` with the `osptek-touch-lcd-4-pro` profile. Legacy names retain their image restrictions. Verify the board revision, memory bus, partitions and drivers before flashing.

The 4MB environments use a single application partition and cannot perform OTA. The 8MB and 16MB environments use A/B application partitions. Ethernet and cellular are compiled out of `esp32-F4R0`, `esp32c3-F4R0`, `esp32c6-F4R0`, and `esp32c6-F8R0`; other targets still require compatible hardware and runtime activation.

## Quick Start

### Online Flashing

**Upgrading a configured device?** Follow the [backup and upgrade instructions](#build-and-flash-from-source) first. A factory image includes the filesystem and can overwrite existing settings.

For a new device, open the [online flasher](https://www.fastbee.cn/doc/en/esp32-flasher.html), select a merged image that matches the chip, Flash, PSRAM and board profile, and flash it at address `0x0`.

### Build and Flash from Source

ESP-IDF 5.5.4 with Arduino ESP32 3.3.8 as a component is the default firmware build and deployment path. All ten environments share the same application sources. After preparing the dependencies, run `npm run test:firmware -- esp32-F4R0` to build, compare against the same-source PlatformIO reference, and archive the verified images. Use `npm run test:firmware:pio -- esp32-F4R0` to build with PlatformIO explicitly. To upgrade a configured device, use the same-device backup and readback workflow in the [build and deployment guide](scripts/README.md#08g-esp-idf-混合构建与同源对照).

Install Node.js 20+, Python 3.11+, and the pinned SDKs and tools from the build guide. Run `npm ci` in the repository root to install the dependencies used to generate `data/www/*.gz`.

```powershell
# After the first clone or any package-lock.json change: install web build dependencies
npm ci

# Preview recommended and current build options without modifying platformio.ini
npm run configure:features -- esp32s3-F8R8

# Build only
powershell -ExecutionPolicy Bypass -File scripts\deploy.ps1 -Env esp32s3-F8R8 -BuildOnly
```

**Before upgrading a configured device**, verify its identity, Flash, PSRAM, partition table and active OTA slot. Save and verify a complete Flash backup from that same device. The in-place workflow requires a matching partition layout and preserves the device's configuration and non-Web files.

| Flash | Layout changes to check |
| --- | --- |
| 4MB | The app0 size changes from `0x330000` to `0x340000`. LittleFS starts at `0x350000` and holds 704 KiB. |
| 8MB | The app1 offset moves from `0x390000` to `0x3B0000`. LittleFS moves from `0x710000` to `0x750000` and shrinks from 960 KiB to 704 KiB. |

For a layout change, use the full migration workflow and verify the restored data. `-SkipFs` skips the filesystem write only. It cannot migrate a partition or guarantee recovery. See the [partition tables](partitions/README.md).

For a matching layout, replace the placeholders with the verified target and backup values.

```powershell
powershell -ExecutionPolicy Bypass -File scripts\deploy.ps1 -Env "<env>" -Port "<serial-port>" `
  -FieldBackup "<same-device-backup.bin>" -ExpectedBackupSha256 "<backup-sha256>" `
  -ExpectedMacSha256 "<mac-sha256>" -ExpectedPsramMiB <measured-psram-mib>
```

Compute the MAC digest from the six raw MAC bytes. Use `-Monitor` to open the serial monitor, `-SkipFirmware` for a Web-only update, or `-SkipFs` for an application-only update.

### First-Boot Configuration

1. On first boot, the device starts an AP. When `apSSID` is empty, the SSID is `<device-name>-<first-6-chip-id>`; a factory reset uses `fastbee-ap`. The default AP password is `admin123`.
2. Connect to the AP and open `http://192.168.4.1`.
3. Sign in with `admin / admin123` and change the password immediately.
4. Enter local WiFi credentials on **Network Settings**, save, and reconnect through the assigned STA address or `http://fastbee.local`.
5. Enable only the required features, then configure peripherals, MQTT/Modbus, and execution rules.

### Optional: MCP and Device AI

1. All ten release targets provide **Device Configuration → MCP Configuration** through the compiled `mcpConfigBridge`. The old AI workspace and the `aiAssistant` runtime switch have been removed.
2. Sign in to the device and open the online assistant from the MCP tab. If you started in the onboarding wizard, your click can pass the pairing details back to the verified wizard window once. For manual pairing, enter the device ID and current code in the pairing form. Keep codes out of chat, URLs, logs and browser storage.
3. Keep the device management page open. Self-service sessions stay connected when you switch tabs. Other sessions require explicit permission for background access per session. Leaving the page, going offline, revoking access or reaching expiry stops the connector. Check the current state before retrying any change.
4. Verify the wiring, drivers and bindings, then review and confirm the proposed changes. Read back the saved configuration and check rule execution and physical outputs separately.
5. Standard builds omit local conversation jobs, model configuration and mode switching. Upgrades retain legacy settings. See the [device AI contract](docs/ai-mcp-tool-contract.md).

The configuration bridge also covers screen panels, weather, IR/RF keys, SD recording, and non-secret network and AI fields. Passwords, API keys, and other secrets are entered only on same-origin device pages and sent directly to the device. Modbus mappings support 64-bit data types (uint64/int64/float64), and MQTT topic type 6 reuses the OTA command channel (`/fetch/upgrade/set|reply`). OTA, restart, factory reset, account changes, and high-risk outputs are separate maintenance operations requiring one-time human confirmation within 120 seconds; neither the model nor ordinary configuration flows can execute them. OTA images are uploaded directly from a local browser file and checked for size and SHA-256. Real-device, real-broker, and long-term stability validation of these capabilities remains pending.

Do not commit real WiFi passwords, broker credentials, tokens, or production network settings. Inject local values during deployment.

## Feature Activation

Use the [build options guide](scripts/README.md#两级功能选择) to select firmware and Web features for your target. `configure:features` previews changes by default. Only `--write` updates the selected environment. See [optional extensions](docs/optional-device-features.md) for custom builds with SD media, a read-only Modbus slave, serial forwarding or BLE provisioning. Disabling a feature at runtime does not reduce the size of the firmware image.

`features.json` stores the complete user-requested feature state. The Web and local-domain services are enabled by default. Other optional runtime features start disabled. The MCP tab depends on compile-time support. The factory MCP endpoint is `https://ca.fastbee.cn`, with no token, pairing code, model key, or device credential embedded. Targets without local AI keep using the MCP configuration bridge or an external MCP client and must not be reported as having local AI. A legacy sparse file is preserved and expanded once on first load. A feature is active only when the relevant conditions remain true:

```text
compiled
  AND userEnabled
  AND budgetPassed
  AND NOT runtimeDisabled
```

Features that require networking or another feature must also wait for network readiness and satisfy their dependency. MQTTS depends on MQTT, command scripts depend on rule scripts, and the GB2312 font depends on LCD support.

Core navigation such as **Device Config** remains visible. Optional entries including Device Control, Rule Scripts, Device Logs, and User Management are shown only while their corresponding feature is `active`. Inspect `/api/features/status` for compile/user state and `/api/system/status` for effective runtime state.

## Configuration Files

Runtime configuration lives under LittleFS `/config/`:

| File | Purpose |
| --- | --- |
| `device.json` | Device identity, NTP, timezone, log level and the nested `ai` configuration |
| `network.json` | WiFi AP/STA, static IP, a custom local domain, Ethernet, and cellular settings |
| `protocol.json` | MQTT, MQTTS, and Modbus RTU settings |
| `peripherals.json` | Peripheral types, pins, and parameters |
| `periph_exec.json` | Triggers, conditions, and actions |
| `features.json` | Complete requested runtime feature state |
| `rule_scripts.json` | Optional rule scripts |
| `users.json` / `auth.json` | Users, password hashes, and authentication policy |

Prefer the Web configuration export/import workflow for backups.

The [device library](docs/examples/README.md) includes seven sanitized examples and optional extensions. Run `node scripts/device-config-parts.js esp32c3-oled` to preview the C3 base configuration offline. The preview is for review only and cannot be imported into a device. Check the [board index](docs/README.md) for wiring, sources and deployment limits. Keep backups private and restore them only to the original device.

`data/config/` is reserved for the factory template: no device identity, no STA/MQTT credentials, and no peripherals or rules enabled by default. It must not be used as a live-device backup; `npm test` enforces this boundary.

## Validation

For browser tests, run `npm ci --prefix test/browser` and `npx --prefix test/browser playwright install chromium` once. Serialize host tests, Web builds and firmware builds with the [shared build lock](AGENTS.md#构建与共享资源). Acquire the lock before running `npm test` directly and release it afterwards.
Choose the test layer that matches the change. `npm test` is the fast daily gate; C++, build flags, dependencies, partitions, and drivers also require the deeper layers below.

| Scope | Command | Use when |
| --- | --- | --- |
| Fast host gate | `npm test` | Documentation, Web, configuration, scripts, and source contracts |
| Native C++ regression | `npm run test:regression` | Core logic, memory policy, peripheral, or protocol changes |
| One firmware target | `npm run test:firmware -- <environment>` | Chip flags, libraries, partitions, or drivers change |
| Browser test collection | `npm run test:e2e:collect` | Parse every Playwright test without contacting a device |
| Offline browser regression | `npm run test:e2e:offline` | Exercise key flows on a local simulator. Hardware validation is separate. |

GitHub Actions samples `esp32-F4R0` and `esp32s3-F16R8` by default. Enable `full_matrix` on a manual run before release. Device smoke and browser tests require an explicit STA address.

```powershell
# Static checks, native tests, all 10 environments, and firmware artifacts
powershell -ExecutionPolicy Bypass -Command ".\scripts\test-all.ps1 -Checks static,native,build,artifacts"

# Device API smoke and paced checks of 16 public pages plus 4 critical scripts
powershell -ExecutionPolicy Bypass -File scripts\smoke-test-device.ps1 -BaseUrl http://<device-sta-ip> -Profile unified -RequireNetworkConnected
powershell -ExecutionPolicy Bypass -File scripts\device-web-smoke.ps1 -BaseUrl http://<device-sta-ip> -Rounds 2 -DelayMs 1000 -TimeoutSec 15 -MaxElapsedMs 5000

# Five-device bench: copy the example and replace its lab addresses and ports first
powershell -ExecutionPolicy Bypass -File scripts\run-device-fleet-tests.ps1 -DeviceConfig <local-fleet-config.json> -BrowserTests:$false
```

The default `test-all.ps1` run performs static, host and native checks and samples two firmware builds. Select affected environments explicitly for daily testing. Before release use `npm run test:firmware -- --all` or `-AllEnvironments` for the full admitted matrix. Use `-Framework pio -SkipFs` for a PlatformIO firmware-only build. Device checks require an explicit STA URL and the `unified` profile. Verify the installed filesystem and configuration, migration, and reboot recovery on the device.

## Project Structure

```text
src/              Firmware source
web-src/          Web frontend source
data/config/      LittleFS default configuration
data/www/         Generated Web assets, except for source files assets/logo.png and assets/favicon.ico
docs/examples/    Sanitized device configurations, screen layouts and peripheral examples
examples/         ESP-NOW example and JC1060 board validation projects
partitions/       4MB, 8MB, and 16MB partition tables
scripts/          Build, deployment, and test tools
test/             Native, device API, and browser tests
```

## Documentation

- [Generated build and Web capability matrix](docs/generated-build-capabilities.md)
- [FastBee-ESP32 documentation](https://www.fastbee.cn/doc/en/device/)
- [Quick start](https://www.fastbee.cn/doc/en/device/v2/getting-started/quick-start.html)
- [User manual](https://www.fastbee.cn/doc/en/device/v2/getting-started/user-manual.html)
- [Peripheral reference](https://www.fastbee.cn/doc/en/device/v2/peripherals/)
- [MQTT and Modbus](https://www.fastbee.cn/doc/en/device/v2/protocols/)
- [OTA upgrades](https://www.fastbee.cn/doc/en/device/v2/deploy/ota-upgrade.html)
- [Build configuration](https://www.fastbee.cn/doc/en/device/v2/dev/build-config.html)
- [Testing and release validation](https://www.fastbee.cn/doc/en/device/v2/deploy/testing.html)

## License

FastBee-ESP32 is licensed under [AGPL-3.0](LICENSE).
