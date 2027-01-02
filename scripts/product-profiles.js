'use strict';

// These opt-in candidates only subtract features. No new shipping identities.
const retain = Object.freeze({
    'esp32c3-F4R0': ['ds18b20'],
    'esp32c6-F4R0': ['i2cSensors', 'ioExpander'],
    'esp32c6-F8R0': ['modbus', 'i2cSensors'],
    'esp32-F4R0': ['modbus', 'ds18b20'],
    'esp32-F8R0': ['modbus', 'ioExpander', 'deviceControl'],
    'esp32-F8R8': ['modbus', 'i2cSensors', 'ioExpander', 'ruleScript', 'deviceControl'],
    'esp32s3-F8R0': ['screenPanel', 'lcd', 'i2cSensors', 'modbus', 'deviceControl'],
    'esp32s3-F8R8': ['screenPanel', 'lcd', 'i2cSensors', 'ioExpander', 'deviceControl'],
    'esp32s3-F16R0': ['modbus', 'i2cSensors', 'ruleScript', 'deviceControl'],
    'esp32s3-F16R8': ['screenPanel', 'lcd', 'lcdGb2312', 'i2cSensors', 'modbus', 'ruleScript', 'deviceControl']
});

const developmentRetain = Object.freeze({'esp32s3-F4R0': ['ds18b20', 'i2cSensors']});
const previewMacro = 'FASTBEE_ENABLE_ROBOT_PREVIEW';
const consoleMacro = 'FASTBEE_ENABLE_ROBOT_CONSOLE';
const developmentMacro = 'FASTBEE_ROBOT_DEVELOPMENT';
const targets = ['esp32s3-F8R0', 'esp32s3-F8R8', 'esp32s3-F16R0', 'esp32s3-F16R8'];
const profileMacro = 'FASTBEE_ROBOT_PROFILE';
// Accessible only through the separate F4 control configuration. Do not
// expose these targets to the production selector or its derived flags.
const controlProfiles = new Map([['esp32s3-F4R0-ros', '5'], ['esp32s3-F4R2-ros', '6']]);
const controlModules = Object.freeze([
    'dcMotor', 'pcnt', 'pidControl', 'motorClosedLoop', 'chassis', 'odometry', 'imuIcm42670p',
    'robotBattery', 'lidarMs200', 'microRos', 'microRosUdp', 'microRosScalar', 'microRosOdometry'
]);

function controlSelection(environment, mode) {
    if (mode === 'compact') return controlModules;
    if (environment !== 'esp32s3-F4R2-ros' || !['vehicle', 'vehicle-no-scan', 'vehicle-serial'].includes(mode))
        throw new Error('整车组合仅限 F4R2 独立开发目标');
    const modules = mode === 'vehicle-serial' ?
        controlModules.map(key => key === 'microRosUdp' ? 'microRosSerial' : key) : controlModules;
    return [...modules, 'microRosMotion', 'microRosSensors',
        ...(mode === 'vehicle' ? ['lidarFullScan', 'microRosScan'] : [])];
}

// Compile selections do not each consume a runtime feature slot. Keep these
// out of the recommended capabilities and the unrelated device extension set.
const macros = Object.freeze({
    dcMotor: 'FASTBEE_ENABLE_DC_MOTOR',
    pcnt: 'FASTBEE_ENABLE_PCNT',
    pidControl: 'FASTBEE_ENABLE_PID_CONTROL',
    motorClosedLoop: 'FASTBEE_ENABLE_MOTOR_CLOSED_LOOP',
    imuIcm42670p: 'FASTBEE_ENABLE_IMU_ICM42670P',
    robotBattery: 'FASTBEE_ENABLE_ROBOT_BATTERY',
    lidarMs200: 'FASTBEE_ENABLE_LIDAR_MS200',
    lidarFullScan: 'FASTBEE_ENABLE_LIDAR_FULL_SCAN',
    chassis: 'FASTBEE_ENABLE_CHASSIS',
    odometry: 'FASTBEE_ENABLE_ODOMETRY',
    microRos: 'FASTBEE_ENABLE_MICRO_ROS',
    microRosUdp: 'FASTBEE_ENABLE_MICRO_ROS_UDP',
    microRosSerial: 'FASTBEE_ENABLE_MICRO_ROS_SERIAL',
    microRosScalar: 'FASTBEE_ENABLE_MICRO_ROS_SCALAR',
    microRosMotion: 'FASTBEE_ENABLE_MICRO_ROS_MOTION',
    microRosSensors: 'FASTBEE_ENABLE_MICRO_ROS_SENSORS',
    microRosOdometry: 'FASTBEE_ENABLE_MICRO_ROS_ODOMETRY',
    microRosScan: 'FASTBEE_ENABLE_MICRO_ROS_SCAN'
});
const keys = Object.keys(macros);
const rosGroups = ['microRosScalar', 'microRosMotion', 'microRosSensors', 'microRosOdometry', 'microRosScan'];
const requires = {
    motorClosedLoop: ['dcMotor', 'pcnt', 'pidControl'],
    lidarFullScan: ['lidarMs200'],
    chassis: ['dcMotor'],
    odometry: ['chassis', 'pcnt'],
    microRosMotion: ['chassis'],
    microRosSensors: ['imuIcm42670p'],
    microRosOdometry: ['odometry'],
    microRosScan: ['lidarFullScan']
};
const reserved = /^FASTBEE_(?:ROBOT|ENABLE_(?:ROBOT|MICRO_?ROS|DC_MOTOR|PCNT|MCPWM|PID_CONTROL|MOTOR_CLOSED_LOOP|IMU_|LIDAR|CHASSIS|ODOMETRY))/;
const allowed = new Set([previewMacro, consoleMacro, developmentMacro, profileMacro, ...Object.values(macros)]);

function supports(environment, key) {
    if (!targets.includes(environment) || (key !== 'robotPreview' && !keys.includes(key))) return false;
    if (key.startsWith('microRos')) return environment === 'esp32s3-F16R8';
    return key !== 'lidarFullScan' || environment.endsWith('R8');
}

function derivedFlags(enabled, environment) {
    const flags = {};
    if (enabled.some(key => keys.includes(key))) {
        flags[consoleMacro] = '1';
        if (!enabled.includes('robotPreview')) flags[previewMacro] = '1';
        if (enabled.includes('microRos')) flags[developmentMacro] = '1';
    }
    if (flags[consoleMacro] || enabled.includes('robotPreview'))
        flags[profileMacro] = String(targets.indexOf(environment) + 1);
    return flags;
}

function validateRobot(flags, definitions, environment, caps) {
    const control = controlProfiles.get(environment);
    const seen = new Set();
    for (const flag of flags) {
        const name = flag.trim().replace(/^-[DU]\s*/, '');
        if (!reserved.test(name)) {
            if (flag.includes('FASTBEE_') && /[,\s]/.test(flag) &&
                flag.split(/[,\s]+/).some(token => reserved.test(token.replace(/^-[DU]/, ''))))
                throw new Error('未准入合并或转发的机器人开关');
            continue;
        }
        const key = name.split('=')[0];
        if (!allowed.has(key) || flag.trim() !== '-D' + key + '=' + definitions[key] ||
            !(key === profileMacro ? /^[1-6]$/ : /^[01]$/).test(definitions[key]))
            throw new Error('未准入或非法机器人编译开关 ' + key);
        if (seen.has(key)) throw new Error('机器人开关重复 ' + key);
        seen.add(key);
    }
    if (!seen.size && !control) return;
    const chosen = keys.filter(key => definitions[macros[key]] === '1');
    const consoleOn = definitions[consoleMacro] === '1';
    const value = definitions[previewMacro];
    const profile = definitions[profileMacro];
    const expected = control && controlSelection(environment, !chosen.includes('microRosMotion') ? 'compact' :
        chosen.includes('microRosSerial') ? 'vehicle-serial' :
        chosen.includes('microRosScan') ? 'vehicle' : 'vehicle-no-scan');
    if (control && (profile !== control || chosen.length !== expected.length ||
        !expected.every(key => chosen.includes(key)) ||
        !caps.apMode || !caps.sensorDriver || !caps.i2cSensors || !caps.gpio || caps.ota ||
        definitions.FASTBEE_ENABLE_OTA_FS !== '0' || definitions.FASTBEE_ENABLE_OTA !== '0'))
        throw new Error('F4 机器人开发固件须保留完整控制台、传感器和对应的通信组合，并禁用 OTA');
    if (consoleOn !== Boolean(chosen.length) || (consoleOn && value !== '1') ||
        (definitions[developmentMacro] === '1') !== chosen.includes('microRos'))
        throw new Error('未准入机器人组合，请通过 configure:features 选择定制模块');
    if ((value === undefined || value === '0') && profile === undefined) return;
    const id = control || targets.indexOf(environment) + 1;
    const psram = control ? control === '6' : environment.endsWith('R8');
    const ramFlags = flags.filter(f => /^-[DU]BOARD_HAS_PSRAM(?:=|$)/.test(f));
    if (!id || value !== '1' || profile !== String(id) || definitions.FASTBEE_CUSTOM_FEATURES !== '1' ||
        definitions.FASTBEE_USE_PSRAM !== (psram ? '1' : '0') ||
        (psram ? ramFlags.length !== 1 || ramFlags[0] !== '-DBOARD_HAS_PSRAM' : ramFlags.length !== 0) ||
        definitions.FASTBEE_EXT_PROFILE !== undefined ||
        Object.keys(definitions).some(k => k.startsWith('CONFIG_IDF_TARGET_') &&
            (k !== 'CONFIG_IDF_TARGET_ESP32S3' || definitions[k] !== '1')) ||
        Object.keys(definitions).some(k => k.startsWith('FASTBEE_BOARD_') && definitions[k] !== '0') ||
        !['WEB_SERVER', 'WEB_STATIC', 'WEB_API', 'AUTH', 'SESSION', 'PERIPH_EXEC']
            .every(k => definitions['FASTBEE_ENABLE_' + k] === '1') ||
        ['camera', 'audio', 'voiceChat', 'wifiCsi', 'espNow'].some(k => caps[k]))
        throw new Error('机器人功能仅限已匹配的通用 S3 定制环境，须保留认证与 Web');
    caps.robotPreview = true;
    if (!consoleOn) return;
    for (const key of chosen) {
        if (!control && !supports(environment, key)) throw new Error(environment + ' 未准入 ' + key);
        if (key.startsWith('microRos') && !chosen.includes('microRos'))
            throw new Error(key + ' 依赖 microRos');
        for (const dependency of requires[key] || []) {
            if (!chosen.includes(dependency)) throw new Error(key + ' 依赖 ' + dependency);
        }
    }
    if (environment === 'esp32s3-F8R8' && chosen.includes('lidarFullScan') && chosen.length !== 2)
        throw new Error('esp32s3-F8R8 整帧首轮仅单测 lidarMs200,lidarFullScan');
    if (chosen.includes('microRos')) {
        if (chosen.includes('microRosUdp') === chosen.includes('microRosSerial'))
            throw new Error('microRos 必须且只能选择一种传输 microRosUdp 或 microRosSerial');
        if (!rosGroups.some(group => chosen.includes(group)))
            throw new Error('microRos 至少选择一个消息组 ' + rosGroups.join(', '));
    }
    caps.robotConsole = true;
    for (const key of chosen) caps[key] = true;
}

module.exports = { retain, developmentRetain, targets, previewMacro, consoleMacro, developmentMacro, profileMacro,
    controlProfiles, controlModules, controlSelection,
    macros, keys, reserved, supports, derivedFlags, validateRobot };

// Both Python builders pass resolved flags through stdin. No files or network.
if (require.main === module) {
    const flags = JSON.parse(require('node:fs').readFileSync(0, 'utf8'));
    require('./web-profile').capabilitiesFromBuildFlags(flags, process.argv[2]);
}
