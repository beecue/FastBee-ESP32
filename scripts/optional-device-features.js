'use strict';

// These are explicit opt-ins. Never change the standard Web profiles or their hashes.
const targets = Object.freeze({
    'esp32-F8R0': 1,
    'esp32s3-F8R8': 2,
    'esp32s3-F16R8': 3
});
const macros = Object.freeze({
    modbusSlave: 'FASTBEE_MODBUS_SLAVE_ENABLE',
    uartFrames: 'FASTBEE_ENABLE_UART_FRAMES',
    loraUart: 'FASTBEE_ENABLE_LORA_UART',
    sdBackground: 'FASTBEE_ENABLE_SD_BACKGROUND',
    sdAudio: 'FASTBEE_ENABLE_SD_AUDIO',
    ble: 'FASTBEE_ENABLE_BLE'
});
const keys = Object.keys(macros);
const targetFlag = 'FASTBEE_EXT_PROFILE';
const defaultOff = ['modbusSlave', 'ble'];
function supports(environment, key) {
    if (!Object.hasOwn(targets, environment)) return false;
    if (key === 'sdAudio' || key === 'sdBackground') return targets[environment] >= 2;
    if (key === 'uartFrames' || key === 'loraUart') return targets[environment] !== 2;
    return targets[environment] === 3;
}
function validate(defines, environment, capabilities) {
    const chosen = keys.filter(key => defines[macros[key]] === '1');
    for (const key of keys) {
        const value = defines[macros[key]];
        if (value !== undefined && value !== '0' && value !== '1') throw new Error('非法编译开关 ' + key);
    }
    if (!chosen.length && defines[targetFlag] === undefined) return;
    if (!chosen.length || !Object.hasOwn(targets, environment) ||
        defines[targetFlag] !== String(targets[environment]) || defines.FASTBEE_CUSTOM_FEATURES !== '1' ||
        !['WEB_SERVER','WEB_API','WEB_STATIC','AUTH','SESSION'].every(k => defines['FASTBEE_ENABLE_' + k] === '1') ||
        Object.keys(defines).some(n => n.startsWith('FASTBEE_BOARD_') && defines[n] !== '0') ||
        ['WIFI_CSI','ESP_NOW','CAMERA','AUDIO','VOICE_CHAT'].some(k => defines['FASTBEE_ENABLE_' + k] === '1') ||
        defines.FASTBEE_USE_PSRAM !== (targets[environment] === 1 ? '0' : '1'))
        throw new Error('设备扩展要求独立通用板、原有容量、认证和完整 Web 构建');
    const families = new Set();
    if (chosen.length > 2) throw new Error('功能配置仅余两个位置，请分开定制 Modbus 从站和 LoRa');
    for (const key of chosen) {
        if (!supports(environment,key)) throw new Error(environment + ' 未准入 ' + key);
        families.add(key === 'ble' ? 'ble' : key.startsWith('sd') ? 'media' : 'protocol');
        if (families.size !== 1) throw new Error('BLE、SD 媒体和协议分开定制，不可混编');
        if (key === 'loraUart' && !chosen.includes('uartFrames')) throw new Error('loraUart 依赖 uartFrames');
        if (key === 'modbusSlave' && !capabilities.modbus) throw new Error('modbusSlave 依赖 modbus');
        if (families.has('protocol') && !capabilities.periphExec) throw new Error('协议扩展依赖 periphExec');
        if (key === 'sdBackground' && (!capabilities.screenPanel || defines.FASTBEE_ENABLE_SCREEN_UI !== '1'))
            throw new Error('sdBackground 依赖 screenPanel 和屏幕设计器');
        if (key === 'sdAudio') {
            const pins = ['BCLK','WS','DOUT'].map(k => defines['FASTBEE_SD_I2S_' + k]);
            if (new Set(pins).size !== pins.length || pins.some(n => !/^(?:[124567]|1[4-8]|21|47)$/.test(n)))
                throw new Error('sdAudio 需在该环境显式指定三个不同且可用的 I2S 输出引脚');
        }
        capabilities[key] = true;
    }
}

// Existing device diagnostics predate the capability flags. Standalone consumers
// without a compiled profile retain the full viewer and its handlers.
const diagnostics = ['rfid', 'ds1302', 'lcd1602'];

// Retain line endings outside an opt-in block. Invalid pairs never fall through to a public bundle.
function selectSource(text, caps) {
    if (!text.includes('ext:')) return text;
    if (text.includes('ext:robotAxes'))
        caps = {...caps, robotAxes: !!(caps.dcMotor || caps.pcnt || caps.pidControl)};
    if (text.includes('ext:robotMulti'))
        caps = {...caps, robotMulti: caps.microRos === true &&
            [caps.microRosMotion, caps.microRosSensors, caps.microRosScan].includes(true)};
    if (text.includes('ext:robotBoard'))
        caps = {...caps, robotBoard: caps.chassis === true && !caps.screenPanel};
    let open, output = '';
    for (const line of text.split(/(?<=\n)/)) {
        const m = line.trim().match(/^(\/\*|<!--) ext:([A-Za-z][A-Za-z0-9]*):(start|end) (\*\/|-->)$/);
        if (!m) {
            if (/^\s*(?:\/\*|<!--)\s*ext:/.test(line)) throw new Error('无效扩展标记');
            if (!open || open.keep) output += line;
            continue;
        }
        const [, style, key, action, close] = m;
        const diagnostic = diagnostics.includes(key);
        if ((!diagnostic && !Object.hasOwn(macros,key) && !['robotPreview', 'robotConsole', 'microRos', 'chassis',
            'robotAxes', 'robotMulti', 'robotBoard', 'pcnt', 'dcMotor', 'pidControl'].includes(key)) ||
            (style === '/*') !== (close === '*/'))
            throw new Error('未知扩展标记 ' + key);
        if (action === 'start') {
            if (open) throw new Error('扩展标记不可嵌套');
            open = {key, style, keep: caps[key] === true || (diagnostic && caps[key] === undefined)};
        } else {
            if (!open || open.key !== key || open.style !== style) throw new Error('扩展标记不匹配');
            open = null;
        }
    }
    if (open) throw new Error('缺少扩展结束标记');
    return output;
}
module.exports = { targets, targetFlag, macros, keys, defaultOff, supports, validate, selectSource };
