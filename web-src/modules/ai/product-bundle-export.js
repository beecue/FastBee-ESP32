/*
 * 确定性产品联合包生成器（设备 Web 与在线硬件 AI 共用同字节副本）。
 * 输入为设备只读配置（含脱敏协议配置），输出 FastBee 云平台产品/物模型/设备联合导入包。
 * 所有映射显式编码：不调用模型、不访问网络、不读取秘密值；无法确认的项只产生警告，
 * 绝不编造 datatype、量程或控制参数。warnings 仅供预览，download 的 JSON 不含 warnings
 * 与受控字段。
 */
(function (root, factory) {
    'use strict';
    var api = factory(root);
    if (typeof module === 'object' && module.exports) {
        module.exports = api;
    }
    root.FastBeeProductBundle = api;
}(typeof window !== 'undefined' ? window :
    (typeof self !== 'undefined' ? self : globalThis), function (root) {
    'use strict';

    // 设备直读 API 脱敏为 ********，云端 MCP maskSecrets 脱敏为 [REDACTED]，两者都按不可用值处理
    var SECRET_MASKS = ['********', '[REDACTED]'];
    var IDENTIFIER_PATTERN = /^[A-Za-z_][A-Za-z0-9_]{0,63}$/;
    var SERIAL_NUMBER_PATTERN = /^[A-Za-z0-9._:-]{1,64}$/;
    // FastBee clientId 结构：认证类型(S/E)&设备编号&产品ID&用户ID（由协议上报测试锚定）
    var CLIENT_ID_PATTERN = /^[SE]&([^&]+)&[^&]+&[^&]+$/;
    var MAX_THINGS_MODELS = 200;
    var DEFAULT_RANGE = { min: 0, max: 100, step: 1 };
    var PRODUCT_KEYS = ['productName', 'categoryId', 'deviceType', 'protocolCode', 'transport',
        'networkMethod', 'vertificateMethod', 'locationWay', 'firmwareType', 'remark'];
    var MODEL_KEYS = ['identifier', 'modelName', 'type', 'datatype', 'specs', 'isChart',
        'isMonitor', 'isHistory', 'isReadonly', 'isSharePerm', 'isApp', 'modelNameEnUs', 'remark'];
    var DEVICE_KEYS = ['deviceName', 'serialNumber', 'firmware_version', 'remark'];
    var SCALAR_DATATYPES = ['bool', 'enum', 'integer', 'decimal', 'string'];
    var CHARTABLE_DATATYPES = ['integer', 'decimal'];
    // 数据库主键、租户、审计、状态、密钥与设备 productId 等受控字段一律拒绝
    var CONTROLLED_KEYS = ['id', 'productId', 'password', 'mqttSecret', 'authCode', 'token',
        'accessToken', 'apiKey', 'secret', 'authorization', 'tenantId', 'tenantName',
        'createBy', 'createTime', 'updateBy', 'updateTime', 'status', 'warnings'];
    var CONTROL_ACTION_TYPES = [0, 1, 10, 13, 14, 30];
    var SENSOR_READ_ACTION = 19;
    var PLATFORM_TRIGGER = 0;
    var DEVICE_EVENT_PERIPHERAL_TYPE = 60;

    function isObject(value) { return !!value && typeof value === 'object' && !Array.isArray(value); }
    function isMasked(value) { return SECRET_MASKS.indexOf(value) >= 0; }
    function usable(value) {
        return typeof value === 'string' && value.trim() !== '' && !isMasked(value) ? value : '';
    }
    function warn(warnings, code, message) {
        warnings.push({ code: code, message: message });
    }
    function hasKey(object, key) { return Object.prototype.hasOwnProperty.call(object, key); }

    function parseClientIdDeviceNum(clientId) {
        var match = CLIENT_ID_PATTERN.exec(clientId);
        return match ? match[1] : '';
    }

    function resolveSerialNumber(input, warnings) {
        var mqtt = isObject(input.protocol) && isObject(input.protocol.mqtt) ? input.protocol.mqtt : {};
        var candidates = [];
        var deviceNum = usable(mqtt.deviceNum);
        if (deviceNum) candidates.push({ source: 'deviceNum', value: deviceNum });
        var clientId = usable(mqtt.clientId);
        var fromClientId = clientId ? parseClientIdDeviceNum(clientId) : '';
        if (fromClientId) candidates.push({ source: 'clientId', value: fromClientId });
        var deviceId = usable(isObject(input.device) ? input.device.deviceId : '');
        if (deviceId) candidates.push({ source: 'deviceId', value: deviceId });
        var serialNumber = candidates.length ? candidates[0].value : '';
        var conflicting = candidates.filter(function (candidate) {
            return candidate.value !== serialNumber;
        });
        if (serialNumber && conflicting.length) {
            warn(warnings, 'DEVICE_NUMBER_CONFLICT',
                '设备编号来源不一致：' + candidates.map(function (candidate) {
                    return candidate.source + '=' + candidate.value;
                }).join('，') + '；导出使用 ' + candidates[0].source + '，请确认后下载');
        }
        if (!serialNumber || !SERIAL_NUMBER_PATTERN.test(serialNumber)) {
            warn(warnings, 'SERIAL_NUMBER_INVALID',
                '设备编号不满足 ^[A-Za-z0-9._:-]{1,64}$：' + (serialNumber || '（空）'));
        }
        return serialNumber;
    }

    function parseFirmwareVersion(input, warnings) {
        var source = isObject(input.system) ? input.system.firmwareVersion : '';
        if (!usable(source) && isObject(input.capabilities)) source = input.capabilities.firmwareVersion;
        source = usable(source);
        var match = /^(\d+)\.(\d+)(?:\.\d+)*$/.exec(source);
        if (!match) {
            warn(warnings, 'FIRMWARE_VERSION_INVALID',
                '无法从 "' + (source || '（缺失）') + '" 解析 major.minor 固件版本，请手动填写');
            return null;
        }
        var minor = parseInt(match[2], 10);
        var value = Number(match[1] + '.' + match[2]);
        if (minor >= 10) {
            warn(warnings, 'FIRMWARE_VERSION_AMBIGUOUS',
                '固件版本 ' + source + ' 的 minor 段 >= 10，数值化后为 ' + value +
                '，请确认平台固件版本语义后再下载');
        }
        return value;
    }

    function resolveNetworkMethod(input) {
        var product = isObject(input.product) ? input.product : {};
        if (Number.isInteger(product.networkMethod) && product.networkMethod >= 1 &&
            product.networkMethod <= 4) {
            return product.networkMethod;
        }
        var networkType = isObject(input.network) ? input.network.networkType : null;
        if (networkType === 0) return 1;
        if (networkType === 2) return 2;
        if (networkType === 1) return 3;
        return 4;
    }

    function buildProduct(input) {
        var device = isObject(input.device) ? input.device : {};
        var overrides = isObject(input.product) ? input.product : {};
        var defaults = {
            productName: 'FastBee_' + (usable(device.deviceName) || usable(device.deviceId) || 'device'),
            categoryId: null,
            deviceType: 1,
            protocolCode: 'ALINK_JSON',
            transport: 'EXTERNAL',
            networkMethod: resolveNetworkMethod(input),
            vertificateMethod: null,
            locationWay: null,
            firmwareType: null,
            remark: null
        };
        var product = {};
        PRODUCT_KEYS.forEach(function (key) {
            product[key] = hasKey(overrides, key) ? overrides[key] : defaults[key];
        });
        return product;
    }

    function modelBase(identifier, modelName, type) {
        return {
            identifier: identifier, modelName: modelName, type: type,
            datatype: null, specs: null,
            isChart: 0, isMonitor: 0, isHistory: 1, isReadonly: 1,
            isSharePerm: null, isApp: null, modelNameEnUs: null, remark: null
        };
    }

    function numericSpecs(datatype, unit, range) {
        var specs = { type: datatype, min: range.min, max: range.max, step: range.step };
        if (unit) specs.unit = unit;
        return specs;
    }

    function explicitRange(metadata) {
        if (!isObject(metadata)) return null;
        if (typeof metadata.min !== 'number' || typeof metadata.max !== 'number' ||
            !isFinite(metadata.min) || !isFinite(metadata.max) || metadata.min > metadata.max) {
            return null;
        }
        var step = typeof metadata.step === 'number' && isFinite(metadata.step) && metadata.step > 0
            ? metadata.step : 1;
        return { min: metadata.min, max: metadata.max, step: step };
    }

    function makeNumericProperty(identifier, modelName, datatype, unit, range, warnings) {
        var model = modelBase(identifier, modelName, 1);
        model.datatype = datatype;
        if (range) {
            model.specs = numericSpecs(datatype, unit, range);
        } else {
            model.specs = numericSpecs(datatype, unit, DEFAULT_RANGE);
            warn(warnings, 'RANGE_CONFIRM_REQUIRED',
                '模型 ' + identifier + ' 的数值范围未在设备元数据中声明，使用可编辑默认 ' +
                DEFAULT_RANGE.min + '..' + DEFAULT_RANGE.max + '/step=' + DEFAULT_RANGE.step +
                '，请在下载前确认');
        }
        model.isChart = 1;
        model.isMonitor = 1;
        return model;
    }

    function sensorReadModel(action, warnings) {
        var metadata;
        try { metadata = JSON.parse(action.actionValue); } catch (_) {
            warn(warnings, 'SENSOR_ACTION_INVALID', '传感器动作 JSON 非法，已跳过');
            return null;
        }
        if (!isObject(metadata) || typeof metadata.sensorLabel !== 'string' || !metadata.sensorLabel) {
            warn(warnings, 'SENSOR_ACTION_INVALID', '缺少 sensorLabel，已跳过');
            return null;
        }
        var decimalPlaces = Number(metadata.decimalPlaces);
        var datatype = decimalPlaces > 0 ? 'decimal' : 'integer';
        var unit = usable(metadata.unit);
        return makeNumericProperty(metadata.dataField, metadata.sensorLabel, datatype, unit,
            explicitRange(metadata), warnings);
    }

    function functionModel(rule, trigger, action) {
        var identifier = usable(trigger && trigger.triggerPeriphId) || String(action.targetPeriphId || '');
        var model = modelBase(identifier, usable(rule.name) || identifier, 2);
        model.datatype = 'bool';
        model.specs = { type: 'bool', '0': '关闭', '1': '打开' };
        model.isHistory = 0;
        model.isReadonly = 0;
        return model;
    }

    function isValueReceivingControl(action) {
        if (CONTROL_ACTION_TYPES.indexOf(Number(action.actionType)) < 0) return false;
        return action.actionValue === '$value' || action.useReceivedValue === true;
    }

    function eventModel(peripheral, warnings) {
        var identifier = String(peripheral.id || '');
        var model = modelBase(identifier, usable(peripheral.name) || identifier, 3);
        model.datatype = 'string';
        model.specs = { type: 'string', maxLength: 1024 };
        warn(warnings, 'EVENT_PAYLOAD_GENERIC',
            '事件 ' + identifier + ' 的载荷结构无法从设备配置确定，使用通用 string(maxLength=1024)，请确认');
        return model;
    }

    function modbusTasks(input) {
        var protocol = isObject(input.protocol) ? input.protocol : {};
        var modbus = isObject(protocol.modbusRtu) ? protocol.modbusRtu : {};
        if (modbus.enabled === false || modbus.mode === 'slave' || modbus.transferType === 1) return [];
        var master = isObject(modbus.master) ? modbus.master : {};
        return Array.isArray(master.tasks) ? master.tasks : [];
    }

    function uint16(value) {
        return Number.isInteger(value) && value >= 0 && value <= 65535;
    }

    // Match the explicit register contract in MotorProtocol.h. Legacy defaults
    // are insufficient evidence for exporting a remotely writable function.
    function validMotorMapping(device) {
        var p = device.motorProtocol, regs = device.motorRegs;
        if (device.enabled !== true || !Number.isInteger(device.slaveAddress) ||
            device.slaveAddress < 1 || device.slaveAddress > 247 ||
            !/^[A-Za-z_][A-Za-z0-9_]{0,30}$/.test(usable(device.sensorId)) ||
            !isObject(p) || p.version !== 1 || p.finitePulseMove !== true ||
            [3, 4].indexOf(p.readFunction) < 0 || [6, 16].indexOf(p.writeFunction) < 0 ||
            !uint16(p.speedReadRegister) || !uint16(p.pulseReadRegister) ||
            !Array.isArray(regs) || regs.length !== 5 || regs[3] === regs[4]) return false;
        if (hasKey(p, 'positionTracking') && ['commanded', 'conservative'].indexOf(p.positionTracking) < 0) return false;
        if (hasKey(p, 'startupPosition')) {
            var limits = [device.motorMinPosition, device.motorMaxPosition, p.startupPosition];
            if (p.positionTracking !== 'commanded' || !limits.every(function (v) {
                return Number.isInteger(v) && v >= -2147483648 && v <= 2147483647;
            }) || limits[0] >= limits[1] || limits[2] < limits[0] || limits[2] > limits[1]) return false;
        }
        var values = [p.forwardValue, p.reverseValue, p.stopValue];
        for (var i = 0; i < 5; i++) {
            if (!uint16(regs[i])) return false;
            if (i >= 3) continue;
            if (!uint16(values[i]) || regs[i] === regs[3] || regs[i] === regs[4]) return false;
            for (var j = 0; j < i; j++) {
                if (regs[i] === regs[j] && values[i] === values[j]) return false;
            }
        }
        return true;
    }

    function appendMotorControls(input, models, warnings) {
        var bus = input.protocol && input.protocol.modbusRtu;
        var devices = bus && bus.master && bus.master.devices;
        if (!Array.isArray(devices)) return;
        if (devices.length > 8) {
            warn(warnings, 'MOTOR_CONTROL_UNAVAILABLE', '从站列表超出固件上限，已跳过电机控制功能');
            return;
        }
        if (!devices.some(function (d) { return d && d.deviceType === 'motor'; })) return;
        var reserved = Object.create(null);
        function reserve(id) { if (usable(id)) reserved[id.toLowerCase()] = true; }
        models.forEach(function (model) { reserve(model.identifier); });
        // Platform triggers are resolved before direct Modbus commands, even
        // for scripts and rules which have no exportable model of their own.
        if (Array.isArray(input.rules)) input.rules.forEach(function (rule) {
            if (!rule || rule.enabled !== true || !Array.isArray(rule.triggers)) return;
            rule.triggers.forEach(function (trigger) {
                if (trigger && Number(trigger.triggerType) === PLATFORM_TRIGGER) reserve(trigger.triggerPeriphId);
            });
        });
        var selected = input.includeModbusMotorControls === true;
        var available = false, omitted = false;
        devices.forEach(function (d) {
            if (!d || d.deviceType !== 'motor') return;
            var id = usable(d.sensorId);
            var conflict = bus.enabled !== true || bus.mode !== 'master' || bus.transferType !== 0 ||
                !Array.isArray(input.rules) || !validMotorMapping(d) || devices.some(function (other) {
                    if (other === d) return false;
                    return !isObject(other) || other.slaveAddress === d.slaveAddress ||
                        usable(other.sensorId).toLowerCase() === id.toLowerCase();
                });
            var suffixes = ['_oper', '_spd', '_pls'];
            if (conflict || suffixes.some(function (suffix) {
                var key = id.toLowerCase() + suffix;
                return reserved[key] || devices.some(function (other) { return usable(other.sensorId).toLowerCase() === key; });
            })) {
                omitted = true;
                return;
            }
            available = true;
            if (!selected) return;
            suffixes.forEach(function (suffix, index) {
                var title = ['电机操作', '速度设定', '脉冲设定'][index];
                var model = modelBase(id + suffix, title, 2);
                model.datatype = index === 0 ? 'enum' : 'integer';
                model.specs = index === 0 ? { type: 'enum', enumList: { 0: '停止', 1: '正转', 2: '反转' } }
                    : numericSpecs('integer', 'raw', { min: 0, max: 65535, step: 1 });
                model.isHistory = 0;
                model.isReadonly = 0;
                models.push(model);
            });
        });
        if (omitted) warn(warnings, 'MOTOR_CONTROL_UNAVAILABLE', '部分电机未启用、映射不完整或标识冲突，已跳过其控制功能');
        if (available && !selected) warn(warnings, 'MOTOR_CONTROL_AVAILABLE', '可选择导出电机控制功能，默认不包含');
        if (available && selected) warn(warnings, 'MOTOR_CONTROL_REVIEW',
            '请核对电机方向、行程、限位和急停。速度与脉冲的 0 至 65535 仅为原始编码范围，使用前须确认安全限值');
    }

    function buildThingsModels(input, warnings) {
        var models = [];
        var rules = Array.isArray(input.rules) ? input.rules : [];
        rules.forEach(function (rule) {
            if (!isObject(rule)) return;
            var actions = Array.isArray(rule.actions) ? rule.actions : [];
            var triggers = Array.isArray(rule.triggers) ? rule.triggers : [];
            var platformTrigger = null;
            for (var t = 0; t < triggers.length; t++) {
                if (isObject(triggers[t]) && Number(triggers[t].triggerType) === PLATFORM_TRIGGER) {
                    platformTrigger = triggers[t];
                    break;
                }
            }
            if (rule.enabled !== true) {
                if (actions.some(function (action) {
                    return isObject(action) && (Number(action.actionType) === SENSOR_READ_ACTION ||
                        (platformTrigger && isValueReceivingControl(action)));
                })) warn(warnings, 'PENDING_RULE', '规则 ' + (rule.id || '') + ' 尚未启用，未导出候选映射');
                return;
            }
            var controlIds = Object.create(null);
            var mappable = 0;
            if (typeof rule.scriptContent === 'string' && rule.scriptContent.trim() !== '') {
                warn(warnings, 'UNMAPPED_RULE',
                    '规则 ' + (rule.id || '') + ' 含规则脚本，无法确定平台语义，请手动创建物模型');
                return;
            }
            actions.forEach(function (action) {
                if (!isObject(action)) return;
                if (Number(action.actionType) === SENSOR_READ_ACTION) {
                    var sensorModel = sensorReadModel(action, warnings);
                    if (sensorModel) { models.push(sensorModel); mappable++; }
                    return;
                }
                if (platformTrigger && isValueReceivingControl(action)) {
                    // One platform command may fan out to several outputs in the same rule.
                    var control = functionModel(rule, platformTrigger, action);
                    if (hasKey(controlIds, control.identifier)) return;
                    controlIds[control.identifier] = true;
                    models.push(control);
                    mappable++;
                    return;
                }
                warn(warnings, 'UNMAPPED_ACTION',
                    '规则 ' + (rule.id || '') + ' 的动作 type=' + action.actionType +
                    '（目标 ' + (action.targetPeriphId || '') + '）无法确定平台语义，已跳过');
            });
            if (!mappable && actions.length) {
                warn(warnings, 'UNMAPPED_RULE',
                    '规则 ' + (rule.id || '') + ' 没有可映射为物模型的动作，请手动确认');
            }
        });
        modbusTasks(input).forEach(function (task) {
            if (!isObject(task) || task.enabled === false) return;
            var mappings = Array.isArray(task.mappings) ? task.mappings : [];
            mappings.forEach(function (mapping) {
                if (!isObject(mapping) || typeof mapping.sensorId !== 'string' || !mapping.sensorId) {
                    warn(warnings, 'UNMAPPED_ACTION', 'Modbus 映射缺少 sensorId，已跳过');
                    return;
                }
                var dataType = Number(mapping.dataType);
                var datatype = (dataType === 4 || dataType === 7) ? 'decimal' : 'integer';
                var range = explicitRange(mapping);
                // Unscaled raw FC03/04 words have a known encoding, not a mechanical range.
                if (!range && !hasKey(mapping, 'min') && !hasKey(mapping, 'max') && !hasKey(mapping, 'step') &&
                    (task.functionCode === 3 || task.functionCode === 4) && mapping.dataType === 0 &&
                    mapping.scaleFactor === 1 && mapping.decimalPlaces === 0 && mapping.unit === 'raw') {
                    range = { min: 0, max: 65535, step: 1 };
                }
                // A task name identifies a single mapped reading only. Keep the
                // actual wire identifier and avoid ambiguous labels for groups.
                var label = mappings.length === 1 && usable(task.name);
                models.push(makeNumericProperty(mapping.sensorId, label || mapping.sensorId, datatype,
                    usable(mapping.unit), range, warnings));
            });
        });
        var peripherals = Array.isArray(input.peripherals) ? input.peripherals : [];
        peripherals.forEach(function (peripheral) {
            if (!isObject(peripheral) || peripheral.enabled === false) return;
            if (Number(peripheral.type) === DEVICE_EVENT_PERIPHERAL_TYPE && usable(peripheral.id)) {
                models.push(eventModel(peripheral, warnings));
            }
        });
        appendMotorControls(input, models, warnings);
        var seen = Object.create(null);
        models.forEach(function (model) {
            var lower = String(model.identifier).toLowerCase();
            if (hasKey(seen, lower)) {
                warn(warnings, 'DUPLICATE_IDENTIFIER',
                    'identifier 大小写不敏感重复：' + model.identifier + ' 与 ' + seen[lower] +
                    '，请修改后重新生成');
            } else {
                seen[lower] = model.identifier;
            }
            if (!IDENTIFIER_PATTERN.test(String(model.identifier))) {
                warn(warnings, 'IDENTIFIER_INVALID',
                    'identifier ' + JSON.stringify(model.identifier) +
                    ' 不满足 ^[A-Za-z_][A-Za-z0-9_]{0,63}$；生成器不静默改名，请确认固件上报 ID 后修改');
            }
        });
        return models;
    }

    function build(input) {
        input = isObject(input) ? input : {};
        var warnings = [];
        var bundle = {};
        if (input.targetProductId !== undefined && input.targetProductId !== null) {
            if (Number.isInteger(input.targetProductId) && input.targetProductId > 0) {
                bundle.targetProductId = input.targetProductId;
            } else {
                warn(warnings, 'TARGET_PRODUCT_INVALID',
                    'targetProductId 必须是正整数，已按新建产品生成');
            }
        }
        if (!hasKey(bundle, 'targetProductId')) bundle.product = buildProduct(input);
        var device = isObject(input.device) ? input.device : {};
        bundle.thingsModels = buildThingsModels(input, warnings);
        if (!bundle.thingsModels.length) {
            warn(warnings, 'NO_MODELS', '未找到可映射的上报、控制或事件，仅包含设备及产品关联');
        }
        bundle.devices = [{
            deviceName: usable(device.deviceName) || usable(device.deviceId) || 'fastbee',
            serialNumber: resolveSerialNumber(input, warnings),
            firmware_version: parseFirmwareVersion(input, warnings),
            remark: null
        }];
        return { bundle: bundle, warnings: warnings };
    }

    function pushUnique(errors, code) {
        if (errors.indexOf(code) < 0) errors.push(code);
    }

    function scanControlled(value, errors) {
        if (Array.isArray(value)) {
            value.forEach(function (entry) { scanControlled(entry, errors); });
            return;
        }
        if (!isObject(value)) {
            if (isMasked(value)) pushUnique(errors, 'SECRET_VALUE_NOT_ALLOWED');
            return;
        }
        Object.keys(value).forEach(function (key) {
            if (CONTROLLED_KEYS.indexOf(key) >= 0) pushUnique(errors, 'CONTROLLED_FIELD_NOT_ALLOWED');
            scanControlled(value[key], errors);
        });
    }

    function exactKeys(value, allowed, errors, code) {
        Object.keys(value).forEach(function (key) {
            if (allowed.indexOf(key) < 0) pushUnique(errors, code);
        });
    }

    function validateSpecs(model, errors) {
        if (model.type === 3) {
            if (model.datatype !== 'string' || !isObject(model.specs) ||
                model.specs.type !== 'string' ||
                !Number.isInteger(model.specs.maxLength) || model.specs.maxLength < 1) {
                pushUnique(errors, 'SPECS_TYPE_MISMATCH');
                return;
            }
            exactKeys(model.specs, ['type', 'maxLength'], errors, 'SPECS_FIELD_INVALID');
            return;
        }
        if (SCALAR_DATATYPES.indexOf(model.datatype) < 0) {
            pushUnique(errors, 'DATATYPE_UNSUPPORTED');
            return;
        }
        if (!isObject(model.specs)) {
            pushUnique(errors, 'SPECS_REQUIRED');
            return;
        }
        if (model.specs.type !== model.datatype) {
            pushUnique(errors, 'SPECS_TYPE_MISMATCH');
            return;
        }
        if (model.datatype === 'integer' || model.datatype === 'decimal') {
            exactKeys(model.specs, ['type', 'min', 'max', 'step', 'unit'], errors, 'SPECS_FIELD_INVALID');
            if (typeof model.specs.min !== 'number' || typeof model.specs.max !== 'number' ||
                !isFinite(model.specs.min) || !isFinite(model.specs.max) ||
                model.specs.min > model.specs.max ||
                typeof model.specs.step !== 'number' || !isFinite(model.specs.step) ||
                model.specs.step <= 0) {
                pushUnique(errors, 'SPECS_RANGE_INVALID');
            }
            if (hasKey(model.specs, 'unit') && typeof model.specs.unit !== 'string') {
                pushUnique(errors, 'SPECS_FIELD_INVALID');
            }
        } else if (model.datatype === 'bool') {
            exactKeys(model.specs, ['type', '0', '1'], errors, 'SPECS_FIELD_INVALID');
            if (typeof model.specs['0'] !== 'string' || typeof model.specs['1'] !== 'string') {
                pushUnique(errors, 'SPECS_TYPE_MISMATCH');
            }
        } else if (model.datatype === 'enum') {
            exactKeys(model.specs, ['type', 'enumList'], errors, 'SPECS_FIELD_INVALID');
            if (!isObject(model.specs.enumList)) {
                pushUnique(errors, 'SPECS_TYPE_MISMATCH');
            }
        } else if (model.datatype === 'string') {
            exactKeys(model.specs, ['type', 'maxLength'], errors, 'SPECS_FIELD_INVALID');
            if (!Number.isInteger(model.specs.maxLength) || model.specs.maxLength < 1) {
                pushUnique(errors, 'SPECS_TYPE_MISMATCH');
            }
        }
    }

    function validateModel(model, errors) {
        if (!isObject(model)) {
            pushUnique(errors, 'MODEL_FIELD_INVALID');
            return;
        }
        exactKeys(model, MODEL_KEYS, errors, 'MODEL_FIELD_INVALID');
        if (typeof model.identifier !== 'string' || !IDENTIFIER_PATTERN.test(model.identifier)) {
            pushUnique(errors, 'IDENTIFIER_INVALID');
        }
        if (typeof model.modelName !== 'string' || !model.modelName || model.modelName.length > 128) {
            pushUnique(errors, 'MODEL_NAME_INVALID');
        }
        if ([1, 2, 3].indexOf(model.type) < 0) {
            pushUnique(errors, 'MODEL_TYPE_INVALID');
            return;
        }
        if ([0, 1].indexOf(model.isChart) < 0 || [0, 1].indexOf(model.isMonitor) < 0 ||
            [0, 1].indexOf(model.isHistory) < 0 || [0, 1].indexOf(model.isReadonly) < 0) {
            pushUnique(errors, 'MODEL_FIELD_INVALID');
        }
        validateSpecs(model, errors);
        if (model.isChart === 1 &&
            !(model.type === 1 && model.isReadonly === 1 &&
              CHARTABLE_DATATYPES.indexOf(model.datatype) >= 0)) {
            pushUnique(errors, 'CHART_NOT_ALLOWED');
        }
        if (model.isMonitor === 1 && model.isChart !== 1) {
            pushUnique(errors, 'MONITOR_REQUIRES_CHART');
        }
    }

    var ROOT_KEYS = ['product', 'targetProductId', 'thingsModels', 'devices'];

    function validate(bundle) {
        var errors = [];
        if (!isObject(bundle)) return ['BUNDLE_STRUCTURE_INVALID'];
        exactKeys(bundle, ROOT_KEYS, errors, 'BUNDLE_STRUCTURE_INVALID');
        scanControlled(bundle, errors);
        var hasProduct = hasKey(bundle, 'product');
        var hasTarget = hasKey(bundle, 'targetProductId');
        if (hasProduct && hasTarget) pushUnique(errors, 'PRODUCT_CONFLICT');
        if (!hasProduct && !hasTarget) pushUnique(errors, 'PRODUCT_REQUIRED');
        if (hasTarget && (!Number.isInteger(bundle.targetProductId) || bundle.targetProductId < 1)) {
            pushUnique(errors, 'TARGET_PRODUCT_INVALID');
        }
        if (hasProduct) {
            if (!isObject(bundle.product)) {
                pushUnique(errors, 'PRODUCT_FIELD_INVALID');
            } else {
                var product = bundle.product;
                exactKeys(product, PRODUCT_KEYS, errors, 'PRODUCT_FIELD_INVALID');
                if (typeof product.productName !== 'string' ||
                    !product.productName.trim() || product.productName.length > 64 ||
                    !(product.categoryId === null ||
                      (typeof product.categoryId === 'number' && isFinite(product.categoryId))) ||
                    [1, 2, 3].indexOf(product.deviceType) < 0 ||
                    typeof product.protocolCode !== 'string' || !product.protocolCode ||
                    product.protocolCode.length > 32 ||
                    typeof product.transport !== 'string' || !product.transport ||
                    product.transport.length > 32 ||
                    !Number.isInteger(product.networkMethod) ||
                    product.networkMethod < 1 || product.networkMethod > 4 ||
                    !(product.vertificateMethod === null ||
                      (typeof product.vertificateMethod === 'number' && isFinite(product.vertificateMethod))) ||
                    !(product.locationWay === null || typeof product.locationWay === 'string') ||
                    !(product.firmwareType === null || typeof product.firmwareType === 'string') ||
                    !(product.remark === null || typeof product.remark === 'string')) {
                    pushUnique(errors, 'PRODUCT_FIELD_INVALID');
                }
            }
        }
        if (!Array.isArray(bundle.thingsModels) || bundle.thingsModels.length > MAX_THINGS_MODELS) {
            pushUnique(errors, 'MODEL_COUNT_EXCEEDED');
        }
        var seen = Object.create(null);
        (Array.isArray(bundle.thingsModels) ? bundle.thingsModels : []).forEach(function (model) {
            validateModel(model, errors);
            if (isObject(model) && typeof model.identifier === 'string') {
                var lower = model.identifier.toLowerCase();
                if (hasKey(seen, lower)) pushUnique(errors, 'DUPLICATE_IDENTIFIER');
                seen[lower] = true;
            }
        });
        if (!Array.isArray(bundle.devices) || bundle.devices.length !== 1) {
            pushUnique(errors, 'DEVICE_COUNT_INVALID');
        } else {
            var device = bundle.devices[0];
            if (!isObject(device)) {
                pushUnique(errors, 'DEVICE_FIELD_INVALID');
            } else {
                exactKeys(device, DEVICE_KEYS, errors, 'DEVICE_FIELD_INVALID');
                if (typeof device.deviceName !== 'string' || !device.deviceName ||
                    device.deviceName.length > 128 ||
                    !(device.remark === null || typeof device.remark === 'string')) {
                    pushUnique(errors, 'DEVICE_FIELD_INVALID');
                }
                if (typeof device.serialNumber !== 'string' ||
                    !SERIAL_NUMBER_PATTERN.test(device.serialNumber)) {
                    pushUnique(errors, 'SERIAL_NUMBER_INVALID');
                }
                if (typeof device.firmware_version !== 'number' ||
                    !isFinite(device.firmware_version) || device.firmware_version <= 0) {
                    pushUnique(errors, 'FIRMWARE_VERSION_INVALID');
                }
            }
        }
        return errors;
    }

    function sanitizeForDownload(value) {
        if (Array.isArray(value)) {
            return value.map(sanitizeForDownload).filter(function (entry) {
                return entry !== undefined;
            });
        }
        if (isObject(value)) {
            var clean = {};
            Object.keys(value).forEach(function (key) {
                if (CONTROLLED_KEYS.indexOf(key) >= 0) return;
                var entry = sanitizeForDownload(value[key]);
                if (entry !== undefined) clean[key] = entry;
            });
            return clean;
        }
        return isMasked(value) ? undefined : value;
    }

    function safeFilePart(deviceId) {
        var safe = String(deviceId || '').replace(/[^A-Za-z0-9._-]/g, '_');
        return safe || 'device';
    }

    function download(bundle, deviceId) {
        var clean = sanitizeForDownload(isObject(bundle) ? bundle : {});
        var text = JSON.stringify(clean, null, 2);
        var BlobCtor = root.Blob || (typeof Blob !== 'undefined' ? Blob : null);
        var documentRef = root.document || (typeof document !== 'undefined' ? document : null);
        var urlRef = root.URL || (typeof URL !== 'undefined' ? URL : null);
        if (!BlobCtor || !documentRef || !urlRef || typeof urlRef.createObjectURL !== 'function') {
            throw new Error('DOWNLOAD_UNSUPPORTED');
        }
        var blob = new BlobCtor([text], { type: 'application/json' });
        var url = urlRef.createObjectURL(blob);
        var anchor = documentRef.createElement('a');
        anchor.href = url;
        anchor.download = 'fastbee-product-bundle-' + safeFilePart(deviceId) + '.json';
        documentRef.body.appendChild(anchor);
        anchor.click();
        documentRef.body.removeChild(anchor);
        if (typeof urlRef.revokeObjectURL === 'function') urlRef.revokeObjectURL(url);
    }

    return { build: build, validate: validate, download: download };
}));
