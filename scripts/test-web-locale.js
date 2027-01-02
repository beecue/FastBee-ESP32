'use strict';

const assert = require('node:assert/strict');
const fs = require('node:fs');
const path = require('node:path');
const vm = require('node:vm');
const { catalogs, readCatalog, translateScript, translateHtml, compactLocaleStyle } = require('./web-locale');
const dict = catalogs();

assert.throws(() => readCatalog('{"标题":"a","\\u6807题":"b"}'), /Duplicate/);
assert.throws(() => readCatalog('{"名称":" " }'), /Invalid/);
assert.throws(() => readCatalog('{"名称":"<b>name<\/b>"}'), /Invalid/);
for (const wrong of ['Name', 'Name {user:s}', 'Name {id:d} {id:d}']) {
    assert.throws(() => readCatalog(JSON.stringify({ '名称 {id:d}': wrong })), /placeholder/);
}
assert.throws(() => translateScript('alert("未登记翻译用例")', dict, 'demo.js'), /missing en text/);
assert.throws(() => translateHtml('<button>未登记翻译用例</button>', dict, 'demo.html', 'en'), /missing en text/);
assert.throws(() => translateHtml('<input value="密码">', dict, 'demo.html', 'en'), /unclassified/);

// Only the exact, reviewed root declarations are eligible. A use in a lazy
// module, a template or a second definition is sufficient to keep the name.
const retained = '--slate-800:#1f1f1f;--primary-lighter:#f0f7ff;--text-inverse:#ffffff;--space-3:12px';
const palette = ':root{--gray-8:#595959;--gray-9:#434343;' + retained + '}';
const used = ':root{--gray-8:#595959;' + retained + '}';
assert.equal(compactLocaleStyle(palette, ''), ':root{' + retained + '}');
assert.equal(compactLocaleStyle(palette, 'style.setProperty("--sp-"+key,value)'),
    ':root{' + retained + '}');
for (const consumer of ['.lazy{color:var(--gray-8)}', '<i style="color:var(--gray-8)">', 'const key="--gray-8"']) {
    assert.equal(compactLocaleStyle(palette, consumer), used);
}
for (const dynamic of ['var(--gray-' + '$' + '{n})', 'var(" + name + ")', 'const k="--gray-"+i',
    'root.style.setProperty(name, value)', 'getComputedStyle(root).getPropertyValue(name)',
    'document.styleSheets[0].cssRules', 'var(--gr\\61 y-8)', 'var(&#45;&#45;gray-8)']) {
    assert.equal(compactLocaleStyle(palette, dynamic), palette);
}
const otherTheme = '.dark{--gray-8:black}';
assert.equal(compactLocaleStyle(palette + otherTheme, ''), used + otherTheme);
for (const untouched of [':root{--gray-8:#59595a;--custom:1}', ':root{--gray-8: #595959;--custom:1}',
    ':root{--gray-8:#595959!important;--custom:1}', '.panel{--gray-8:#595959;--custom:1}',
    ':root{--label:";--gray-8:#595959;";--custom:1}', ':root{--gray-8:#595959;--gray-8:#595959}']) {
    assert.equal(compactLocaleStyle(untouched, ''), untouched);
}
const note = '/* 单一中文界面，不显示语言选择器 */';
const css = '<style>\n.a{color:red}\n/* keep */\n.b{color:blue}\n</style>';
for (const eol of ['\n', '\r\n']) {
    const input = css.replace('/* keep */', '    ' + note + eol + '/* keep */');
    const script = '<script>window.__fastbeeAssetVersion = "v1";\n' + note + '\n</script>';
    assert.equal(translateHtml(input + script, dict, 'index.html', 'zh-CN'), css + script);
    assert.equal(translateHtml(input, dict, 'setup.html', 'zh-CN'), input);
    assert.equal(translateHtml(input, dict, 'index.html', 'en'), input);
}

const probe = '({ "摄像头": row.category==="摄像头", name: row.name, msg: ' +
    '\x60用户名: $' + '{row.name}\x60, path: "/api/wifi/status", re: /中文/.source })';
const sample = { row: { category: '摄像头', name: '用户自定义 <&> \x60' } };
const result = vm.runInNewContext(translateScript(probe, dict, 'demo.js'), sample);
assert.equal(result['摄像头'], true);
assert.equal(result.name, sample.row.name);
assert.equal(result.path, '/api/wifi/status');
assert.equal(result.re, '中文');
assert.ok(result.msg.endsWith(sample.row.name) && !result.msg.includes('用户名'));

// Normalization must also work after minification folds a literal and a
// separator together. Values and expressions never cross into the catalog.
const parts = { ...dict, js: new Map(dict.js) };
parts.js.set('重启 前', 'Restart in ');
parts.js.set('秒后', ' seconds');
const countdown = translateScript('"\\n重启\\n 前 " + count + " 秒后\\n"', parts, 'dialog.js');
assert.equal(vm.runInNewContext(countdown, { count: 17 }), '\nRestart in 17 seconds\n');
for (const expression of [
    '"确定要重启设备？将在" + " " + delay + " " + "秒后重启。"',
    '"确定要重启设备？将在 " + delay + " 秒后重启。"'
]) {
    assert.equal(vm.runInNewContext(translateScript(expression, dict, 'device-config.js'), { delay: 3 }),
        'Restart device in 3 seconds?');
}
assert.equal(vm.runInNewContext(translateScript('"设备将在"+delay+"秒后重启，请稍后刷新页面。"',
    dict, 'device-config.js'), { delay: 15 }), 'Device will restart in 15s. Refresh shortly.');
const defaults = 'field.value = h ? "湿度" : "温度"; unit.value = "脉冲"; ' +
    'label.value = ({temperature:"温度", humidity:"湿度", accelX:"加速度", rpm:"转速"})[key]; ' +
    'caption.textContent = "温度"';
const form = { field: {}, unit: {}, label: {}, caption: {}, h: false, key: 'accelX' };
vm.runInNewContext(translateScript(defaults, dict, 'js/modules/periph-exec-sensor.js'), form);
assert.equal(form.field.value, '温度');
assert.equal(form.unit.value, '脉冲');
assert.equal(form.label.value, '加速度');
assert.doesNotMatch(form.caption.textContent, /[\u3400-\u9fff]/);
const channel = translateScript('`<span title="信道 ${i + 1}：${n} 个">`', dict, 'network.js');
assert.equal(vm.runInNewContext(channel, { i: 2, n: 4 }), '<span title="Channel 3: 4 networks">');
assert.equal(translateHtml('<span>个</span>', dict, 'pages/protocol-modbus-rtu.html', 'en'), '<span>pulses</span>');
const hint = '支持 ${periphId.field} 模板（例如 ${dht_01.temperature} / ${adc.voltage}），将从传感器缓存取最新值';
const translatedHint = JSON.parse(translateScript(JSON.stringify(hint), dict, 'periph-exec-form.js'));
assert.deepEqual(translatedHint.match(/\$\{[\w.]+\}/g), hint.match(/\$\{[\w.]+\}/g));
assert.doesNotMatch(translatedHint, /[\u3400-\u9fff]/);

// Evaluate only small, synthetic display expressions. Never run a page or an API
// response. Keep separators around counts, source keys and the in-memory pairing value.
const display = (file, expression, context = {}) => vm.runInNewContext(translateScript(expression, dict, file), context);
const session = { data: { pairing: '[sample]' } };
assert.equal(display('network.js', "'本次配对码 ' + result.data.pairing", { result: session }),
    'Pairing code for this session [sample]');
const counts = { accepted: 19, rejected: 3, badCrc: 2, timeouts: 1, lost: 0, ageMs: 42 };
assert.equal(display('peripheral-io.js', "'读取时有效，接收距读取 ' + f.ageMs + ' ms。发送方身份未验证'", { f: counts }),
    'Valid when read. Frame age 42 ms. Sender identity unverified.');
assert.equal(display('peripheral-io.js',
    "'接纳 ' + f.accepted + '，拒绝 ' + f.rejected + '，校验错误 ' + f.badCrc + '，超时 ' + f.timeouts + '，丢弃 ' + f.lost",
    { f: counts }), 'Accepted 19, rejected 3, CRC errors 2, timeouts 1, dropped 0');
assert.equal(display('protocol-config.js', '`${protocolName} 配置保存成功！`', { protocolName: 'MQTT' }).trimEnd(),
    'MQTT Settings saved!');
const transportLabel = "({ready:'串口已就绪','tx-unknown':'发送结果未知，已停止应答'," +
    "'rx-failed':'接收失败，已停止应答',unavailable:'串口不可用'})[server?.transport] || '串口状态未知'";
const transportLine = "transport + ' · 站号 ' + server.address + ' · ' + server.sourceRef + " +
    "' · ' + label + ' · 采样年龄 ' + age + ' · 值 ' + value";
for (const [state, expected] of [
    ['ready', 'UART ready'], ['tx-unknown', 'Transmission outcome unknown. Replies stopped'],
    ['rx-failed', 'Receive failed. Replies stopped'], ['unavailable', 'UART unavailable'],
    [undefined, 'UART status unknown']
]) {
    const server = { transport: state, address: 7, sourceRef: 'dht1_temperature' };
    const transport = display('protocol-config.js', transportLabel, { server });
    assert.equal(transport, expected);
    assert.equal(display('protocol-config.js', transportLine, { transport, server, label: 'Valid', age: '12 ms', value: 0 }),
        expected + ' · Address 7 · dht1_temperature · Valid · Sample age 12 ms · Value 0');
}
assert.equal(display('feature-config.js', "labels[state] + '。已回到原背景，恢复后请先关闭并保存，再重新启用。'",
    { labels: { SD_BACKGROUND_CHECKSUM: 'Image checksum failed' }, state: 'SD_BACKGROUND_CHECKSUM' }),
    'Image checksum failed. Previous background restored. After fixing the issue, turn this feature off, save, then turn it on again.');
assert.equal(display('feature-config.js', "status + (changed ? ' · 功能状态已变化，请刷新功能配置' : ' · 请先保存开关变更')",
    { status: 'Playing', changed: true }), 'Playing · Feature status changed. Refresh Features.');

const root = path.join(__dirname, '../web-src');
const entries = ['index.html', 'setup.html', 'pages/fullscreen.html', '404.html'];
for (const name of fs.readdirSync(root, { recursive: true })) {
    if (!/\.(html|js)$/.test(name)) continue;
    const file = name.split(path.sep).join('/');
    const source = fs.readFileSync(path.join(root, file), 'utf8');
    assert.doesNotMatch(source, /\bwindow\.t\b|function\s+t\(key,\s*fallback\)|setupLanguage\s*\(|applyLang\s*\(|\bdata-i18n\b|(?:get|set|remove)Item\(['"]language['"]\)/, file);
    if (file.endsWith('.js')) {
        const english = translateScript(source, dict, file);
        if (file === 'modules/runtime/camera.js') {
            assert.match(english, /row\.category === '摄像头'/);
            assert.match(english, /row\.id\.startsWith\(prefix\)/);
            assert.match(english, /"Stop preview"/);
            assert.match(english, /"Retry preview"/);
            assert.match(english, /Disable GB28181 and end the stream\? Settings and password are retained\./);
            assert.match(english, /Enable detection\? The camera will capture frames even when no one is watching\./);
            assert.match(english, /Waiting for a new frame/);
            assert.match(english, /\+ " fps"/);
            assert.equal(vm.runInNewContext(translateScript("rate + ' 帧/秒'", dict, file), { rate: 12.3 }), '12.3 fps');
        }
        if (file === 'modules/runtime/feature-config.js') {
            assert.match(english, /SD_BACKGROUND_CHECKSUM:\s*"Image checksum failed"/);
            assert.match(english, /Waiting for the SD card read and cleanup to finish\. Do not change cards yet\./);
            assert.match(english, /SD card read timed out\. Resources will be released when the pending read returns/);
            assert.match(english, /Audio sent\. Check the speaker\./);
            assert.match(english, /Playback status unknown\. Refresh the status\. Do not start playback again\./);
        }
        if (file === 'modules/runtime/network.js') {
            assert.match(english, /output\.textContent\s*=\s*"Pairing code for this session " \+ result\.data\.pairing/);
            assert.match(english, /Start requested\. Check the advertising status\./);
            assert.match(english, /Saved\. Wi-Fi connection unconfirmed\./);
            assert.match(english, /Resource release unconfirmed\. Do not start again\./);
        }
        if (file === 'modules/runtime/peripheral-io.js') {
            assert.match(english, /Sender identity unverified\./);
            assert.match(english, /Cache unavailable\. Polling stopped\./);
        }
        if (file === 'modules/runtime/peripheral-save.js') {
            assert.match(english, /The payload must fit two bytes starting at the specified offset\./);
        }
        if (file === 'modules/runtime/protocol/protocol-config.js') {
            // The role and register hint are constructed lazily. Keep checking
            // both the translated text and the original protocol value.
            assert.match(english, /new Option\("Read-only slave", ['"]slave['"]\)/);
            assert.match(english, /FC03 or FC04.*high word first.*exception 04.*FC01 or FC02/);
            assert.match(english, /Read-only slave settings do not match the readback/);
            assert.match(english, /Slave settings verified by readback\. Refresh the status to check operation\./);
            assert.match(english, /UART status query busy\. Refresh to retry\./);
            assert.match(english, /Switch in progress\. Refresh shortly\./);
            assert.match(english, /Switch failed\. New operations are blocked/);
            assert.match(english, /Still in master mode\. Check the settings and active role first\./);
            assert.match(english, /transport \+ " · Address " \+ server\.address/);
            assert.match(english, /"Unknown", "Valid", "Stale", "Offline", "Fault"/);
        }
        if (file === 'modules/runtime/device-mcp.js') {
            assert.match(english, /Say the wake word before each question/);
            assert.match(english, /Hold to talk and release to send\. Hands-free requires touchscreen confirmation/);
        }
    } else {
        const english = translateHtml(source, dict, file, 'en');
        if (file === 'index.html') {
            assert.match(english, /id="remember-label">Remember username</);
            assert.match(english, /id="menu-dashboard">Overview</);
            assert.match(english, /id="page-title">Overview</);
            assert.match(english, /id="menu-periph-exec">Automation</);
            assert.match(english, /id="menu-device">System settings</);
        }
        if (file === 'setup.html') {
            assert.match(english, /id="pageSubtitle">Scan for nearby WiFi or enter the network name\.</);
            assert.match(english, /id="loginLink">Sign in to your device</);
        }
        if (file === 'pages/dashboard.html') {
            assert.match(english, /id="monitor-refresh-btn"[^>]*>\s*<span>Refresh all</);
            assert.match(english, /id="monitor-network-details"[^>]*>\s*<summary>Network details and statistics</);
        }
        if (file === 'pages/camera.html') {
            assert.match(english, /<canvas\b[^>]*id="cam-screen"[^>]*aria-label="Live camera feed"/);
            assert.match(english, /id="cam-rate">— fps</);
            assert.match(english, /id="cam-watch"[^>]*disabled[^>]*aria-controls="cam-screen"[^>]*>Start preview</);
            assert.match(english, /Refreshing, hiding, or leaving this page stops only the preview\./);
            assert.match(english, /id="cam-toggle-video"[^>]*>Enable GB28181</);
            assert.match(english, /id="cam-toggle-person"[^>]*>Enable detection</);
        }
        if (file === 'pages/fragments/device-mcp.html') {
            assert.match(english, /id="ai-wake-handsfree"[^>]*hidden disabled[^>]*>Turn off hands-free</);
            assert.match(english, /hold Confirm for 2 seconds/);
            assert.match(english, /Say the wake word before each question/);
            assert.match(english, /A pause sends audio automatically\. Confirm again after restart/);
        }
        if (file === 'pages/features.html') {
            assert.match(english, /Hands-free is off after restart\. Confirm again on the touchscreen/);
            assert.match(english, /data-sd-command="sdplay" disabled>Play once</);
            assert.match(english, /\/fastbee\/music\.wav.*16 kHz mono PCM16.*5 minutes/);
            assert.match(english, /Playback continues when you leave this page\./);
        }
        if (file === 'pages/network.html') {
            assert.match(english, /WPA2 or WPA3.*12 bytes.*120 seconds.*45 seconds.*only after connecting/);
            assert.match(english, /<output id="ble-prov-pairing"[^>]*aria-live="polite"><\/output>/);
        }
        if (file === 'pages/fragments/protocol-modbus-rtu.html') {
            assert.match(english, /id="rtu-slave-source"[^>]*placeholder="e\.g\. dht1_temperature"[^>]*disabled/);
            assert.match(english, /id="rtu-slave-gate" role="status"/);
        }
        if (file === 'pages/peripheral-modals.html') {
            assert.match(english, /value="2">LoRa transparent mode · T1 temperature \(receive only\)</);
            assert.match(english, /CRC-16\/CCITT-FALSE, high byte first.*frame:0102/);
            assert.match(english, /changing nodes.*higher than any used on this device.*Batch numbers cannot wrap\./);
            assert.match(english, /A checksum cannot authenticate the sender\./);
        }
        if (entries.includes(file)) assert.ok(english.includes('<html lang="en"'), file);
        assert.equal((english.match(/<script\b/g) || []).length, (source.match(/<script\b/g) || []).length, file);
    }
}
console.log('Web locale catalogs, markup, scripts, data boundaries and invalid inputs OK');
