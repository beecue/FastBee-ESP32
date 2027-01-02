(function () {
    'use strict';

    var cloudBase = '';
    var oauthToken = '';
    var pairedDeviceId = '';
    var baseRevisionProvider = null;
    var hardwareProvider = null;
    var confirmHandler = null;
    var defaultTimeoutMs = 20000;
    var nextId = 1;
    var active = Object.create(null);
    var listenersBound = false;
    var MCP_PROTOCOL_VERSION = '2025-06-18';
    var sessionId = '';
    var sessionGeneration = 0;
    var initializing = null;
    var providerCatalogTools = [];
    var providerCatalogVersion = '';
    var MODEL_TOOLS = {
        get_device_capabilities: [], get_device_config_section: ['section'], get_device_status: [],
        list_peripherals: ['cursor', 'limit'], read_peripheral: ['peripheralId'],
        list_execution_rules: ['cursor', 'limit'], list_rule_scripts: ['cursor', 'limit'], get_protocol_configuration: [],
        get_configuration_history: ['cursor', 'limit'], create_config_draft: [],
        list_configuration_templates: ['query', 'cursor', 'limit'], get_configuration_template: ['templateId'],
        copy_configuration_template: ['templateId', 'itemIds', 'pinMappings', 'addressMappings', 'hardwareBinding'],
        list_hardware_profiles: ['kind', 'chipModel'],
        plan_hardware_configuration: ['baseRevision', 'board', 'instances', 'intents'],
        scan_i2c_bus: ['peripheralId', 'startAddress'],
        recommend_device_configuration: ['baseRevision', 'conversationId', 'recommendationSessionId', 'items'],
        adjust_device_configuration: ['recommendationId', 'items'],
        get_configuration_draft: ['draftId'], upsert_peripheral: ['draftId', 'expectedVersion', 'peripheral'],
        remove_peripheral: ['draftId', 'expectedVersion', 'peripheralId'],
        set_peripheral_enabled: ['draftId', 'expectedVersion', 'peripheralId', 'enabled'],
        update_device_profile: ['draftId', 'expectedVersion', 'profile'],
        configure_runtime_features: ['draftId', 'expectedVersion', 'features'],
        upsert_execution_rule: ['draftId', 'expectedVersion', 'rule'],
        remove_execution_rule: ['draftId', 'expectedVersion', 'ruleId'],
        dry_run_execution_rule: ['draftId', 'ruleId', 'inputs'],
        upsert_rule_script: ['draftId', 'expectedVersion', 'script', 'variables'],
        remove_rule_script: ['draftId', 'expectedVersion', 'scriptId'],
        configure_modbus_rtu: ['draftId', 'expectedVersion', 'bus'],
        upsert_modbus_device: ['draftId', 'expectedVersion', 'device'],
        remove_modbus_device: ['draftId', 'expectedVersion', 'slaveAddress'],
        upsert_modbus_poll_task: ['draftId', 'expectedVersion', 'taskIndex', 'task', 'source'],
        remove_modbus_poll_task: ['draftId', 'expectedVersion', 'taskIndex'],
        configure_mqtt: ['draftId', 'expectedVersion', 'connection'],
        configure_network: ['draftId', 'expectedVersion', 'network'],
        configure_ai_provider: ['draftId', 'expectedVersion', 'provider'],
        update_registered_config_section: ['draftId', 'expectedVersion', 'section', 'patch'],
        upsert_mqtt_topic: ['draftId', 'expectedVersion', 'list', 'topic'],
        remove_mqtt_topic: ['draftId', 'expectedVersion', 'list', 'topic'],
        validate_configuration_draft: ['draftId'], preview_configuration_draft: ['draftId'],
        refresh_device_capabilities: [], get_configuration_operation: ['operationId'], recover_configuration_operation: ['operationId'],
        list_workflow_templates: [], start_configuration_workflow: ['templateId', 'input'],
        get_workflow_run: ['runId'], cancel_workflow_run: ['runId'],
        request_document_upload: ['fileName', 'sizeBytes', 'sha256'], list_documents: ['cursor', 'limit'],
        get_document_status: ['documentId'], search_documents: ['query', 'documentId', 'limit'],
        extract_configuration_facts: ['documentId', 'kind'], parse_document: ['documentId'],
        retry_document_parsing: ['documentId'], get_operation_audit: ['tool', 'resultCode', 'pageNum', 'pageSize'],
        submit_feedback: ['category', 'message']
    };
    var REQUIRED = {
        get_device_config_section: ['section'], read_peripheral: ['peripheralId'],
        get_configuration_draft: ['draftId'], validate_configuration_draft: ['draftId'],
        get_configuration_template: ['templateId'], copy_configuration_template: ['templateId'],
        plan_hardware_configuration: ['baseRevision', 'board', 'instances', 'intents'],
        scan_i2c_bus: ['peripheralId'],
        recommend_device_configuration: ['baseRevision', 'items'], adjust_device_configuration: ['recommendationId', 'items'],
        preview_configuration_draft: ['draftId'], get_configuration_operation: ['operationId'], recover_configuration_operation: ['operationId'],
        upsert_peripheral: ['draftId', 'expectedVersion', 'peripheral'],
        remove_peripheral: ['draftId', 'expectedVersion', 'peripheralId'],
        set_peripheral_enabled: ['draftId', 'expectedVersion', 'peripheralId', 'enabled'],
        update_device_profile: ['draftId', 'expectedVersion', 'profile'],
        configure_runtime_features: ['draftId', 'expectedVersion', 'features'],
        upsert_execution_rule: ['draftId', 'expectedVersion', 'rule'],
        remove_execution_rule: ['draftId', 'expectedVersion', 'ruleId'],
        dry_run_execution_rule: ['draftId', 'ruleId'],
        upsert_rule_script: ['draftId', 'expectedVersion', 'script'],
        remove_rule_script: ['draftId', 'expectedVersion', 'scriptId'],
        configure_modbus_rtu: ['draftId', 'expectedVersion', 'bus'],
        upsert_modbus_device: ['draftId', 'expectedVersion', 'device'],
        remove_modbus_device: ['draftId', 'expectedVersion', 'slaveAddress'],
        upsert_modbus_poll_task: ['draftId', 'expectedVersion', 'taskIndex', 'task'],
        remove_modbus_poll_task: ['draftId', 'expectedVersion', 'taskIndex'],
        configure_mqtt: ['draftId', 'expectedVersion', 'connection'],
        configure_network: ['draftId', 'expectedVersion', 'network'],
        configure_ai_provider: ['draftId', 'expectedVersion', 'provider'],
        update_registered_config_section: ['draftId', 'expectedVersion', 'section', 'patch'],
        upsert_mqtt_topic: ['draftId', 'expectedVersion', 'list', 'topic'],
        remove_mqtt_topic: ['draftId', 'expectedVersion', 'list', 'topic'],
        start_configuration_workflow: ['templateId'], get_workflow_run: ['runId'], cancel_workflow_run: ['runId'],
        get_document_status: ['documentId'], search_documents: ['query'], extract_configuration_facts: ['documentId'],
        request_document_upload: ['fileName', 'sizeBytes', 'sha256'], parse_document: ['documentId'],
        retry_document_parsing: ['documentId'], submit_feedback: ['category', 'message']
    };
    var DEVICE_CONTEXT_TOOLS = ['get_screen_design_context', 'upsert_screen_layout', 'get_device_capabilities', 'get_device_config_section', 'get_device_status',
        'list_peripherals', 'read_peripheral', 'list_execution_rules', 'list_rule_scripts', 'get_protocol_configuration',
        'get_configuration_history', 'create_config_draft', 'list_configuration_templates', 'get_configuration_template',
        'copy_configuration_template', 'recommend_device_configuration',
        'list_hardware_profiles', 'plan_hardware_configuration', 'scan_i2c_bus',
        'adjust_device_configuration', 'update_device_profile', 'configure_runtime_features',
        'upsert_execution_rule', 'remove_execution_rule', 'upsert_rule_script', 'remove_rule_script',
        'configure_modbus_rtu', 'upsert_modbus_device', 'remove_modbus_device', 'upsert_modbus_poll_task',
        'remove_modbus_poll_task', 'configure_mqtt', 'configure_network', 'configure_ai_provider',
        'update_registered_config_section', 'upsert_mqtt_topic', 'remove_mqtt_topic', 'refresh_device_capabilities',
        'get_operation_audit', 'submit_feedback'];
    var TRUSTED_ONLY_TOOLS = ['list_devices', 'apply_configuration_draft', 'rollback_configuration_operation',
        'set_execution_rule_enabled', 'set_rule_script_enabled', 'test_mqtt_configuration', 'delete_document',
        'execute_device_maintenance', 'get_screen_design_context', 'upsert_screen_layout'];
    var screenDesign = false;
    var screenTools = [];
    function screenDesignAvailable() {
        return screenTools.includes('get_screen_design_context') && screenTools.includes('upsert_screen_layout');
    }
    var activeTaskPack = 'full';
    var TASK_PACKS = {
        query: ['get_device_capabilities', 'get_device_status', 'get_device_config_section', 'list_peripherals',
            'read_peripheral', 'get_configuration_operation', 'recover_configuration_operation'],
        sensor: ['get_device_capabilities', 'get_device_status', 'list_peripherals', 'read_peripheral',
            'create_config_draft', 'get_configuration_draft', 'upsert_peripheral', 'configure_runtime_features',
            'upsert_execution_rule', 'configure_mqtt', 'upsert_mqtt_topic', 'validate_configuration_draft',
            'preview_configuration_draft', 'get_configuration_operation', 'recover_configuration_operation', 'request_document_upload', 'list_documents',
            'get_document_status', 'search_documents', 'extract_configuration_facts'],
        modbus: ['get_device_capabilities', 'get_device_status', 'list_peripherals', 'read_peripheral',
            'create_config_draft', 'get_configuration_draft', 'configure_runtime_features', 'configure_modbus_rtu',
            'upsert_modbus_device', 'remove_modbus_device', 'upsert_modbus_poll_task', 'remove_modbus_poll_task',
            'upsert_execution_rule', 'configure_mqtt', 'upsert_mqtt_topic', 'validate_configuration_draft',
            'preview_configuration_draft', 'get_configuration_operation', 'recover_configuration_operation'],
        mqtt: ['get_device_capabilities', 'get_device_status', 'create_config_draft', 'get_configuration_draft',
            'configure_mqtt', 'upsert_mqtt_topic', 'remove_mqtt_topic', 'upsert_execution_rule',
            'validate_configuration_draft', 'preview_configuration_draft', 'get_configuration_operation', 'recover_configuration_operation'],
        output: ['get_device_capabilities', 'get_device_status', 'list_peripherals', 'read_peripheral',
            'create_config_draft', 'get_configuration_draft', 'upsert_peripheral', 'configure_runtime_features',
            'configure_modbus_rtu', 'upsert_modbus_device', 'upsert_modbus_poll_task', 'upsert_execution_rule',
            'configure_mqtt', 'upsert_mqtt_topic', 'validate_configuration_draft', 'preview_configuration_draft',
            'get_configuration_operation', 'recover_configuration_operation'],
        full: null
    };

    function isObject(value) { return !!value && typeof value === 'object' && !Array.isArray(value); }
    function error(code) { return new Error(code || 'MCP_UNAVAILABLE'); }
    function utf8Size(text) {
        return typeof TextEncoder === 'function' ? new TextEncoder().encode(text).length : unescape(encodeURIComponent(text)).length;
    }
    function utf8Truncate(text, maxBytes) {
        var result = '';
        for (var index = 0; index < text.length; index++) {
            var character = text[index];
            var highSurrogate = character >= '\uD800' && character <= '\uDBFF';
            if (highSurrogate && index + 1 < text.length && text[index + 1] >= '\uDC00' && text[index + 1] <= '\uDFFF') {
                character += text[++index];
            }
            if (utf8Size(result + character) > maxBytes) break;
            result += character;
        }
        return result;
    }
    function throwIfAborted(signal) {
        if (signal && signal.aborted) throw error('MCP_TIMEOUT');
    }
    function normalizeError(e, signal) {
        if (signal && signal.aborted) return 'MCP_TIMEOUT';
        var name = e && e.name ? String(e.name) : '';
        var message = e && e.message ? String(e.message) : '';
        if (name === 'AbortError' || name === 'TimeoutError' || /timeout|timed out|abort/i.test(message)) return 'MCP_TIMEOUT';
        return message || 'MCP_TOOL_FAILED';
    }
    function timeoutForTool(name) {
        var trustedWrite = ['apply_configuration_draft', 'test_mqtt_configuration'].indexOf(name) >= 0;
        if (defaultTimeoutMs > 0 && !trustedWrite) return defaultTimeoutMs;
        if (['apply_configuration_draft', 'rollback_configuration_operation', 'start_configuration_workflow',
            'parse_document', 'retry_document_parsing', 'configure_runtime_features', 'test_mqtt_configuration'].indexOf(name) >= 0) return 130000;
        if (['create_config_draft', 'validate_configuration_draft', 'upsert_peripheral', 'remove_peripheral',
            'set_peripheral_enabled', 'configure_network', 'configure_ai_provider'].indexOf(name) >= 0) return 45000;
        return 25000;
    }
    var pendingSseStreams = [];
    function closePendingSseStreams() {
        pendingSseStreams.forEach(function (stream) {
            stream.done = true;
            stream.reader.cancel().catch(function () {});
        });
        pendingSseStreams = [];
    }
    function parseSseEvent(eventText) {
        var data = [];
        eventText.split(/\r?\n/).forEach(function (line) {
            if (/^data:/.test(line)) data.push(line.slice(5).replace(/^ /, ''));
        });
        if (!data.length || data.join('\n') === '[DONE]') return null;
        try { return JSON.parse(data.join('\n')); } catch (_) { throw error('MCP_INVALID_RESPONSE'); }
    }
    function readSseMessage(stream, signal) {
        throwIfAborted(signal);
        if (stream.done) return Promise.reject(error('MCP_INVALID_RESPONSE'));
        var separator = /\r?\n\r?\n/.exec(stream.buffer);
        if (separator) {
            var eventText = stream.buffer.slice(0, separator.index);
            stream.buffer = stream.buffer.slice(separator.index + separator[0].length);
            var message = parseSseEvent(eventText);
            if (message) return Promise.resolve(message);
        }
        if (stream.closed) {
            stream.done = true;
            var remaining = stream.buffer;
            stream.buffer = '';
            var finalMessage = remaining ? parseSseEvent(remaining) : null;
            if (finalMessage) return Promise.resolve(finalMessage);
            return Promise.reject(error('MCP_INVALID_RESPONSE'));
        }
        var onAbort = function () { stream.reader.cancel().catch(function () {}); };
        if (signal) signal.addEventListener('abort', onAbort, { once: true });
        return stream.reader.read().then(function (part) {
            if (part.done) {
                stream.closed = true;
                stream.buffer += new TextDecoder().decode(part.value || new Uint8Array());
                return readSseMessage(stream, signal);
            }
            var value = part.value || new Uint8Array();
            stream.total += value.byteLength;
            if (stream.total > stream.maxBytes) {
                stream.done = true;
                return stream.reader.cancel().then(function () { throw error('MCP_RESULT_TOO_LARGE'); });
            }
            stream.buffer += new TextDecoder().decode(value, { stream: true });
            return readSseMessage(stream, signal);
        }).catch(function (e) {
            if (signal && signal.aborted) throw error('MCP_TIMEOUT');
            throw e;
        }).finally(function () {
            if (signal) signal.removeEventListener('abort', onAbort);
        });
    }
    function readPendingSseMessage(signal) {
        while (pendingSseStreams.length && pendingSseStreams[pendingSseStreams.length - 1].done) {
            pendingSseStreams.pop();
        }
        if (!pendingSseStreams.length) return Promise.reject(error('MCP_INVALID_RESPONSE'));
        return readSseMessage(pendingSseStreams[pendingSseStreams.length - 1], signal);
    }
    function readJsonResponse(response, maxBytes, signal, trackSse) {
        maxBytes = maxBytes || 65536;
        throwIfAborted(signal);
        var declared = Number(response.headers && response.headers.get('Content-Length'));
        if (Number.isFinite(declared) && declared > maxBytes) {
            if (response.body && typeof response.body.cancel === 'function') response.body.cancel().catch(function () {});
            throw error('MCP_RESULT_TOO_LARGE');
        }
        var contentType = response.headers && response.headers.get('Content-Type') || '';
        var isSse = /^text\/event-stream\b/i.test(contentType);
        function checkResponse(body) {
            if (!response.ok) {
                var statusCode = response.status === 401 ? 'MCP_UNAUTHENTICATED' :
                    (response.status === 403 ? 'FORBIDDEN' : 'MCP_UNAVAILABLE');
                throw error((body && body.code) || statusCode);
            }
            return body;
        }
        if (isSse && response.body && typeof response.body.getReader === 'function') {
            var stream = { reader: response.body.getReader(), buffer: '', total: 0, maxBytes: maxBytes,
                closed: false, done: false };
            if (trackSse) pendingSseStreams.push(stream);
            return readSseMessage(stream, signal).then(checkResponse).catch(function (e) {
                stream.reader.cancel().catch(function () {});
                stream.done = true;
                throw e;
            });
        }
        return response.text().then(function (text) {
            if (utf8Size(text) > maxBytes) throw error('MCP_RESULT_TOO_LARGE');
            if (!isSse) {
                var body = null;
                try { body = JSON.parse(text); } catch (e) {
                    if (response.ok) throw error('MCP_INVALID_RESPONSE');
                }
                return checkResponse(body);
            }
            var messages = [];
            text.split(/\r?\n\r?\n/).forEach(function (eventText) {
                var message = parseSseEvent(eventText);
                if (message) messages.push(message);
            });
            if (!messages.length) throw error('MCP_INVALID_RESPONSE');
            return checkResponse(messages[0]);
        });
    }
    function gpioCheck() {
        var hw = hardwareProvider && pairedDeviceId && hardwareProvider(pairedDeviceId);
        var chip = hw && String(hw.chip || '').replace('-', '').toLowerCase();
        var max = ({ esp32: 39, esp32c3: 21, esp32c6: 23, esp32s3: 48, esp32p4: 54 })[chip];
        var inputs = hw && hw.inputPins, outputs = hw && hw.outputPins;
        var listed = Array.isArray(inputs) && Array.isArray(outputs);
        if (!Number.isInteger(max)) max = 48;
        if (hw && Number.isInteger(hw.maxGpio)) max = Math.min(max, hw.maxGpio);
        if (!listed || !Array.isArray(hw.reservedPins) || !Number.isInteger(hw.maxGpio)) max = Math.min(max, 48);
        return function (pin, role) {
            return Number.isInteger(pin) && pin >= 0 && pin <= max &&
                !(hw && Array.isArray(hw.reservedPins) && hw.reservedPins.includes(pin)) &&
                (!listed || (role === 'in' ? inputs.includes(pin) : role === 'out' ? outputs.includes(pin) :
                    inputs.includes(pin) || outputs.includes(pin)));
        };
    }
    function validateDisplay(params, valid) {
        var pins = params.pins;
        var rgb = params.backend === 'rgb';
        var touch = params.touchBackend === undefined ? 'none' : params.touchBackend;
        var control = params.controlBackend === undefined ? 'none' : params.controlBackend;
        var osptek = rgb && params.rgbInitProfile === 'osptek_395_st7701s';
        var direct = rgb && params.driver === 'rgb565' && params.rgbInitProfile === 'rgb_800x480';
        var largeSpi = !rgb && params.driver === 'st7796';
        var required = direct ? [] : ['mosi', 'sclk'];
        if (!isObject(pins) || (rgb ? !direct && params.driver !== 'st7701' :
            params.backend !== 'spi_tft' || !largeSpi && !['st7789', 'ili9341'].includes(params.driver))) {
            throw error('AI_INVALID_TOOL_ARGUMENTS');
        }
        if (rgb) {
            if ((!direct && !osptek && params.rgbInitProfile !== 'st7701_type1') ||
                !Array.isArray(pins.rgbDataPins) || !pins.rgbDataPins.every(valid)) throw error('AI_INVALID_TOOL_ARGUMENTS');
            required.push('rgbDe', 'rgbHsync', 'rgbVsync', 'rgbPclk');
            if (!direct && !osptek) required.push('cs');
        } else required.push('cs', 'dc');
        if (control !== 'none') {
            if (!rgb || direct || !(osptek ? control === 'pca9557' : ['tca9554', 'ch32v003'].includes(control)) ||
                (touch !== 'none' && (pins.controlSda !== pins.touchSda || pins.controlScl !== pins.touchScl)))
                throw error('AI_INVALID_TOOL_ARGUMENTS');
            required.push('controlSda', 'controlScl');
        }
        if (largeSpi || direct) {
            if (params.width !== (direct ? 800 : 320) || params.height !== 480 ||
                (direct && params.rgbFrequency !== 18000000) ||
                (largeSpi && (!Number.isInteger(params.spiFrequency) ||
                    params.spiFrequency < (touch === 'none' ? 1000000 : 8000000) ||
                    params.spiFrequency > 12000000))) throw error('AI_INVALID_TOOL_ARGUMENTS');
        } else if (['width', 'height'].some(function (key) {
            var n = params[key];
            return n !== undefined && (!Number.isInteger(n) || (rgb ? n !== 480 : n < 128 || n > 320));
        }) || (!rgb && Math.min(params.width, params.height) > 240)) throw error('AI_INVALID_TOOL_ARGUMENTS');
        if (touch === 'cst816d' && params.spiFrequency !== undefined && (!Number.isInteger(params.spiFrequency) ||
            params.spiFrequency < 4000000 || params.spiFrequency > 80000000)) throw error('AI_INVALID_TOOL_ARGUMENTS');
        if (touch === 'gt911' || (touch === 'ft6336u' && osptek) ||
            (touch === 'cst816d' && !rgb && (params.i2cFrequency === undefined || [100000, 400000].includes(params.i2cFrequency))))
            required.push('touchSda', 'touchScl');
        else if (touch === 'xpt2046' && !rgb) {
            required.push('touchCs', 'touchMiso');
            if (['touchSda', 'touchScl', 'touchRst'].some(function (key) { return valid(pins[key]); }) ||
                ![0, 1].includes(params.touchSwapXY) ||
                ['X', 'Y'].some(function (axis) {
                    var a = params['touch' + axis + 'Min'], b = params['touch' + axis + 'Max'];
                    return !Number.isInteger(a) || !Number.isInteger(b) || Math.min(a, b) < 0 ||
                        Math.max(a, b) > 4095 || Math.abs(a - b) < 512;
                })) throw error('AI_INVALID_TOOL_ARGUMENTS');
        } else if (touch !== 'none') throw error('AI_INVALID_TOOL_ARGUMENTS');
        if (!required.every(function (key) { return valid(pins[key]); })) throw error('AI_INVALID_TOOL_ARGUMENTS');
        var used = new Set();
        function claim(pin, role) {
            if (pin === -1) return;
            if (!valid(pin, role) || used.has(pin)) throw error('AI_INVALID_TOOL_ARGUMENTS');
            used.add(pin);
        }
        Object.keys(pins).forEach(function (key) {
            var pin = pins[key];
            if (key === 'rgbDataPins') {
                if (!Array.isArray(pin) || pin.length !== 16 || (!rgb && pin.some(function (v) { return v !== -1; })))
                    throw error('AI_INVALID_TOOL_ARGUMENTS');
                pin.forEach(function (v) { claim(v, 'out'); });
                return;
            }
            var i2c = ['touchSda', 'touchScl', 'controlSda', 'controlScl'].includes(key);
            if (pin === -1 && (i2c || (direct && ['mosi', 'sclk'].includes(key)) || ['rgbPclk', 'rgbHsync', 'rgbVsync', 'rgbDe', 'cs', 'dc',
                'touchRst', 'touchInt', 'touchCs', 'touchMiso', 'rst', 'backlight'].includes(key))) return;
            if (!required.includes(key) && !['rst', 'backlight'].includes(key) &&
                !(key === 'touchInt' && touch !== 'none') &&
                !(key === 'touchRst' && ['gt911', 'ft6336u', 'cst816d'].includes(touch))) throw error('AI_INVALID_TOOL_ARGUMENTS');
            if (i2c && !valid(pin, 'in')) throw error('AI_INVALID_TOOL_ARGUMENTS');
            if (control !== 'none' && touch !== 'none' && key.startsWith('control')) return;
            claim(pin, key === 'touchInt' || key === 'touchMiso' ? 'in' : 'out');
        });
    }
    function validatePeripheral(peripheral) {
        if (!isObject(peripheral) || utf8Size(JSON.stringify(peripheral)) > 2048) throw error('AI_INVALID_TOOL_ARGUMENTS');
        var allowed = ['id', 'name', 'type', 'enabled', 'pinCount', 'pins', 'activeHigh', 'sampleInterval', 'params'];
        Object.keys(peripheral).forEach(function (key) {
            if (allowed.indexOf(key) < 0) throw error('AI_INVALID_TOOL_ARGUMENTS');
        });
        if (typeof peripheral.name !== 'string' || !peripheral.name || peripheral.name.length > 64 ||
            !Number.isInteger(peripheral.type) || peripheral.type < 1 || peripheral.type > 60 ||
            !Array.isArray(peripheral.pins) || peripheral.pins.length > 8) {
            throw error('AI_INVALID_TOOL_ARGUMENTS');
        }
        // Only validate the wire format here. Authorized device capabilities and
        // device preflight decide whether a particular GPIO or slot can be used.
        var type = peripheral.type, params = peripheral.params || {}, valid = gpioCheck();
        if (type === 39 || type === 56) {
            if (peripheral.pins.length) throw error('AI_INVALID_TOOL_ARGUMENTS');
            if (type === 56) validateDisplay(params, valid);
            else if (Object.keys(params).length !== 1 || typeof params.slotId !== 'string' ||
                params.slotId.length > 63 || !/^[A-Za-z0-9_.-]+\/[A-Za-z0-9_.-]+$/.test(params.slotId))
                throw error('AI_INVALID_TOOL_ARGUMENTS');
        } else if (!peripheral.pins.length && ![51, 57, 60].includes(type) &&
            !([38, 55].includes(type) && typeof params.busPeripheralId === 'string' &&
                /^[A-Za-z0-9_-]{1,40}$/.test(params.busPeripheralId))) throw error('AI_INVALID_TOOL_ARGUMENTS');
        peripheral.pins.forEach(function (pin) {
            if (!valid(pin)) throw error('AI_INVALID_TOOL_ARGUMENTS');
        });
        if (peripheral.id !== undefined && (typeof peripheral.id !== 'string' ||
            !/^[A-Za-z0-9_-]{1,40}$/.test(peripheral.id))) throw error('AI_INVALID_TOOL_ARGUMENTS');
        if (peripheral.enabled !== undefined && typeof peripheral.enabled !== 'boolean') throw error('AI_INVALID_TOOL_ARGUMENTS');
        if (peripheral.params !== undefined && !isObject(peripheral.params)) throw error('AI_INVALID_TOOL_ARGUMENTS');
        if (peripheral.activeHigh !== undefined && typeof peripheral.activeHigh !== 'boolean') throw error('AI_INVALID_TOOL_ARGUMENTS');
        if (peripheral.pinCount !== undefined && peripheral.pinCount !== peripheral.pins.length) throw error('AI_INVALID_TOOL_ARGUMENTS');
        if (peripheral.sampleInterval !== undefined && (!Number.isInteger(peripheral.sampleInterval) ||
            peripheral.sampleInterval < 20 || peripheral.sampleInterval > 3600000)) throw error('AI_INVALID_TOOL_ARGUMENTS');
    }
    function containsForbiddenSecret(value) {
        if (!value || typeof value !== 'object') return false;
        return Object.keys(value).some(function (key) {
            if (['password', 'mqttSecret', 'authCode', 'apiKey', 'authorization', 'authHeader'].indexOf(key) >= 0) return true;
            return containsForbiddenSecret(value[key]);
        });
    }
    function validateModelCall(call) {
        if (!isObject(call) || Object.keys(call).length !== 3 || typeof call.toolCallId !== 'string' ||
            !call.toolCallId || call.toolCallId.length > 128 || typeof call.name !== 'string' ||
            !Object.prototype.hasOwnProperty.call(MODEL_TOOLS, call.name) || !isObject(call.arguments)) {
            throw error('AI_INVALID_TOOL_CALL');
        }
        var allowed = MODEL_TOOLS[call.name];
        var keys = Object.keys(call.arguments);
        for (var i = 0; i < keys.length; i++) {
            if (allowed.indexOf(keys[i]) < 0) throw error('AI_INVALID_TOOL_ARGUMENTS');
        }
        if (containsForbiddenSecret(call.arguments)) throw error('AI_INVALID_TOOL_ARGUMENTS');
        var required = REQUIRED[call.name] || [];
        for (var j = 0; j < required.length; j++) {
            var value = call.arguments[required[j]];
            if (value === undefined || value === null || value === '') throw error('AI_INVALID_TOOL_ARGUMENTS');
        }
        if (call.name === 'upsert_peripheral') validatePeripheral(call.arguments.peripheral);
        if (call.name === 'request_document_upload') {
            var size = call.arguments.sizeBytes;
            var digest = call.arguments.sha256;
            if (!Number.isInteger(size) || size < 1 || size > 20971520 || !/^[0-9a-f]{64}$/.test(digest)) {
                throw error('AI_INVALID_TOOL_ARGUMENTS');
            }
        }
    }
    function isLoopbackHttpBase(value) {
        var match = /^http:\/\/(127\.0\.0\.1|localhost)(?::(\d+))?(?:\/)?$/.exec(value);
        if (!match) return false;
        return !match[2] || (Number(match[2]) >= 1 && Number(match[2]) <= 65535);
    }
    // 仅在明确退出、切换配置或离页时释放协议会话，失败由服务端空闲回收兜底。
    function releaseSession() {
        var previous = sessionId;
        sessionGeneration++;
        sessionId = '';
        initializing = null;
        if (!previous || !cloudBase || !oauthToken) return;
        var controller = new AbortController();
        var timer = setTimeout(function () { controller.abort(); }, 5000);
        try {
            Promise.resolve(window.fetch(cloudBase + '/mcp', {
                method: 'DELETE', credentials: 'omit', redirect: 'error', keepalive: true, signal: controller.signal,
                headers: { 'Authorization': 'Bearer ' + oauthToken, 'Mcp-Session-Id': previous,
                    'MCP-Protocol-Version': MCP_PROTOCOL_VERSION }
            })).catch(function () {}).finally(function () { clearTimeout(timer); });
        } catch (_) { clearTimeout(timer); }
    }
    function configure(options) {
        options = options || {};
        var nextCloudBase = typeof options.cloudBase === 'string' ? options.cloudBase.replace(/\/+$/, '') : '';
        if (!/^https:\/\//.test(nextCloudBase) && !isLoopbackHttpBase(nextCloudBase)) {
            throw error('AI_INVALID_MCP_CONFIG');
        }
        var nextOauthToken = typeof options.oauthToken === 'string' ? options.oauthToken : '';
        if (!nextOauthToken || nextOauthToken.length > 2048 || /[\r\n]/.test(nextOauthToken)) {
            throw error('MCP_UNAUTHENTICATED');
        }
        closePendingSseStreams();
        releaseSession();
        cloudBase = nextCloudBase;
        oauthToken = nextOauthToken;
        pairedDeviceId = typeof options.deviceId === 'string' ? options.deviceId : '';
        baseRevisionProvider = typeof options.getBaseRevision === 'function' ? options.getBaseRevision : null;
        hardwareProvider = typeof options.getDeviceHardware === 'function' ? options.getDeviceHardware : null;
        confirmHandler = typeof options.confirm === 'function' ? options.confirm : null;
        defaultTimeoutMs = Number.isInteger(options.timeoutMs) ? Math.min(130000, Math.max(1, options.timeoutMs)) : 0;
        sessionId = '';
        initializing = null;
        providerCatalogTools = [];
        providerCatalogVersion = '';
        try { sessionStorage.setItem('fastbee.mcp.oauth.session', oauthToken); } catch (_) {}
        if (!listenersBound) {
            listenersBound = true;
            window.addEventListener('pagehide', function () { cancelAll(); releaseSession(); });
        }
    }
    function updateOAuthToken(token) {
        var nextOauthToken = typeof token === 'string' ? token : '';
        if (!nextOauthToken || nextOauthToken.length > 2048 || /[\r\n]/.test(nextOauthToken)) {
            throw error('MCP_UNAUTHENTICATED');
        }
        oauthToken = nextOauthToken;
        try { sessionStorage.setItem('fastbee.mcp.oauth.session', oauthToken); } catch (_) {}
    }
    function postWithResponse(payload, signal, allowEmpty) {
        throwIfAborted(signal);
        var controller = new AbortController();
        var abort = function () { controller.abort(); };
        var requestToken = oauthToken;
        var requestSession = sessionId;
        var generation = sessionGeneration;
        if (signal) signal.addEventListener('abort', abort, { once: true });
        var headers = { 'Content-Type': 'application/json', 'Accept': 'application/json, text/event-stream',
            'Authorization': 'Bearer ' + oauthToken };
        if (sessionId) {
            headers['Mcp-Session-Id'] = sessionId;
            headers['MCP-Protocol-Version'] = MCP_PROTOCOL_VERSION;
        }
        return window.fetch(cloudBase + (screenDesign ? '/mcp?screenDesign=1' : '/mcp'), {
            method: 'POST', credentials: 'omit', signal: controller.signal,
            headers: headers,
            body: JSON.stringify(payload)
        }).then(function (response) {
            if (generation !== sessionGeneration) throw error('MCP_SESSION_ROTATED');
            if (response.status === 404 && requestSession && requestSession === sessionId) {
                sessionId = '';
                throw error('MCP_SESSION_MISSING');
            }
            if (response.status === 202) {
                if (allowEmpty) return { body: null, response: response };
                return readPendingSseMessage(signal).then(function (body) {
                    return { body: body, response: response };
                });
            }
            var maxBytes = payload.method === 'tools/list' ? 262144 : 65536;
            return readJsonResponse(response, maxBytes, signal, true).then(function (body) {
                return { body: body, response: response };
            });
        }).catch(function (e) {
            var code = normalizeError(e, controller.signal);
            if (['MCP_UNAUTHENTICATED', 'SESSION_EXPIRED', 'SESSION_REVOKED'].indexOf(code) >= 0 &&
                oauthToken && oauthToken !== requestToken) {
                throw error('MCP_SESSION_ROTATED');
            }
            throw e;
        }).finally(function () {
            if (signal) signal.removeEventListener('abort', abort);
        });
    }
    function ensureSession(signal) {
        throwIfAborted(signal);
        if (initializing) return initializing;
        if (sessionId) return Promise.resolve(sessionId);
        var generation = sessionGeneration;
        var id = nextId++;
        initializing = postWithResponse({ jsonrpc: '2.0', id: id, method: 'initialize', params: {
            protocolVersion: MCP_PROTOCOL_VERSION, capabilities: { elicitation: { form: {} } },
            clientInfo: { name: 'fastbee-device-ai', version: '1.0' } } }, signal, false).then(function (exchange) {
            var body = exchange.body;
            var newSessionId = exchange.response.headers && exchange.response.headers.get('Mcp-Session-Id');
            if (!newSessionId || !body || body.id !== id || body.error || !isObject(body.result)) {
                throw error('MCP_INVALID_RESPONSE');
            }
            if (generation !== sessionGeneration) throw error('MCP_SESSION_ROTATED');
            sessionId = newSessionId;
            return postWithResponse({ jsonrpc: '2.0', method: 'notifications/initialized' }, signal, true);
        }).then(function () {
            if (generation !== sessionGeneration) throw error('MCP_SESSION_ROTATED');
            return sessionId;
        }).catch(function (e) {
            if (generation === sessionGeneration) sessionId = '';
            throw e;
        }).finally(function () {
            if (generation === sessionGeneration) initializing = null;
        });
        return initializing;
    }
    function post(payload, signal) {
        var generation = sessionGeneration;
        function send() {
            return ensureSession(signal).then(function () {
                if (generation !== sessionGeneration) throw error('MCP_SESSION_ROTATED');
                return postWithResponse(payload, signal, false);
            }).then(function (exchange) { return exchange.body; });
        }
        return send().catch(function (e) {
            if (generation !== sessionGeneration || !e || e.message !== 'MCP_SESSION_MISSING') throw e;
            // 仅对明确的会话不存在响应恢复一次；不重发写入、硬件读取或人工确认。
            var name = payload.params && payload.params.name;
            if (payload.method === 'tools/list' || (payload.method === 'tools/call' &&
                ['get_device_capabilities', 'get_device_status', 'get_device_config_section', 'list_peripherals',
                    'list_execution_rules', 'get_configuration_draft', 'get_configuration_operation',
                    'get_configuration_history', 'list_documents', 'get_document_status'].indexOf(name) >= 0)) {
                return send();
            }
            throw error('MCP_UNAVAILABLE');
        });
    }
    function decodeCallToolResult(result) {
        if (!isObject(result)) throw error('MCP_INVALID_RESPONSE');
        var standard = Object.prototype.hasOwnProperty.call(result, 'content') ||
            Object.prototype.hasOwnProperty.call(result, 'structuredContent') ||
            Object.prototype.hasOwnProperty.call(result, 'isError');
        if (!standard) return result;
        var payload;
        if (isObject(result.structuredContent)) {
            payload = result.structuredContent;
        } else {
            if (!Array.isArray(result.content) || result.content.length !== 1 ||
                !isObject(result.content[0]) || result.content[0].type !== 'text' ||
                typeof result.content[0].text !== 'string') throw error('MCP_INVALID_RESPONSE');
            try { payload = JSON.parse(result.content[0].text); } catch (_) { throw error('MCP_INVALID_RESPONSE'); }
            if (!isObject(payload)) throw error('MCP_INVALID_RESPONSE');
        }
        if (result.isError === true) {
            throw error(typeof payload.code === 'string' ? payload.code : 'MCP_TOOL_FAILED');
        }
        return payload;
    }
    function prepareArguments(name, args) {
        var prepared = Object.assign({}, args || {});
        if (DEVICE_CONTEXT_TOOLS.indexOf(name) >= 0 || name === 'request_document_upload') {
            if (!pairedDeviceId) return Promise.reject(error('MCP_DEVICE_CONTEXT_REQUIRED'));
            prepared.deviceId = pairedDeviceId;
        }
        if (name === 'create_config_draft' || name === 'copy_configuration_template') {
            if (!baseRevisionProvider) return Promise.reject(error('MCP_DEVICE_CONTEXT_REQUIRED'));
            return Promise.resolve(baseRevisionProvider()).then(function (revision) {
                if (typeof revision !== 'string' || !revision || revision.length > 128) {
                    throw error('MCP_INVALID_RESPONSE');
                }
                prepared.baseRevision = revision;
                return prepared;
            });
        }
        if (name === 'start_configuration_workflow') {
            if (!pairedDeviceId) return Promise.reject(error('MCP_DEVICE_CONTEXT_REQUIRED'));
            prepared.input = Object.assign({}, prepared.input || {}, { deviceId: pairedDeviceId });
        }
        return Promise.resolve(prepared);
    }
    function confirmationContent(body) {
        var schema = body && body.params && body.params.requestedSchema;
        var property = schema && schema.properties && schema.properties.confirmationText;
        return { confirmationText: property && typeof property.const === 'string' && property.const ? property.const : '确认执行' };
    }
    function rpc(name, args, trusted, signal) {
        var id = nextId++;
        return prepareArguments(name, args).then(function (prepared) {
            return post({ jsonrpc: '2.0', id: id, method: 'tools/call', params: { name: name, arguments: prepared } }, signal);
        }).then(function message(body) {
            if (body && body.method === 'elicitation/create') {
                if (!trusted || !confirmHandler) return Promise.reject(error('AI_CONFIRMATION_REQUIRED'));
                return Promise.resolve(confirmHandler({ message: body.params && body.params.message,
                    risk: body.params && body.params.risk })).then(function (accepted) {
                    if (!accepted) throw error('CONFIRMATION_REJECTED');
                    return post({ jsonrpc: '2.0', id: body.id, result: {
                        action: 'accept', content: confirmationContent(body) } }, signal).then(message);
                });
            }
            if (!body || body.id !== id) throw error('MCP_INVALID_RESPONSE');
            if (body.error) throw error((typeof body.error.message === 'string' && body.error.message) || body.error.code || 'MCP_TOOL_FAILED');
            closePendingSseStreams();
            return decodeCallToolResult(body.result);
        }).catch(function (e) {
            closePendingSseStreams();
            throw e;
        });
    }
    function rpcTrustedWrite(name, args, signal) {
        var id = nextId++;
        var elicitationSeen = false;
        var accepted = false;
        var apply = name === 'apply_configuration_draft';
        var serverError = false;
        var operationId;
        throwIfAborted(signal);
        return post({ jsonrpc: '2.0', id: id, method: 'tools/call', params: { name: name, arguments: args } }, signal)
            .then(function message(body) {
                throwIfAborted(signal);
                if (body && body.method === 'elicitation/create') {
                    if (elicitationSeen || accepted) throw error('AI_UNEXPECTED_CONFIRMATION');
                    if (!confirmHandler) throw error('AI_CONFIRMATION_REQUIRED');
                    elicitationSeen = true;
                    return Promise.resolve(confirmHandler({ message: body.params && body.params.message,
                        risk: body.params && body.params.risk })).then(function (humanAccepted) {
                        throwIfAborted(signal);
                        if (!humanAccepted) throw error('CONFIRMATION_REJECTED');
                        accepted = true;
                        return post({ jsonrpc: '2.0', id: body.id, result: {
                            action: 'accept', content: confirmationContent(body) } }, signal).then(message);
                    });
                }
                if (!body || body.id !== id) throw error('MCP_INVALID_RESPONSE');
                if (body.error) {
                    serverError = true;
                    throw error((typeof body.error.message === 'string' && body.error.message) || body.error.code || 'MCP_TOOL_FAILED');
                }
                if (!elicitationSeen || !accepted) throw error('AI_CONFIRMATION_REQUIRED');
                closePendingSseStreams();
                serverError = !!body.result && body.result.isError === true;
                var result = decodeCallToolResult(body.result);
                if (!apply) return result;
                if (result.draftId && result.draftId !== args.draftId) throw error('MCP_INVALID_RESPONSE');
                if (typeof result.operationId === 'string' && result.operationId.trim()) operationId = result.operationId;
                if (result.state === 'FAILED' || result.state === 'REJECTED') return result;
                if (!operationId || !['SUCCEEDED', 'APPLYING', 'PENDING', 'ACCEPTED', 'PARTIAL', 'UNKNOWN',
                    'PARTIAL_APPLY', 'PARTIAL_ROLLBACK', 'ROLLING_BACK', 'ROLLED_BACK', 'UPLOAD_REQUIRED'].includes(result.state) ||
                    (result.state === 'SUCCEEDED' && (!Array.isArray(result.steps) || !result.steps.length ||
                        !result.steps.every(function (step) {
                            return isObject(step) && typeof step.accepted === 'boolean' &&
                                typeof step.persisted === 'boolean' && typeof step.readback === 'boolean';
                        })))) throw error('MCP_INVALID_RESPONSE');
                if (result.state === 'UNKNOWN') result.draftId = args.draftId;
                return result;
            }).catch(function (e) {
                closePendingSseStreams();
                // Once accepted, a broken reply is not evidence of rejection. Only read back this draft.
                if (accepted && apply && !(serverError &&
                    /^(?:DRAFT_CONFLICT|REVISION_CONFLICT|DRAFT_NOT_FOUND|DRAFT_EXPIRED|CONFIRMATION_(?:REJECTED|EXPIRED|REQUIRED)|FORBIDDEN|UNAUTHORIZED|VALIDATION_FAILED|PRECHECK_FAILED|CAPABILITY_UNSUPPORTED|DEVELOPER_MODE_DISABLED)$/.test(e.message))) {
                    var unknown = { state: 'UNKNOWN', draftId: args.draftId, errorCode: 'OUTCOME_UNKNOWN' };
                    if (operationId) unknown.operationId = operationId;
                    return unknown;
                }
                throw e;
            });
    }
    function executeModelCall(call, signal) {
        try { validateModelCall(call); } catch (e) { return Promise.reject(e); }
        return rpc(call.name, call.arguments, false, signal).then(function (result) {
            if (utf8Size(JSON.stringify(result)) > 16384) throw error('MCP_RESULT_TOO_LARGE');
            return result;
        });
    }
    function executeJob(job) {
        if (!job || typeof job.jobId !== 'string' || job.state !== 'awaiting_tool' || active[job.jobId]) {
            return Promise.reject(error('AI_INVALID_JOB'));
        }
        var call = job.toolCall;
        try { validateModelCall(call); } catch (e) { return Promise.reject(e); }
        var controller = new AbortController();
        var timeout = setTimeout(function () { controller.abort('timeout'); }, timeoutForTool(call.name));
        active[job.jobId] = controller;
        var resultText = '';
        var resultError = '';
        return executeModelCall(call, controller.signal).then(function (result) {
            resultText = JSON.stringify(result);
        }).catch(function (e) {
            resultError = utf8Truncate(normalizeError(e, controller.signal), 128);
        }).then(function () {
            var body = { toolCallId: call.toolCallId };
            if (resultError) body.error = resultError;
            else body.result = resultText;
            return apiPostJson('/api/ai/jobs/' + encodeURIComponent(job.jobId) + '/tool-result', body);
        }).then(function (response) {
            if (!response || response.success !== true || !response.data || response.data.accepted !== true) {
                throw error((response && (response.error || response.code)) || 'AI_STALE_TOOL_RESULT');
            }
            if (resultError) return { error: resultError };
            var detail = { jobId: job.jobId, toolCallId: call.toolCallId, name: call.name, result: JSON.parse(resultText) };
            window.dispatchEvent(new CustomEvent('fastbee:ai-tool-result', { detail: detail }));
            return detail.result;
        }).finally(function () {
            clearTimeout(timeout);
            delete active[job.jobId];
        });
    }
    function applyDraft(draftId, options) {
        if (!options || options.humanConfirmed !== true || typeof draftId !== 'string' || !draftId) {
            return Promise.reject(error('AI_CONFIRMATION_REQUIRED'));
        }
        var key = 'apply:' + draftId;
        if (active[key]) return Promise.reject(error('AI_JOB_ACTIVE'));
        var controller = new AbortController();
        active[key] = controller;
        var timeout = setTimeout(function () { controller.abort(); }, timeoutForTool('apply_configuration_draft'));
        return rpcTrustedWrite('apply_configuration_draft', { draftId: draftId }, controller.signal).then(function (result) {
            window.dispatchEvent(new CustomEvent('fastbee:ai-tool-result', { detail: {
                draftId: draftId, name: 'apply_configuration_draft', result: result, humanConfirmed: true } }));
            return result;
        }).catch(function (e) {
            throw error(normalizeError(e, controller.signal));
        }).finally(function () {
            clearTimeout(timeout);
            delete active[key];
        });
    }
    function testMqttConfiguration(draftId, options) {
        if (!options || options.humanConfirmed !== true || typeof draftId !== 'string' || !draftId) {
            return Promise.reject(error('AI_CONFIRMATION_REQUIRED'));
        }
        var key = 'mqtt-test:' + draftId;
        if (active[key]) return Promise.reject(error('AI_JOB_ACTIVE'));
        var controller = new AbortController();
        active[key] = controller;
        var timeout = setTimeout(function () { controller.abort(); }, timeoutForTool('test_mqtt_configuration'));
        return rpcTrustedWrite('test_mqtt_configuration', { draftId: draftId }, controller.signal)
            .then(function (result) {
                window.dispatchEvent(new CustomEvent('fastbee:ai-tool-result', { detail: {
                    draftId: draftId, name: 'test_mqtt_configuration', result: result, humanConfirmed: true } }));
                return result;
            }).catch(function (e) { throw error(normalizeError(e, controller.signal)); })
            .finally(function () { clearTimeout(timeout); delete active[key]; });
    }
    function callTrustedTool(name, args, signal) {
        if (['apply_configuration_draft', 'rollback_configuration_operation', 'test_mqtt_configuration',
            'set_execution_rule_enabled', 'set_rule_script_enabled', 'delete_document'].indexOf(name) >= 0) {
            return Promise.reject(error('AI_CONFIRMATION_REQUIRED'));
        }
        if (signal) return rpc(name, args, false, signal);
        var controller = new AbortController();
        var timeout = setTimeout(function () { controller.abort(); }, timeoutForTool(name));
        return rpc(name, args, false, controller.signal).finally(function () { clearTimeout(timeout); });
    }
    function oauthBytes(count) {
        if (!window.crypto || !window.crypto.getRandomValues) throw error('MCP_PKCE_UNAVAILABLE');
        var bytes = new Uint8Array(count);
        window.crypto.getRandomValues(bytes);
        return bytes;
    }
    function oauthBase64Url(bytes) {
        var binary = '';
        bytes.forEach(function (byte) { binary += String.fromCharCode(byte); });
        return btoa(binary).replace(/\+/g, '-').replace(/\//g, '_').replace(/=+$/g, '');
    }
    function oauthSha256Fallback(bytes) {
        var K = [0x428a2f98,0x71374491,0xb5c0fbcf,0x59f6f582,0x3956c25b,0x59f111f1,0x923f82a4,0xab1c5ed5,
            0xd807aa98,0x12835b01,0x243185be,0x550c7dc3,0x72be5d74,0x80deb1fe,0x9bdc06a7,0xc19bf174,
            0xe49b69c1,0xefbe4786,0x0fc19dc6,0x240ca1cc,0x2de92c6f,0x4a7484aa,0x5cb0a9dc,0x76f988da,
            0x983e5152,0xa831c66d,0xb00327c8,0xbf597fc7,0xc6e00bf3,0xd5a79147,0x06ca6351,0x14292967,
            0x27b70a85,0x2e1b2138,0x4d2c6dfc,0x53380d13,0x650a7354,0x766a0abb,0x81c2c92e,0x92722c85,
            0xa2bfe8a1,0xa81a664b,0xc24b8b70,0xc76c51a3,0xd192e819,0xd6990624,0xf40e3585,0x106aa070,
            0x19a4c116,0x1e376c08,0x2748774c,0x34b0bcb5,0x391c0cb3,0x4ed8aa4a,0x5b9cca4f,0x682e6ff3];
        var H = [0x6a09e667,0xbb67ae85,0x3c6ef372,0xa54ff53a,0x510e527f,0x9b05688c,0x1f83d9ab,0x5be0cd19];
        var total = ((bytes.length + 72) >> 6) << 6;
        var data = new Uint8Array(total);
        data.set(bytes);
        data[bytes.length] = 0x80;
        var bits = bytes.length * 8;
        for (var n = 0; n < 8; n++) data[total - 1 - n] = n < 4 ? (bits >>> (n * 8)) & 255 : 0;
        var w = new Uint32Array(64);
        var rotr = function (x, n) { return (x >>> n) | (x << (32 - n)); };
        for (var offset = 0; offset < total; offset += 64) {
            for (var t = 0; t < 64; t++) {
                if (t < 16) {
                    var p = offset + t * 4;
                    w[t] = ((data[p] << 24) | (data[p + 1] << 16) | (data[p + 2] << 8) | data[p + 3]) >>> 0;
                } else {
                    var s0 = rotr(w[t - 15], 7) ^ rotr(w[t - 15], 18) ^ (w[t - 15] >>> 3);
                    var s1 = rotr(w[t - 2], 17) ^ rotr(w[t - 2], 19) ^ (w[t - 2] >>> 10);
                    w[t] = (w[t - 16] + s0 + s1 + w[t - 7] + K[t]) >>> 0;
                }
            }
            var a=H[0],b=H[1],c=H[2],d=H[3],e=H[4],f=H[5],g=H[6],h=H[7];
            for (var i = 0; i < 64; i++) {
                var S1 = rotr(e, 6) ^ rotr(e, 11) ^ rotr(e, 25);
                var temp1 = (h + S1 + ((e & f) ^ (~e)) + K[i] + w[i]) >>> 0;
                var S0 = rotr(a, 2) ^ rotr(a, 13) ^ rotr(a, 22);
                var temp2 = (S0 + ((a & b) ^ (a & c) ^ (b & c))) >>> 0;
                h=g;g=f;f=e;e=(d + temp1) >>> 0;d=c;c=b;b=a;a=(temp1 + temp2) >>> 0;
            }
            H[0]=(H[0]+a)>>>0;H[1]=(H[1]+b)>>>0;H[2]=(H[2]+c)>>>0;H[3]=(H[3]+d)>>>0;
            H[4]=(H[4]+e)>>>0;H[5]=(H[5]+f)>>>0;H[6]=(H[6]+g)>>>0;H[7]=(H[7]+h)>>>0;
        }
        var output = new Uint8Array(32);
        H.forEach(function (value, index) {
            output[index * 4] = value >>> 24;
            output[index * 4 + 1] = (value >>> 16) & 255;
            output[index * 4 + 2] = (value >>> 8) & 255;
            output[index * 4 + 3] = value & 255;
        });
        return output;
    }
    function oauthSha256(text) {
        var bytes = new TextEncoder().encode(text);
        if (window.crypto && window.crypto.subtle) {
            return window.crypto.subtle.digest('SHA-256', bytes).then(function (digest) {
                return oauthBase64Url(new Uint8Array(digest));
            });
        }
        return Promise.resolve(oauthBase64Url(oauthSha256Fallback(bytes)));
    }
    function beginOAuth(options) {
        options = options || {};
        if (!/^https:\/\//.test(options.authorizationEndpoint || '') || !/^https:\/\//.test(options.tokenEndpoint || '') ||
            typeof options.clientId !== 'string' || !options.clientId || typeof options.redirectUri !== 'string' ||
            !options.redirectUri) return Promise.reject(error('AI_INVALID_MCP_CONFIG'));
        var allowedRedirects = Array.isArray(options.allowedRedirects) ? options.allowedRedirects : [options.redirectUri];
        if (allowedRedirects.indexOf(options.redirectUri) < 0) return Promise.reject(error('MCP_OAUTH_REDIRECT_INVALID'));
        var state = oauthBase64Url(oauthBytes(24));
        var nonce = oauthBase64Url(oauthBytes(24));
        var verifier = oauthBase64Url(oauthBytes(48));
        return oauthSha256(verifier).then(function (challenge) {
            var record = { state: state, nonce: nonce, verifier: verifier, createdAt: Date.now(),
                tokenEndpoint: options.tokenEndpoint, clientId: options.clientId, redirectUri: options.redirectUri };
            try { sessionStorage.setItem('fastbee.mcp.oauth.pkce', JSON.stringify(record)); } catch (_) {}
            var url = new URL(options.authorizationEndpoint);
            url.searchParams.set('response_type', 'code');
            url.searchParams.set('client_id', options.clientId);
            url.searchParams.set('redirect_uri', options.redirectUri);
            url.searchParams.set('scope', (options.scopes || []).join(' '));
            url.searchParams.set('state', state);
            url.searchParams.set('nonce', nonce);
            url.searchParams.set('code_challenge', challenge);
            url.searchParams.set('code_challenge_method', 'S256');
            return { url: url.toString(), state: state };
        });
    }
    function completeOAuth(input) {
        input = input || {};
        var record = null;
        try { record = JSON.parse(sessionStorage.getItem('fastbee.mcp.oauth.pkce') || 'null'); } catch (_) {}
        try { sessionStorage.removeItem('fastbee.mcp.oauth.pkce'); } catch (_) {}
        if (!record || !input.code || !input.state || record.state !== input.state ||
            Date.now() - record.createdAt > 600000) return Promise.reject(error('MCP_OAUTH_STATE_INVALID'));
        var body = new URLSearchParams();
        body.set('grant_type', 'authorization_code');
        body.set('code', input.code);
        body.set('redirect_uri', record.redirectUri);
        body.set('client_id', record.clientId);
        body.set('code_verifier', record.verifier);
        return window.fetch(record.tokenEndpoint, { method: 'POST', credentials: 'omit', redirect: 'error',
            headers: { 'Content-Type': 'application/x-www-form-urlencoded' }, body: body.toString() })
            .then(function (response) {
                return response.json().then(function (data) {
                    if (!response.ok || !data || typeof data.access_token !== 'string' || !data.access_token ||
                        typeof data.token_type !== 'string' || data.token_type.toLowerCase() !== 'bearer') {
                        throw error('MCP_UNAUTHENTICATED');
                    }
                    try { sessionStorage.setItem('fastbee.mcp.oauth.session', data.access_token); } catch (_) {}
                    return { tokenType: 'Bearer', expiresIn: data.expires_in || null, scope: data.scope || '' };
                }, function () { throw error('MCP_INVALID_RESPONSE'); });
            });
    }
    function compactCatalogValue(value) {
        if (Array.isArray(value)) return value.map(compactCatalogValue);
        if (!isObject(value)) return value;
        var compact = {};
        Object.keys(value).forEach(function (key) {
            if (key !== 'description' && key !== 'title' && key !== '$schema') compact[key] = compactCatalogValue(value[key]);
        });
        return compact;
    }
    function normalizeProviderCatalog(tools) {
        var normalized = [];
        var seen = Object.create(null);
        var version = '';
        tools.forEach(function (tool) {
            if (!isObject(tool) || typeof tool.name !== 'string' || !tool.name) throw error('MCP_TOOL_CATALOG_INVALID');
            if (tool.name === 'get_screen_design_context' || tool.name === 'upsert_screen_layout') {
                var writing = tool.name === 'upsert_screen_layout';
                var props = writing ? ['deviceId','draftId','expectedVersion','layout'] : ['deviceId','kind','page','sourceRef'];
                var shape = tool.inputSchema;
                if (!screenDesign || screenTools.includes(tool.name) || !shape || shape.type !== 'object' ||
                    shape.additionalProperties !== false || !isObject(shape.properties) || !Array.isArray(shape.required) ||
                    Object.keys(shape.properties).sort().join() !== props.join() ||
                    shape.required.slice().sort().join() !== (writing ? props.join() : 'deviceId') ||
                    !tool._meta || tool._meta.scope !== (writing ? 'CLOUD_WRITE' : 'READ')) {
                    throw error('MCP_TOOL_CATALOG_INVALID');
                }
                screenTools.push(tool.name);
            }
            if (TRUSTED_ONLY_TOOLS.indexOf(tool.name) >= 0) return;
            if (!Object.prototype.hasOwnProperty.call(MODEL_TOOLS, tool.name) || seen[tool.name]) {
                throw error('MCP_TOOL_CATALOG_INVALID');
            }
            var meta = tool._meta;
            if (!isObject(meta) || typeof meta.catalogVersion !== 'string' || !meta.catalogVersion ||
                meta.catalogVersion.length > 128 || (version && version !== meta.catalogVersion) ||
                ['READ', 'CLOUD_WRITE'].indexOf(meta.scope) < 0 || ['LOW', 'MEDIUM'].indexOf(meta.risk) < 0 ||
                !Number.isInteger(meta.deadlineMs) || meta.deadlineMs < 1 || meta.deadlineMs > 130000 ||
                !Number.isInteger(meta.maxResultBytes) || meta.maxResultBytes < 1 || meta.maxResultBytes > 65536) {
                throw error('MCP_TOOL_CATALOG_INVALID');
            }
            version = meta.catalogVersion;
            var schema = tool.inputSchema;
            if (!isObject(schema) || schema.type !== 'object' || schema.additionalProperties !== false ||
                !isObject(schema.properties)) throw error('MCP_TOOL_CATALOG_INVALID');
            schema = compactCatalogValue(schema);
            delete schema.properties.deviceId;
            if (tool.name === 'create_config_draft' || tool.name === 'copy_configuration_template') {
                delete schema.properties.baseRevision;
            }
            var allowed = MODEL_TOOLS[tool.name];
            var keys = Object.keys(schema.properties);
            if (keys.length !== allowed.length || allowed.some(function (key) { return !schema.properties[key]; })) {
                throw error('MCP_TOOL_CATALOG_INVALID');
            }
            var required = Array.isArray(schema.required) ? schema.required.filter(function (key) {
                return key !== 'deviceId' && ((tool.name !== 'create_config_draft' &&
                    tool.name !== 'copy_configuration_template') || key !== 'baseRevision');
            }) : [];
            var expected = REQUIRED[tool.name] || [];
            if (required.length !== expected.length || expected.some(function (key) { return required.indexOf(key) < 0; })) {
                throw error('MCP_TOOL_CATALOG_INVALID');
            }
            schema.required = required;
            seen[tool.name] = true;
            normalized.push({ name: tool.name, description: String(tool.description || '').slice(0, 240), inputSchema: schema });
        });
        if (!version || !seen.get_device_capabilities) throw error('MCP_TOOL_CATALOG_INVALID');
        return { version: version, tools: normalized };
    }
    function normalizeTaskPack(pack) {
        var normalized = pack || activeTaskPack || 'full';
        if (!Object.prototype.hasOwnProperty.call(TASK_PACKS, normalized)) throw error('AI_TASK_PACK_UNSUPPORTED');
        return normalized;
    }
    function providerCatalog(pack) {
        var selected = normalizeTaskPack(pack);
        var allowed = TASK_PACKS[selected];
        var localTool = { type: 'function', function: {
            name: 'create_dht_sensor', description: 'Create a DHT sensor proposal',
            parameters: { type: 'object', additionalProperties: false,
                properties: { name: { type: 'string' }, pin: { type: 'integer' }, activeHigh: { type: 'boolean' } },
                required: ['name', 'pin'] }
        } };
        var cloudTools = providerCatalogTools.filter(function (tool) {
            return tool.name === 'get_device_capabilities' || !allowed || allowed.indexOf(tool.name) >= 0;
        }).map(function (tool) {
            return { type: 'function', function: {
                name: tool.name,
                description: tool.description || 'Call the named MCP tool through the browser',
                parameters: tool.inputSchema || { type: 'object' }
            } };
        });
        return { version: providerCatalogVersion, deviceId: pairedDeviceId,
            channel: 'DEVICE_AI_MCP', taskPack: selected, tools: cloudTools.concat([localTool]) };
    }
    function selectTaskPack(pack) {
        activeTaskPack = normalizeTaskPack(pack);
        return providerCatalog(activeTaskPack);
    }
    function resume(options) {
        options = options || {};
        var token = '';
        try { token = sessionStorage.getItem('fastbee.mcp.oauth.session') || ''; } catch (_) {}
        if (!token) return Promise.reject(error('MCP_UNAUTHENTICATED'));
        if (!options.cloudBase || !options.deviceId) return Promise.reject(error('MCP_DEVICE_CONTEXT_REQUIRED'));
        screenDesign = options.screenDesign === true;
        screenTools = [];
        activeTaskPack = normalizeTaskPack(options.taskPack);
        configure({ cloudBase: options.cloudBase, oauthToken: token, deviceId: options.deviceId,
            getBaseRevision: options.getBaseRevision, getDeviceHardware: options.getDeviceHardware,
            confirm: options.confirm, timeoutMs: options.timeoutMs });
        var controller = new AbortController();
        var timeout = setTimeout(function () { controller.abort(); }, 25000);
        var requestId = nextId++;
        return ensureSession(controller.signal).then(function () {
            return post({ jsonrpc: '2.0', id: requestId, method: 'tools/list', params: {} }, controller.signal);
        }).then(function (body) {
            if (!body || body.id !== requestId || !isObject(body.result) || !Array.isArray(body.result.tools)) {
                throw error('MCP_INVALID_RESPONSE');
            }
            var catalog = normalizeProviderCatalog(body.result.tools);
            providerCatalogTools = catalog.tools;
            providerCatalogVersion = catalog.version;
            return callTrustedTool('get_device_capabilities', {}, controller.signal);
        }).then(function (capabilities) {
            return { ready: true, capabilities: capabilities };
        }).catch(function (e) {
            var code = normalizeError(e, controller.signal);
            if (['MCP_UNAUTHENTICATED', 'SESSION_EXPIRED', 'SESSION_REVOKED'].indexOf(code) >= 0) {
                try { sessionStorage.removeItem('fastbee.mcp.oauth.session'); } catch (_) {}
            }
            throw error(code);
        }).finally(function () { clearTimeout(timeout); });
    }
    function disconnect() {
        cancelAll();
        releaseSession();
        hardwareProvider = null;
        pairedDeviceId = '';
        oauthToken = '';
        sessionId = '';
        initializing = null;
        providerCatalogTools = [];
        providerCatalogVersion = '';
        try { sessionStorage.removeItem('fastbee.mcp.oauth.session'); } catch (_) {}
    }
    function cancel(jobId) {
        if (active[jobId]) {
            active[jobId].abort();
            delete active[jobId];
        }
    }
    function cancelAll() {
        closePendingSseStreams();
        Object.keys(active).forEach(function (jobId) {
            active[jobId].abort();
            delete active[jobId];
        });
    }

    window.FastBeeAiMcpTools = {
        configure: configure,
        updateOAuthToken: updateOAuthToken,
        beginOAuth: beginOAuth,
        completeOAuth: completeOAuth,
        resume: resume,
        providerCatalog: providerCatalog,
        selectTaskPack: selectTaskPack,
        disconnect: disconnect,
        decodeCallToolResult: decodeCallToolResult,
        executeModelCall: executeModelCall,
        executeJob: executeJob,
        applyDraft: applyDraft,
        testMqttConfiguration: testMqttConfiguration,
        screenDesignAvailable: screenDesignAvailable,
        callTrustedTool: callTrustedTool,
        cancel: cancel,
        cancelAll: cancelAll,
        activeCount: function () { return Object.keys(active).length; },
        baseUrl: function () { return cloudBase; },
        readJson: readJsonResponse,
        timeoutForTool: timeoutForTool,
        checkSignal: throwIfAborted,
        normalizeError: normalizeError
    };
})();
