'use strict';

// Only these reviewed unittest methods can earn offline credit. Some methods run
// a C++ binary covering both positive and fault cases; others require several tests.
const fs = require('node:fs');
const path = require('node:path');
const assert = require('node:assert/strict');
const crypto = require('node:crypto');
const { drivers } = require('./driver-inventory-catalog');
const { hash, normalize } = require('./generate-build-capabilities');
const root = path.resolve(__dirname,'..');
const scenarios = {
    UART:'real_generic_setup_teardown_and_read_lookup generation_exclusion_cross_translation_unit_and_eight_threads',
    I2C:'real_manager_concurrency_and_leases',
    SPI:'production_named_ownership_and_manager_io',
    GPIO_IN:'real_sampler_and_source_cooldown',
    GPIO_OUT:'gpio_lifecycle write_failure release_level_failure',
    GPIO_IRQ:'continuous_irq_slow_pm_and_callback_budget',
    ADC:'zero sample_failure calibration table_oom',
    DAC:'valid sdk_write_failure foreign_owner',
    PWM:'success_identity_capacity_and_owner_reuse pwm_write_failure_and_teardown_keep_failed_cleanup',
    SD:'production_sd_failure_recovery_and_locked_io',
    SERVO:'motion_servo_replace motion_servo_conflict motion_servo_timer_stop',
    STEPPER:'lifecycle duplicate_pin timer_failed',
    ENCODER:'healthy add_failure remove_failure counter_saturation',
    ONE_WIRE:'invalid_pin_and_release_reentry',
    RF:'learning timeout_wrap old_isr_generation',
    RADAR:'initial_low initial_high glitch setup_failure release_failure',
    NEOPIXEL:'completed_write_latch_encoding_and_release timeout_and_late_completion_never_free_or_reuse_buffer',
    TM1637:'success init_nack nack_7 release_nack',
    DS1302:'twelve_hour_midnight_noon_and_boundaries invalid_read_is_not_formatted_as_a_valid_time invalid_write_has_no_gpio_side_effect',
    LCD1602:'bootstrap address_conflict init_nack print_nack reinitialize',
    IR:'learning_capture timeout_wrap learn_stop_race',
    MFRC522:'production_lifecycle_and_reentrant_events manager_propagates_stop_failure_before_releasing_pins',
    PCF8574:'real_driver_state_machine real_provider_does_not_wait_or_touch_wire_when_bus_is_busy',
    MCP23017:'normal transport_fault sample_fault release_retry',
    PCA9557:'direction_safety_freshness_and_shutdown',
    PCA9685:'wake timeout init_faults update_faults enable_and_stop',
    MODBUS_RTU:'legacy float short recovery',
    SSD1306:'ssd1306 normal initial_content lease_retry pin_retry initialization_error',
    SH1106:'sh1106 lease_retry pin_retry initialization_error',
    ST7789:'production_tft_failure_sharing_stop_and_repeated_cycles',
    ILI9341:'production_tft_failure_sharing_stop_and_repeated_cycles',
    ST7796:'st7796_windows_and_cleanup',
    RGB:'production_backend_lifecycle_rotation_and_masked_control',
    RGB800:'direct_rgb_profile_rotation_pressure_and_reuse',
    JD9165:'backend_lifecycle_rotation_and_failures rejected_persisted_config_cannot_release_board_pins',
    FT6336:'display_touch_and_shared_registers',
    GT911:'production_register_protocol_and_rotation',
    CST816D:'cst816d_protocol_and_recovery',
    XPT2046:'calibrated_touch_and_shared_spi',
    ES8311:'real_audio_worker_with_fake_io jc_audio_worker_with_direct_amplifier',
    GC2145:'board_owner_and_detector capture_faults csi_owns_isp_until_close compile_guards camera_transitions digest_udp_registration',
    DHT11:'dht11_valid_frame_already_in_preamble bad_checksum_is_rejected',
    DHT22:'dht22_valid_frame dht22_negative_temperature bad_checksum_is_rejected',
    DS18B20:'ds_zero ds_invalid ds_recovery ds_public_reinit',
    ULTRASONIC:'ultrasonic_stale ultrasonic_pin busy',
    CURRENT:'current_cache busy adc_failure',
    VOLTAGE:'voltage_calibration invalid_calibration adc_failure',
    NTC:'ntc_calibration invalid_calibration busy',
    CURRENT_LOOP:'current_loop busy',
    SHT30:'SHT30 conflict',SHT31:'SHT31 isolation',BH1750:'BH1750',AHT20:'AHT20 crc',
    INA226:'real_cpp_sensor_backend',MPU6050:'real_cpp_sensor_backend',BMP280:'real_cpp_sensor_backend',
    ADS1115:'success timeout short lost_lease'
};
// The two SPI extension tests share an entry point and select their harness
// dynamically. A receipt must bind the actual implementation and the fixture.
const displayInputs = {
    CST816D:['include/screen/ScreenBackend.h','test/unit/cpp/cst816d_backend_harness.cpp'],
    ST7796:['include/screen/ScreenBackend.h','src/core/SpiBusInitializer.cpp','test/unit/cpp/st7796_backend_harness.cpp'],
    RGB800:['include/screen/ScreenBackend.h','test/unit/cpp/rgb800_backend.cpp',
        'test/unit/cpp/rgb_display_backend_harness.cpp','test/unit/test_screen_panel_contract.py']
};
const moduleName = d=>path.basename(d.test,'.py');
function required(d) {
    assert(scenarios[d.id],d.id+' 未登记正常与异常行为测试');
    return scenarios[d.id].split(' ').map(k=>moduleName(d)+'.test_'+k);
}
function parse(text) {
    text = normalize(text);
    const ok = new Set();
    // Never combine tests from two independently successful unittest runs.
    const summary = /^Ran (\d+) tests? in [^\n]+\n\nOK(?: \(skipped=(\d+)\))?\s*$/m.exec(text);
    assert(summary && summary.index+summary[0].length===text.length &&
        (text.match(/^Ran \d+ tests? in /gm)||[]).length===1 &&
        !/^(?:FAILED|ERROR:|FAIL:)/m.test(text), '需要完整 unittest -v 成功日志');
    const body = text.slice(0,summary.index);
    const count = (body.match(/ \.\.\. ok\r?$/gm)||[]).length;
    const skipped = (body.match(/ \.\.\. skipped\b.*$/gm)||[]).length;
    assert(count+skipped===Number(summary[1]) && skipped===Number(summary[2]||0),'unittest 明细和汇总计数不一致');
    for (const match of body.matchAll(/^(test_\w+) \((?:test\.unit\.)?(test_\w+)\.\w+(?:\.(test_\w+))?\) \.\.\. ok\s*$/gm)) {
        if (match[3] && match[1]!==match[3]) continue;
        ok.add(match[2]+'.'+match[1]);
    }
    assert(ok.size>0,'缺少按方法记录的成功项');
    return ok;
}

// Issuance and review must agree on the minimum inputs, even when a caller
// provides a snapshot that omits one of the fixtures or indirect headers.
function hostInputs(matched) {
    const files = new Set(['platformio.ini','include/core/FeatureFlags.h','include/core/ChipConfig.h',
        'include/core/PeripheralTypes.h','include/core/PeripheralConfig.h']);
    for (const d of matched) {
        for (const file of displayInputs[d.id] || []) files.add(file);
        if (d.id==='JD9165') for (const p of ['src/screen/JcJd9165Init.h','src/screen/SpiTftDisplayBackend.cpp',
            'include/screen/ScreenBackend.h','src/core/PeripheralManager.cpp','test/unit/test_screen_panel_contract.py',
            'test/unit/cpp/jc_display_harness.cpp']) files.add(p);
        if (d.id==='ES8311') {
            files.add('src/core/AudioService.cpp');
            files.add('include/core/AudioService.h');
        }
        if (['ES8311','JD9165'].includes(d.id)) files.add('include/camera/boards/Jc1060P470C.h');
        if (d.id==='GC2145') {
            for (const p of ['include/camera/boards/HiwonderP4C5Cam.h','include/camera/p4/VideoCapture.h',
                'include/camera/p4/H264Encoder.h','include/camera/p4/CsiSource.h','include/camera/p4/PersonDetector.h',
                'include/camera/CaptureHealth.h','include/camera/Presence.h','include/camera/Uplink.h',
                'include/camera/Slot.h','include/core/CameraSlotOwner.h','include/core/CameraService.h',
                'include/core/CameraRuntime.h','include/core/CameraChannel.h','include/core/CameraCondition.h',
                'include/core/PeriphExecConfigValidation.h','include/core/BoardProfile.h',
                'include/camera/PsRtp.h','src/core/BoardProfile.cpp','test/unit/cpp/camera_fixture.h']) files.add(p);
            for (const name of ['Endpoint','Udp','PlayDialog','PlayOffer','Registrar','Messages','Registration','Digest','Sip'])
                files.add('include/camera/gb/'+name+'.h');
            for (const name of ['capture','board','owner','detector','channel','event_rules','runtime','harness','digest'])
                files.add('test/unit/cpp/camera_'+name+'.cpp');
        }
        files.add(d.source);
        files.add(d.test);
    }
    return [...files].sort();
}

function mergeSnapshots(snapshots) {
    const result = Object.create(null);
    for (const s of snapshots) {
        const entries = Array.isArray(s) ? s.map(row=>[path.relative(root,row.Path).replaceAll('\\','/'),row.Hash])
            : Object.entries(s);
        for (const [file,value] of entries) {
            assert(typeof value==='string' && /^[a-f0-9]{64}$/i.test(value),'输入快照摘要格式错误');
            const sha = value.toLowerCase();
            assert(!Object.hasOwn(result,file) || result[file]===sha,'同一路径的输入快照冲突 '+file);
            result[file]=sha;
        }
    }
    return result;
}

// Use separate receipts after a targeted re-test. Each selected driver must
// satisfy its entire scenario list within this log and match this snapshot.
function receipt(log,snapshots,command,date,exitCode,requested) {
    assert(exitCode===0 && command && /^\d{4}-\d\d-\d\d$/.test(date),'缺少运行命令、日期或退出码');
    const text = normalize(fs.readFileSync(path.join(root,log),'utf8'));
    const ok = parse(text);
    const matched = drivers.filter(d=>(!requested || requested.includes(d.id)) &&
        required(d).length && required(d).every(key=>ok.has(key)));
    if (requested) assert.deepEqual(matched.map(d=>d.id).sort(),[...requested].sort(),'指定场景缺少完整成功证据');
    assert(matched.length,'没有满足准入要求的完整场景');
    const files = new Set(hostInputs(matched));
    const snapshot = mergeSnapshots(snapshots);
    for (const d of matched) {
        const harness = fs.readFileSync(path.join(root,d.test),'utf8');
        for (const file of Object.keys(snapshot)) {
            if (!/\.(h|hpp|cpp|inc|cpp\.in|py)$/.test(file)) continue;
            if (harness.includes(file) || (file.startsWith('test/unit/cpp/') && harness.includes(path.basename(file))
                && file.includes('harness'))) files.add(file);
        }
    }
    for (const file of files) {
        const digest = crypto.createHash('sha256').update(fs.readFileSync(path.join(root,file))).digest('hex');
        assert.equal(snapshot[file]?.toLowerCase(),digest,file+' 与运行前文件摘要不一致');
    }
    const inputs = [...files].sort();
    const {fingerprint} = require('./driver-inventory');
    return {stage:'simulation',target:'host',date,command,exitCode,log,logSha256:hash(text),
        drivers:matched.map(d=>d.id),methods:[...new Set(matched.flatMap(required))].sort(),
        inputs,inputSha256:fingerprint(inputs)};
}
module.exports = { parse, receipt, required, displayInputs, hostInputs, mergeSnapshots };

// Print a reviewable receipt. Never auto-promote a driver or overwrite previous runs.
if (require.main===module) {
    const [log,status,key,date,command,...snapshots] = process.argv.slice(2);
    assert(snapshots.length && /^\w+$/.test(key),'log status key date command snapshot.json ...');
    const record = normalize(fs.readFileSync(status,'utf8')).trim().split(/\s+/)
        .filter(token=>token.startsWith(key+'='));
    assert.deepEqual(record,[key+'=0'],'需要唯一的成功退出码');
    const inputs = snapshots.map(file=>JSON.parse(normalize(fs.readFileSync(file,'utf8'))));
    console.log(JSON.stringify(receipt(log,inputs,command,date,0),null,2));
}
