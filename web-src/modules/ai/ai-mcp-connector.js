/**
 * FastBee AI MCP 浏览器连接器（Task 3）
 *
 * 在已登录的设备 Web 页面内运行，作为云端 MCP 服务与设备同源 API 之间的有界转发通道：
 * - 公司授权码只随配对请求上报；连接器 token 只存 sessionStorage，均不写设备 Flash、URL、日志或模型上下文；
 * - 只执行固定类型白名单任务，拒绝任何携带 URL/方法的任务；
 * - 设备调用使用页面现有同源认证；写操作仅限 Task 4 固定配置预检/应用/回读/回滚事务；
 * - 长轮询等待上限 20 秒；页面离线/离页时停止轮询并上报最后状态。自助配对会话在页面仍打开时
 *   hidden 继续工作，无需后台配置；其他会话仅当用户显式 setBackgroundAllowed(true) 时 hidden 继续工作
 *   （随同一 sessionStorage 会话保存，默认 false，不是全局持久偏好，不自动配对）；
 *   pagehide/offline/revoke/会话到期仍停止，bfcache 恢复（pageshow persisted）自动继续；
 * - 连续失败达到上限后停机并上报最后状态，失效会话不会无限轮询/心跳；
 * - 令牌 15 分钟到期前自动续期，到达云端 8 小时总会话上限后停止并清除会话；
 *   后台定时器延迟后轮询/心跳恢复时按绝对时间复核 token/会话到期，绝不携带已到期 token 继续。
 * - Task 13 自助配对码：pairDeviceGenerated 经 /connector/v1/device-pair 首次登记（与 pair() 相同的
 *   设备信息、不携带公司授权码），registerDevicePairingCode 经 /connector/v1/device-pairing-code
 *   在既有 Bearer 会话上登记新码；配对码只进请求正文，绝不写 URL 或任何浏览器持久存储。
 */
(function () {
    'use strict';

    var STORAGE_KEY = 'fastbee.mcp.connector.session';
    var SCHEMA_VERSION = '1';
    var MAX_POLL_WAIT_MS = 20000;
    var MAX_RESULT_BYTES = 16384;
    var MAX_SNAPSHOT_RESULT_BYTES = 96 * 1024;
    // 配对能力载荷上限（云端注册存储上限 16 KiB，留 1 KiB 余量）；
    // 超限时放弃外设目录而不是截断伪造，云端外设工具保持失败关闭
    var MAX_CAPABILITIES_BYTES = 15360;
    var TOKEN_REFRESH_MARGIN_MS = 60000;
    var HEARTBEAT_INTERVAL_MS = 60000;
    var HEARTBEAT_REQUEST_TIMEOUT_MS = 30000;
    var POLL_RETRY_BASE_MS = 2000;
    var POLL_RETRY_MAX_MS = 30000;
    var REFRESH_RETRY_BASE_MS = 2000;
    var REFRESH_RETRY_MAX_MS = 30000;
    // 连续失败上限：达到后停机并上报最后状态，失效会话不得无限轮询/心跳
    var MAX_CONSECUTIVE_FAILURES = 10;

    // 固定任务类型白名单；云端任务不允许携带 URL/任意方法，只允许下列类型与字段
    var SECTION_PATHS = {
        'device': '/api/device/config',
        'features': '/api/features/status',
        'peripherals': '/api/peripherals/config',
        'periphExec': '/api/periph-exec',
        'ruleScripts': '/api/rule-script',
        'protocol': '/api/protocol/config',
        'network': '/api/network/config',
        'screenPanel': '/api/screen-panel/config'
    };
    var LIGHT_SNAPSHOT_PATHS = {
        'peripherals': SECTION_PATHS.peripherals,
        'periphExec': SECTION_PATHS.periphExec
    };
    var SNAPSHOT_SECTIONS = Object.assign({ aiKey: true, weather: true, irKeys: true, rfKeys: true,
        sdRecorder: true }, Object.keys(SECTION_PATHS).reduce(function (rows, key) {
        rows[key] = true;
        return rows;
    }, {}));
    var SECRET_REFS = ['protocol.mqtt.password', 'protocol.mqtt.mqttSecret', 'protocol.mqtt.authCode',
        'network.staPassword', 'network.apPassword', 'network.networks.0.password', 'network.networks.1.password',
        'network.networks.2.password', 'ai.apiKey', 'weather.sources.local.apiKey'];
    var ALLOWED_JOB_KEYS = ['jobId', 'type', 'section', 'peripheralId', 'idempotencyKey', 'deadlineAt', 'leaseExpiresAt',
        'status', 'duplicate', 'draftId', 'baseRevision', 'currentRevision', 'approvalHash', 'deviceIdempotencyKey',
        'operations', 'operationId', 'action', 'target', 'parameters', 'channel', 'startAddress', 'kind', 'page', 'sourceRef'];
    var FORBIDDEN_JOB_KEYS = ['url', 'method', 'headers', 'body', 'path'];
    var UNCERTAIN_RESULT_JOB_TYPES = ['device.config.apply', 'device.config.rollback', 'device.config.readback',
        'device.maintenance.execute'];
    var maintenanceFirmware = null;
    var maintenanceSecrets = null;
    var maintenanceUploadController = null;

    function isSecretRef(value) {
        return SECRET_REFS.indexOf(value) >= 0 || /^weather\.sources\.[A-Za-z0-9_-]{1,40}\.apiKey$/.test(value);
    }

    var session = null; // {cloudBase, token, tokenExpiresAt, sessionExpiresAt, deviceId}
    var running = false;
    var wantResume = false;
    var listenersBound = false;
    var pollController = null;
    var heartbeatTimer = null;
    var refreshTimer = null;
    var capTimer = null;
    var retryTimer = null;
    var consecutiveErrors = 0;
    var heartbeatFailures = 0;
    var refreshFailures = 0;
    var lastState = 'online';
    var sampleTimer = null;
    var resourceSample = null;
    var resourceSamplePending = false;
    var sessionGeneration = 0;
    var lastHeartbeatAt = 0;
    // In-memory metadata only. The deadline associates a heartbeat with one specific grant.
    var grantStatus = '';
    var grantExpiry = 0;
    var lastHeartbeatError = '';
    var pollAwaitingRefresh = false;
    var heartbeatAwaitingRefresh = false;
    var refreshInFlight = false;
    var activePollWaitMs = MAX_POLL_WAIT_MS;
    var enterpriseController = null;
    var pairController = null;
    var voicePending = null;

    // ---------- 设备同源只读调用（页面现有认证，不引入新凭据） ----------

    function _deviceTimeoutMs(path) {
        if (/\/(apply|rollback|readback|operations)(?:\/|\?|$)/.test(path)) return 130000;
        if (path.indexOf('/api/mcp/config/preflight') === 0 || path.indexOf('/api/mcp/mqtt/test') === 0) return 45000;
        return 25000;
    }

    function _deviceFetch(path, options, timeoutMs) {
        var controller = new AbortController();
        var timer = setTimeout(function () { controller.abort(); }, timeoutMs);
        var fetchOptions = Object.assign({}, options, { signal: controller.signal });
        return window.fetch(path, fetchOptions).finally(function () { clearTimeout(timer); });
    }

    function _managedDevicePath(path) {
        return path.indexOf('/api/mcp/config/') === 0 || path.indexOf('/api/mcp/maintenance/') === 0;
    }

    function _deviceGet(path, raw) {
        function unwrap(resp) {
            // /metrics is a raw JSON object. Older builds use the regular envelope.
            if (path === '/api/system/metrics' && resp && resp.heap && resp.success === undefined) return resp;
            if (_managedDevicePath(path)) return _unwrapManaged(path, resp);
            if (!resp || resp.success !== true) throw new Error('DEVICE_API_FAILED');
            return raw ? resp : resp.data;
        }
        if (typeof window.apiGet === 'function') {
            return Promise.resolve(window.apiGet(path, {}, _deviceTimeoutMs(path))).then(unwrap);
        }
        return _deviceFetch(path, { credentials: 'same-origin' }, _deviceTimeoutMs(path)).then(function (resp) {
            return resp.json().then(function (body) {
                if (!resp.ok && !_managedDevicePath(path)) throw new Error('DEVICE_API_FAILED');
                return unwrap(body);
            }, function () { throw new Error('DEVICE_API_FAILED'); });
        });
    }

    /** 原始 body 读取（不解包 data）：/api/peripherals/types 的 profile/hardware 在 data 之外。 */
    function _deviceGetRaw(path) {
        return _deviceGet(path, true);
    }

    function _deviceGetPeripheralConfig() {
        return _deviceFetch('/api/peripherals/config', { credentials: 'same-origin' },
            _deviceTimeoutMs('/api/peripherals/config')).then(function (resp) {
            return resp.json().then(function (body) {
                if (!resp.ok || !body || !Array.isArray(body.peripherals)) throw new Error('DEVICE_API_FAILED');
                return body;
            });
        });
    }

    function _isObject(value) {
        return !!value && typeof value === 'object' && !Array.isArray(value);
    }

    function _persistedExecutionRules(rows) {
        return rows.map(function (row) {
            var normalized = Object.assign({}, row);
            if (Array.isArray(normalized.triggers)) normalized.triggers = normalized.triggers.map(function (trigger) {
                var item = Object.assign({}, trigger);
                delete item.lastTriggerTime;
                delete item.triggerCount;
                delete item.triggerPeriphName;
                return item;
            });
            if (Array.isArray(normalized.actions)) normalized.actions = normalized.actions.map(function (action) {
                var item = Object.assign({}, action);
                delete item.targetPeriphName;
                delete item.targetPeriphType;
                return item;
            });
            return normalized;
        });
    }

    function _validOperationState(state) {
        return ['SUCCEEDED', 'FAILED', 'UNKNOWN', 'ROLLED_BACK', 'PARTIAL_APPLY', 'PARTIAL_ROLLBACK',
            'APPLYING', 'ROLLING_BACK', 'UPLOAD_REQUIRED'].indexOf(state) >= 0;
    }

    function _validStepState(state) {
        return ['PENDING', 'SUCCEEDED', 'FAILED', 'UNKNOWN', 'ROLLED_BACK', 'APPLYING', 'ROLLING_BACK'].indexOf(state) >= 0;
    }

    function _validManagedResult(path, data) {
        if (!_isObject(data)) return false;
        if (path === '/api/mcp/config/preflight') return typeof data.allowed === 'boolean';
        if (path.split('?')[0] === '/api/mcp/config/snapshot') {
            return typeof data.revision === 'string' && data.revision.length > 0 && _isObject(data.sections);
        }
        if (path === '/api/mcp/mqtt/test') {
            // 启动响应：显式 started 标记 + 合法测试 ID；绝不接受无 ID 的"已启动"
            return data.started === true && typeof data.testId === 'string'
                && /^[A-Za-z0-9-]{1,64}$/.test(data.testId);
        }
        if (typeof data.operationId !== 'string' || !/^[A-Za-z0-9-]{1,128}$/.test(data.operationId)) return false;
        if (!_validOperationState(data.state)) return false;
        if (data.state === 'FAILED' && !_definitiveDeviceRejection(data.error || data.code)) return false;
        if (data.steps !== undefined) {
            if (!Array.isArray(data.steps)) return false;
            for (var i = 0; i < data.steps.length; i++) {
                var step = data.steps[i];
                if (!_isObject(step) || typeof step.section !== 'string' || !step.section
                        || !_validStepState(step.state)) return false;
                var flags = ['accepted', 'persisted', 'readback', 'observed', 'physicalConfirmed', 'pendingRestart'];
                for (var j = 0; j < flags.length; j++) {
                    if (step[flags[j]] !== undefined && typeof step[flags[j]] !== 'boolean') return false;
                }
            }
        }
        return true;
    }

    function _definitiveDeviceRejection(code) {
        return ['INVALID_ARGUMENT', 'SCHEMA_VERSION_UNSUPPORTED', 'CAPABILITY_UNSUPPORTED', 'CONFIG_REVISION_CONFLICT',
            'PREFLIGHT_FAILED', 'CONFIRMATION_REQUIRED', 'CONFIRMATION_EXPIRED', 'SECRET_REQUIRED', 'DRAFT_CONFLICT',
            'DRAFT_NOT_FOUND', 'DEVICE_NOT_FOUND', 'DEVICE_IDENTITY_CONFLICT', 'OPERATION_IN_PROGRESS', 'QUOTA_EXCEEDED',
            'MANUAL_RECOVERY_REQUIRED', 'IDEMPOTENCY_CONFLICT', 'IDEMPOTENCY_KEY_CONFLICT', 'AUDIT_UNAVAILABLE',
            'FORBIDDEN', 'UNAUTHENTICATED', 'SAVE_FAILED', 'PERSIST_FAILED', 'PARTIAL_APPLY', 'PARTIAL_ROLLBACK',
            'CONFIG_IMPORT_BUSY_OR_PENDING_RESTART', 'CONFIG_PENDING_RESTART',
            'DEVICE_BROWSER_REQUIRED', 'MAINTENANCE_REJECTED', 'ACCOUNT_UPDATE_REJECTED', 'FACTORY_RESET_FAILED',
            'OTA_BEGIN_FAILED', 'OTA_OFFSET_CONFLICT', 'OTA_SIZE_EXCEEDED', 'OTA_SIZE_CONFLICT',
            'OTA_SHA256_CONFLICT', 'OTA_OPERATION_CONFLICT', 'MAINTENANCE_UPLOAD_REQUIRED'].indexOf(code) >= 0;
    }

    function _unwrapManaged(path, resp) {
        if (!_isObject(resp)) throw new Error('OUTCOME_UNKNOWN');
        var managedConfig = _managedDevicePath(path);
        var secretRequest = path.indexOf('/api/mcp/secrets/') === 0;
        if (resp.success === true) {
            var data = managedConfig ? resp : resp.data;
            if (secretRequest) {
                if (!data || data.consumed !== true) throw new Error('OUTCOME_UNKNOWN');
                return data;
            }
            if (!_validManagedResult(path, data)) throw new Error('OUTCOME_UNKNOWN');
            return data;
        }
        if (managedConfig && resp.success === false && _validManagedResult(path, resp)
                && ['FAILED', 'UNKNOWN', 'PARTIAL_APPLY', 'PARTIAL_ROLLBACK'].indexOf(resp.state) >= 0) {
            return resp;
        }
        var code = resp.code || resp.error;
        if (resp.success !== false || typeof code !== 'string' || !/^[A-Z][A-Z0-9_]{1,63}$/.test(code)
                || !_definitiveDeviceRejection(code)) {
            throw new Error('OUTCOME_UNKNOWN');
        }
        var err = new Error(code);
        err.known = true;
        throw err;
    }

    // 仅固定 Task 4 配置路由使用；结构化设备拒绝是已知失败，断连/无效正文是 UNKNOWN。
    function _devicePost(path, payload) {
        // ManagedConfigApplyService counts the final envelope, including approval fields.
        if ((path === '/api/mcp/config/preflight' || path === '/api/mcp/config/apply')
                && _utf8Bytes(JSON.stringify(payload)) > 32768) {
            var err = new Error('CAPACITY_EXCEEDED');
            err.known = true;
            return Promise.reject(err);
        }
        if (typeof window.apiPostJson === 'function') {
            return Promise.resolve(window.apiPostJson(path, payload, _deviceTimeoutMs(path))).then(function (resp) {
                return _unwrapManaged(path, resp);
            }, function (err) {
                if (err && err.data) return _unwrapManaged(path, err.data);
                throw err;
            });
        }
        return _deviceFetch(path, {
            method: 'POST', credentials: 'same-origin', headers: { 'Content-Type': 'application/json' },
            body: JSON.stringify(payload)
        }, _deviceTimeoutMs(path)).then(function (resp) {
            return resp.json().then(function (body) {
                if (!resp.ok && (!body || body.success !== false)) throw new Error('OUTCOME_UNKNOWN');
                return _unwrapManaged(path, body);
            }, function () { throw new Error('OUTCOME_UNKNOWN'); });
        });
    }

    // ---------- 云端调用（token 只在 Authorization 头，绝不进 URL） ----------

    function _cloudPost(url, body, token, signal, keepalive, timeoutMs) {
        var headers = { 'Content-Type': 'application/json' };
        if (token) {
            headers['Authorization'] = 'Bearer ' + token;
        }
        var controller = timeoutMs ? new AbortController() : null;
        var timer = controller ? setTimeout(function () { controller.abort(); }, timeoutMs) : null;
        var abort = controller ? function () { controller.abort(); } : null;
        if (signal && controller) signal.addEventListener('abort', abort, { once: true });
        return window.fetch(url, {
            method: 'POST',
            headers: headers,
            body: JSON.stringify(body || {}),
            credentials: 'omit',
            redirect: /\/connector\/v1\/(pair|voice\/authorize)$/.test(url) ? 'error' : 'follow',
            signal: controller ? controller.signal : signal,
            keepalive: !!keepalive
        }).then(function (resp) {
            return resp.json().then(function (data) {
                return { status: resp.status, body: data };
            }, function () {
                return { status: resp.status, body: {} };
            });
        }).finally(function () {
            if (timer) clearTimeout(timer);
            if (signal && controller) signal.removeEventListener('abort', abort);
        });
    }

    // ---------- 会话存取（仅 sessionStorage） ----------

    function _save() {
        if (!session) return;
        try {
            window.sessionStorage.setItem(STORAGE_KEY, JSON.stringify(session));
        } catch (e) { /* 存储不可用时仅内存保留 */ }
    }

    function _load() {
        if (session) return;
        try {
            var raw = window.sessionStorage.getItem(STORAGE_KEY);
            if (raw) session = JSON.parse(raw);
        } catch (e) {
            session = null;
        }
    }

    function _clearSession() {
        refreshInFlight = false;
        session = null;
        try {
            window.sessionStorage.removeItem(STORAGE_KEY);
        } catch (e) { /* 忽略 */ }
    }

    // ---------- 配对 ----------

    // 执行目录端点（固件生产只读路由；云端外设执行规则工具的 trigger/event/action/controls schema 来源）
    var EXEC_TRIGGER_TYPES_PATH = '/api/periph-exec/trigger-types';
    var EXEC_EVENTS_PATH = '/api/periph-exec/events/static';
    var EXEC_ACTION_TYPES_PATH = '/api/periph-exec/action-types';
    var EXEC_CONTROLS_PATH = '/api/periph-exec/controls?catalog=1';
    var EXEC_REVISION_PATH = '/api/mcp/capabilities?metadata=1';
    var EXEC_CATALOG_SCHEMA_VERSION = 1;
    var EXEC_CONTROL_GROUPS = ['gpio', 'modbus', 'system', 'script', 'sensor', 'other'];
    // 执行目录的独立传输上界（独立于能力载荷预算）：
    // 生产上界 = 41 动作 × ~200B（含完整 valueSchema）+ 静态事件/触发类型（裁剪后 ≈1.5KB）
    // + 控制目录（≤32 规则 × ~140B 裁剪行）+ 元数据 ≈ 15KB，按 1.5× 余量取 24 KiB；
    // 超限即整体放弃（云端按缺失失败关闭），绝不截断伪造
    var MAX_EXEC_CATALOG_BYTES = 24576;

    function _isNonBlankString(value, maxLen) {
        return typeof value === 'string' && value.length > 0 && value.length <= maxLen;
    }

    function _isUint8(value) {
        return typeof value === 'number' && Number.isInteger(value) && value >= 0 && value <= 255;
    }

    // 严格目录行校验：必填字段类型化且非空、ID/类型值唯一；任何畸形/重复行使整个目录不可用，
    // 不挑选部分行伪造可用目录（云端按缺失失败关闭）
    function _validTriggerTypes(list) {
        if (!Array.isArray(list) || !list.length || list.length > 16) return false;
        var seen = {};
        for (var i = 0; i < list.length; i++) {
            var row = list[i];
            if (!row || !_isUint8(row.type) || !_isNonBlankString(row.name, 64)) return false;
            if (seen[row.type]) return false;
            seen[row.type] = true;
        }
        return true;
    }

    function _validEvents(list) {
        if (!Array.isArray(list) || !list.length || list.length > 128) return false;
        var seen = {};
        for (var i = 0; i < list.length; i++) {
            var row = list[i];
            if (!row || !_isNonBlankString(row.id, 64) || !_isNonBlankString(row.name, 128)
                    || !_isUint8(row.type)) return false;
            if (seen[row.id]) return false;
            seen[row.id] = true;
        }
        return true;
    }

    function _validActionTypes(payload) {
        if (!payload || payload.schemaVersion !== EXEC_CATALOG_SCHEMA_VERSION
                || !_isNonBlankString(payload.firmwareVersion, 64)) return false;
        var list = payload.actions;
        if (!Array.isArray(list) || !list.length || list.length > 64) return false;
        var seen = {};
        for (var i = 0; i < list.length; i++) {
            var row = list[i];
            if (!row || !_isUint8(row.value) || !_isNonBlankString(row.name, 64)
                    || typeof row.requiresPeripheralTarget !== 'boolean') return false;
            if (row.targetTypes !== undefined && row.targetTypes !== null) {
                if (!Array.isArray(row.targetTypes)) return false;
                for (var j = 0; j < row.targetTypes.length; j++) {
                    if (!_isUint8(row.targetTypes[j])) return false;
                }
            }
            var schema = row.valueSchema;
            if (!schema || typeof schema !== 'object' || !_isNonBlankString(schema.kind, 32)
                    || typeof schema.relaxedByReceivedValue !== 'boolean'
                    || typeof schema.receivedValueAllowed !== 'boolean') return false;
            if (seen[row.value]) return false;
            seen[row.value] = true;
        }
        return true;
    }

    // 控制目录（规则派生的面板控制项）：固定分组、每组数组、条目稳定 ID 非空且有界
    function _validControls(data) {
        if (!data || typeof data !== 'object' || Array.isArray(data)) return false;
        var total = 0;
        for (var g = 0; g < EXEC_CONTROL_GROUPS.length; g++) {
            var group = data[EXEC_CONTROL_GROUPS[g]];
            if (!Array.isArray(group)) return false;
            for (var i = 0; i < group.length; i++) {
                var item = group[i];
                if (!item || !_isNonBlankString(item.id, 40)) return false;
                total++;
            }
        }
        return total <= 96;
    }

    async function _sequentialRequests(requests, results = []) {
        var generation = sessionGeneration;
        for (var i = 0; i < requests.length && generation === sessionGeneration; i++) {
            try { results.push(await requests[i]()); } catch { results.push(null); }
        }
        return results;
    }

    /**
     * 读取设备执行目录（触发类型 + 静态事件 + 生产动作类型目录 + 控制目录 + 当前配置 revision）。
     * 所有子目录都必须通过严格形状校验（类型化必填字段、唯一 ID）；任一端点失败或畸形即返回
     * { failed: true }，绝不截断或编造部分目录——配对按目录缺失失败关闭，能力刷新据 failed
     * 标记保留旧注册。传输只携带云端消费的语义字段（事件/触发类型的展示名、控制项的
     * 名称/计数等展示字段不随目录走），动作完整 valueSchema 不裁剪。
     */
    async function _fetchExecutionCatalog() {
        var requests = [
            () => _deviceGet(EXEC_TRIGGER_TYPES_PATH),
            () => _deviceGet(EXEC_EVENTS_PATH),
            () => _deviceGet(EXEC_ACTION_TYPES_PATH),
            () => _deviceGet(EXEC_CONTROLS_PATH),
            () => _deviceGetRaw(EXEC_REVISION_PATH)
        ];
        var results = await _sequentialRequests(requests);
        {
            var capabilities = results[4];
            var configRevision = capabilities && _isNonBlankString(capabilities.revision, 128) ? capabilities.revision : null;
            if (!configRevision || !_validTriggerTypes(results[0]) || !_validEvents(results[1])
                    || !_validActionTypes(results[2]) || !_validControls(results[3])) {
                return { failed: true };
            }
            var catalog = {
                schemaVersion: EXEC_CATALOG_SCHEMA_VERSION,
                firmwareVersion: results[2].firmwareVersion,
                configRevision: configRevision,
                // 云端只消费类型值/ID 成员资格：展示名随设备页面本地化，不进目录
                triggerTypes: results[0].map(function (t) { return { type: t.type }; }),
                events: results[1].map(function (e) { return { id: e.id, type: e.type }; }),
                actions: results[2].actions.map(function (a) {
                    var row = { value: a.value, name: a.name,
                        requiresPeripheralTarget: a.requiresPeripheralTarget, valueSchema: a.valueSchema };
                    if (a.targetTypes !== undefined && a.targetTypes !== null) row.targetTypes = a.targetTypes;
                    return row;
                }),
                controls: _compactControls(results[3])
            };
            try {
                if (_utf8Bytes(JSON.stringify(catalog)) > MAX_EXEC_CATALOG_BYTES) {
                    return { failed: true, oversize: true };
                }
            } catch (e) {
                return { failed: true, oversize: true };
            }
            return { failed: false, catalog: catalog };
        }
    }

    // 控制目录裁剪：只保留云端校验消费的字段（id/actionType/enabled/targetPeriphId/targets[].id）
    function _compactControls(data) {
        var out = {};
        for (var g = 0; g < EXEC_CONTROL_GROUPS.length; g++) {
            var name = EXEC_CONTROL_GROUPS[g];
            out[name] = data[name].map(function (item) {
                var row = { id: item.id, actionType: item.actionType, enabled: item.enabled === true };
                if (_isNonBlankString(item.targetPeriphId, 40)) row.targetPeriphId = item.targetPeriphId;
                if (Array.isArray(item.targets)) {
                    row.targets = item.targets.map(function (t) { return { id: t && t.id }; })
                        .filter(function (t) { return _isNonBlankString(t.id, 40); });
                }
                return row;
            });
        }
        return out;
    }

    /**
     * 组合系统编译能力与外设类型目录（/api/peripherals/types，云端外设配置工具的 schema 来源）。
     * 目录读取失败时返回不含目录的能力并显式标记；组合 JSON 按 UTF-8 字节数（与云端存储口径一致，
     * 不用 UTF-16 长度）超过有界上限时放弃目录而不是截断伪造，云端外设工具在目录缺失时保持失败关闭。
     * 执行目录（trigger/event，云端规则工具的 schema 来源）同样纳入组合；超限时先放弃执行目录、
     * 再放弃外设目录，两级都显式标记。
     */
    function _utf8Bytes(json) {
        return (typeof TextEncoder === 'function')
            ? new TextEncoder().encode(json).length
            : unescape(encodeURIComponent(json)).length;
    }

    function _compactPeripheralCatalog(catalog, details) {
        if (!catalog || typeof catalog !== 'object' || !catalog.data || typeof catalog.data !== 'object') return catalog;
        var compact = {};
        if (typeof catalog.success === 'boolean') compact.success = catalog.success;
        if (catalog.profile && typeof catalog.profile === 'object' && typeof catalog.profile.max === 'number') {
            compact.profile = { max: catalog.profile.max };
        }
        if (catalog.hardware && typeof catalog.hardware === 'object') {
            compact.hardware = {};
            if (typeof catalog.hardware.maxGpio === 'number') compact.hardware.maxGpio = catalog.hardware.maxGpio;
            if (Array.isArray(catalog.hardware.reservedPins)) compact.hardware.reservedPins = catalog.hardware.reservedPins;
            if (details) {
                if (typeof catalog.hardware.chip === 'string') compact.hardware.chip = catalog.hardware.chip;
                ['inputPins', 'outputPins'].forEach(function (key) {
                    var pins = catalog.hardware[key];
                    if (Array.isArray(pins) && pins.length <= 55 && pins.every(function (v) {
                        return Number.isInteger(v) && v >= 0 && v <= 54;
                    })) compact.hardware[key] = pins;
                });
            }
        }
        compact.data = {};
        Object.keys(catalog.data).forEach(function (group) {
            var rows = catalog.data[group];
            if (!Array.isArray(rows)) return;
            compact.data[group] = rows.map(function (row) {
                if (!row || typeof row !== 'object') return row;
                var output = {};
                ['value', 'name', 'pinCount', 'implemented', 'configurable', 'outputCapable', 'requiredFeature', 'pinCountVariants']
                    .forEach(function (key) {
                        if (Object.prototype.hasOwnProperty.call(row, key)) output[key] = row[key];
                    });
                if (details && (row.value === 39 || row.value === 56)) {
                    ['slotId', 'featureKey', 'featureActive', 'uiRuntimeCompiled', 'usesNamedPins',
                        'maxPages', 'maxCards', 'palette', 'pixelArt', 'requiredNamedPins', 'optionalNamedPins'].forEach(function (key) {
                        if (Object.prototype.hasOwnProperty.call(row, key)) output[key] = row[key];
                    });
                    ['driverOptions', 'touchOptions'].forEach(function (key) {
                        if (!Array.isArray(row[key]) || row[key].length > 16) return;
                        output[key] = row[key].map(function (item) {
                            var option = {};
                            ['backend', 'driver', 'rgbInitProfile', 'requiresPsram', 'displayBackend', 'requiresCalibration',
                                'minWidth', 'maxWidth', 'minHeight', 'maxHeight', 'spiFrequencyMax',
                                'touchSpiFrequencyMin', 'requiresCommandBus', 'verificationStatus'].forEach(function (field) {
                                if (item && Object.prototype.hasOwnProperty.call(item, field)) option[field] = item[field];
                            });
                            return option;
                        });
                    });
                }
                if (row.fields && typeof row.fields === 'object') {
                    output.fields = {};
                    Object.keys(row.fields).forEach(function (key) {
                        var spec = row.fields[key];
                        if (spec && typeof spec === 'object' && Array.isArray(spec.enum)) {
                            output.fields[key] = { enum: spec.enum };
                        }
                    });
                }
                return output;
            });
        });
        return compact;
    }

    // Project only the metadata advertised by the managed configuration service.
    function _reviewMetadata(meta) {
        if (!meta || meta.success !== true || meta.schemaVersion !== 1 || meta.compiled !== true ||
            meta.runtimeAvailable !== true || meta.developerModeEnabled !== true || meta.mcpConfigBridge !== true ||
            !_isNonBlankString(meta.revision, 128) || !meta.limits || !meta.reviewSections) return null;
        var sections = {}, limits = {};
        for (var key of ['maxOperations', 'maxSnapshotResultBytes', 'maxApplyBodyBytes']) {
            if (!Number.isSafeInteger(meta.limits[key]) || meta.limits[key] < 1) return null;
            limits[key] = meta.limits[key];
        }
        for (var name of ['peripherals', 'periphExec']) {
            var row = meta.reviewSections[name];
            if (!row || row.schemaVersion !== 1 || row.readOnly !== false ||
                row.preflightAdapter !== name + '.preflight.v1' || row.readbackAdapter !== name + '.readback.v1') return null;
            sections[name] = { schemaVersion: row.schemaVersion, readOnly: row.readOnly,
                preflightAdapter: row.preflightAdapter, readbackAdapter: row.readbackAdapter };
        }
        return { success: true, schemaVersion: 1, compiled: true, runtimeAvailable: true,
            revision: meta.revision, limits: limits, sections: sections };
    }

    function _buildCapabilities(sysCaps, catalog, execution, mcpCapabilities, summary, refresh) {
        if (!sysCaps && !catalog && !execution && !mcpCapabilities) return null;
        var combined = {};
        if (sysCaps && typeof sysCaps === 'object') {
            for (var key in sysCaps) {
                if (Object.prototype.hasOwnProperty.call(sysCaps, key)) combined[key] = sysCaps[key];
            }
        }
        delete combined.schemeReview;
        delete combined.mcpConfigBridge;
        // Whitelist measurements only. Never forward network identifiers or the raw summary.
        if (summary && summary.device && Number.isSafeInteger(summary.device.flashSize)) {
            combined.flashBytes = summary.device.flashSize;
        }
        if (summary && summary.memory && Number.isSafeInteger(summary.memory.psramTotal)) {
            combined.psramBytes = summary.memory.psramTotal;
        }
        if (summary && summary.network && typeof summary.network.connected === 'boolean') {
            combined.networkAtRegistration = summary.network.connected;
        }
        if (mcpCapabilities && typeof mcpCapabilities === 'object') {
            if (mcpCapabilities.limits && typeof mcpCapabilities.limits === 'object') {
                combined.limits = mcpCapabilities.limits;
            }
            if (typeof mcpCapabilities.revision === 'string') combined.configRevision = mcpCapabilities.revision;
            if (typeof mcpCapabilities.developerModeEnabled === 'boolean') {
                combined.developerModeEnabled = mcpCapabilities.developerModeEnabled;
            }
        }
        if (catalog && typeof catalog === 'object') {
            combined.peripheralCatalog = _compactPeripheralCatalog(catalog, true);
        } else {
            combined.peripheralCatalogAvailable = false;
        }
        // 执行目录有独立的有界传输/存储通道（配对 device.executionCatalog 与
        // device.execution-catalog.read 任务），不占用能力载荷预算；这里只保留状态标记
        var executionCatalog = execution && execution.failed === false ? execution.catalog : null;
        combined.executionCatalogAvailable = !!executionCatalog;
        var review = _reviewMetadata(mcpCapabilities);
        if (review && executionCatalog && executionCatalog.configRevision === review.revision && catalog) {
            combined.schemeReview = review;
            combined.mcpConfigBridge = mcpCapabilities.mcpConfigBridge;
        }
        if (execution && execution.failed === true) {
            combined.executionCatalogFailed = true;
        }
        if (execution && execution.oversize === true) {
            combined.executionCatalogOversize = true;
        }
        var fw = summary && summary.device && summary.device.firmwareVersion;
        if (refresh && typeof fw === 'string' && fw) combined.firmwareVersion = fw;
        try {
            if (combined.schemeReview && _utf8Bytes(JSON.stringify(combined)) > MAX_CAPABILITIES_BYTES) {
                delete combined.schemeReview;
                delete combined.mcpConfigBridge;
            }
            if (combined.peripheralCatalog && _utf8Bytes(JSON.stringify(combined)) > MAX_CAPABILITIES_BYTES) {
                combined.peripheralCatalog = _compactPeripheralCatalog(catalog, false);
            }
            if (_utf8Bytes(JSON.stringify(combined)) > MAX_CAPABILITIES_BYTES) {
                delete combined.peripheralCatalog;
                combined.peripheralCatalogAvailable = false;
                combined.peripheralCatalogOversize = true;
            }
            if (_utf8Bytes(JSON.stringify(combined)) <= MAX_CAPABILITIES_BYTES) return combined;
        } catch (e) {
            // Even malformed upstream responses must stay within the connector limit.
        }
        return { peripheralCatalogAvailable: false, peripheralCatalogOversize: true, executionCatalogAvailable: false };
    }

    // 配对共享的设备信息采集：设备身份 + 系统能力 + 外设类型目录 + 执行目录 + MCP 能力
    async function _collectDeviceInfo() {
        var results = await _sequentialRequests([
            () => _deviceGet('/api/device/info'),
            () => _deviceGet('/api/system/capabilities'),
            () => _deviceGet('/api/system/info?brief=1'),
            // 外设类型目录（/api/peripherals/types，原始 body 含 profile/hardware）：
            // 云端外设配置工具的 schema 来源；读取失败时继续配对但不携带目录，云端失败关闭
            () => _deviceGetRaw('/api/peripherals/types'),
            // 执行目录（trigger-types + events/static）：云端外设执行规则工具的 schema 来源；
            // 读取失败时继续配对但不携带目录，云端规则工具失败关闭
            () => _fetchExecutionCatalog(),
            () => _deviceGetRaw(EXEC_REVISION_PATH)
        ]);
        {
            var info = results[0] || {};
            var sys = results[2] || {};
            var chip = info.chip || {};
            return {
                deviceId: info.deviceId || '',
                deviceName: info.deviceName || '',
                macAddress: chip.macAddress || '',
                chipModel: chip.model || '',
                firmwareVersion: (sys.device && sys.device.firmwareVersion) || '',
                schemaVersion: SCHEMA_VERSION,
                capabilities: _buildCapabilities(results[1], results[3], results[4], results[5], sys),
                // 执行目录独立有界传输（不占能力载荷预算；云端独立列存储）
                executionCatalog: results[4] && results[4].failed === false ? results[4].catalog : null
            };
        }
    }

    // 现有 pair 视图（connectorToken/tokenExpiresAt/sessionExpiresAt/deviceId）建立连接器会话；
    // 自助配对码建立的会话持久化 selfService 标记，旧管理员会话 JSON 形状不变
    function _openPairSession(base, body, fallbackDeviceId, selfService) {
        if (body && body.connectorToken) {
            pairController = enterpriseController = null;
            stop();
            refreshInFlight = false;
            lastHeartbeatAt = 0;
            grantStatus = '';
            grantExpiry = 0;
            lastHeartbeatError = '';
            session = {
                cloudBase: base,
                token: body.connectorToken,
                tokenExpiresAt: body.tokenExpiresAt,
                sessionExpiresAt: body.sessionExpiresAt,
                deviceId: body.deviceId || fallbackDeviceId
            };
            if (selfService === true) session.selfService = true;
            _save();
            // 在新会话首次心跳前清除上一个会话的试用选择和待确认请求。
            _notifyStatus();
            var result = { ok: true, deviceId: session.deviceId };
            if (selfService && Number.isSafeInteger(body.pairingCodeExpiresAt)) {
                result.pairingCodeExpiresAt = body.pairingCodeExpiresAt;
            }
            return result;
        }
        return { ok: false, error: (body && body.code) || 'PAIR_FAILED' };
    }

    function cancelEnterprisePair() {
        if (enterpriseController) enterpriseController.abort();
        enterpriseController = null;
    }

    function pair(cloudBase, code, authorizationCode) {
        return _pairRequest(cloudBase, code, false, authorizationCode);
    }

    function pairDeviceGenerated(cloudBase, code) {
        return _pairRequest(cloudBase, code, true);
    }

    // 从身份采集到应答只允许一个配对请求。自助配对不发送企业授权码。
    function _pairRequest(cloudBase, code, selfService, authorizationCode) {
        if (!cloudBase || !code || typeof cloudBase !== 'string' || typeof code !== 'string'
                || !selfService && (!authorizationCode || typeof authorizationCode !== 'string')) {
            return Promise.resolve({ ok: false, error: 'INVALID_ARGUMENT' });
        }
        var base = cloudBase.replace(/\/+$/, '');
        var path = selfService ? '/connector/v1/device-pair' : '/connector/v1/pair';
        _bindListeners();
        if (pairController) pairController.abort();
        var controller = pairController = new AbortController();
        enterpriseController = selfService ? null : controller;
        var timeout = setTimeout(function () { controller.abort(); }, 90000);
        var cancelled = new Promise(function (resolve) {
            controller.signal.addEventListener('abort', function () { resolve({ ok: false }); }, { once: true });
        });
        var request = _collectDeviceInfo().then(async function (device) {
            if (controller.signal.aborted) return { ok: false };
            if (!device.deviceId || !device.macAddress) return { ok: false, error: 'DEVICE_API_FAILED' };
            if (!selfService) device.authorizationCode = authorizationCode;
            var resp = await _cloudPost(base + path, { code: code, origin: window.location.origin, device: device },
                null, controller.signal, false);
            if (controller.signal.aborted) return { ok: false };
            if (resp.status === 200) return _openPairSession(base, resp.body, device.deviceId, selfService);
            return { ok: false, error: (resp.body && resp.body.code) || 'PAIR_FAILED' };
        }).catch(function () {
            return { ok: false, error: 'DEVICE_API_FAILED' };
        });
        return Promise.race([request, cancelled]).finally(function () {
            clearTimeout(timeout);
            code = authorizationCode = '';
            if (pairController === controller) pairController = enterpriseController = null;
        });
    }

    // 已有连接器会话登记新的设备配对码：沿用现有 Bearer 会话处理，响应携带 expiresAt
    function registerDevicePairingCode(code) {
        _load();
        if (!code || typeof code !== 'string') {
            return Promise.resolve({ ok: false, error: 'INVALID_ARGUMENT' });
        }
        if (!session || !session.token || !session.cloudBase) {
            return Promise.resolve({ ok: false, error: 'MCP_UNPAIRED' });
        }
        return _cloudPost(session.cloudBase + '/connector/v1/device-pairing-code', { code: code },
            session.token, null, false).then(function (resp) {
                if (resp.status === 200 && resp.body && typeof resp.body.expiresAt === 'number') {
                    return { ok: true, expiresAt: resp.body.expiresAt };
                }
                return { ok: false, error: (resp.body && resp.body.code) || 'PAIRING_CODE_REJECTED' };
            }).catch(function () {
                return { ok: false, error: 'CLOUD_UNREACHABLE' };
            });
    }

    // 仅供页面显式确认后的单次交接，不注册为云端任务，不将挑战写入会话。
    function canStartVoiceTrial(base) {
        var now = Date.now();
        try {
            return !!(running && session && session.token && session.deviceId && !session.selfService &&
                !document.hidden && session.cloudBase === base && new URL(base).origin === base &&
                base.startsWith('https://') && session.tokenExpiresAt > now && session.sessionExpiresAt > now &&
                lastState === 'online' && !lastHeartbeatError && lastHeartbeatAt > 0 && now >= lastHeartbeatAt && now - lastHeartbeatAt <= 90000);
        } catch (_) { return false; }
    }

    function cancelVoiceTrial() {
        if (voicePending) voicePending.abort();
    }

    async function startVoiceTrial(base, consent, readStatus, persistent) {
        if (voicePending || consent !== true || !canStartVoiceTrial(base)) return false;
        persistent = persistent === true;
        var controller = voicePending = new AbortController();
        var timeout = setTimeout(function () { controller.abort(); }, 16000);
        var cancelled = new Promise(function (resolve) {
            controller.signal.addEventListener('abort', function () { resolve(false); }, { once: true });
        });
        var challenge = '';
        function current() {
            return !controller.signal.aborted && canStartVoiceTrial(base);
        }
        function discard() {
            if (!challenge) return;
            apiPost('/api/features/voice', { command: 'cancel', challenge: challenge }, 4000).catch(function () {});
            challenge = '';
        }
        async function exchange() {
            var prepare = { command: 'prepare' };
            if (persistent) prepare.persistent = 'true';
            var prepared = await apiPost('/api/features/voice', prepare, 4000);
            var data = prepared && prepared.success === true && prepared.data;
            if (!data || typeof data.challenge !== 'string' || !/^[0-9a-f]{64}$/.test(data.challenge)) return false;
            challenge = data.challenge;
            if (!current() || data.origin !== base) {
                discard(); // 撤销后才收到 prepare，也只清理这次挑战。
                return false;
            }
            var auth = { challenge: challenge, consent: true, readStatus: !persistent && readStatus === true };
            if (persistent) auth.persistent = true;
            var response = await _cloudPost(base + '/connector/v1/voice/authorize', auth,
                session.token, controller.signal, false, 7000);
            var grant = response.body;
            if (!current() || response.status !== 200 || !grant || grant.authorized !== true ||
                (grant.persistent === true) !== persistent ||
                !Number.isSafeInteger(grant.expiresAt) || grant.expiresAt <= Math.floor(Date.now() / 1000)) return false;
            var open = { command: 'open', challenge: challenge };
            if (persistent) open.persistent = 'true';
            var opened = await apiPost('/api/features/voice', open, 4000);
            if (!current() || !opened || opened.success !== true) return false;
            challenge = '';
            return true;
        }
        try {
            return await Promise.race([exchange(), cancelled]);
        } catch (_) {
            return false;
        } finally {
            clearTimeout(timeout);
            voicePending = null;
            discard();
        }
    }

    // ---------- 任务执行（固定白名单；写类型仅 Task 4 配置事务） ----------

    function _clearMaintenanceLocal() {
        if (maintenanceUploadController) {
            maintenanceUploadController.abort();
            maintenanceUploadController = null;
        }
        maintenanceFirmware = null;
        maintenanceSecrets = null;
    }

    function prepareMaintenanceOta(file) {
        if (!file || !/^[A-Za-z0-9_.:@-]{1,64}$/.test(file.name) || file.size <= 0
                || file.size > 16 * 1024 * 1024 || !window.crypto || !window.crypto.subtle) {
            return Promise.reject(new Error('INVALID_ARGUMENT'));
        }
        return file.arrayBuffer().then(function (bytes) {
            return window.crypto.subtle.digest('SHA-256', bytes).then(function (digest) {
                var hex = Array.from(new Uint8Array(digest), function (value) {
                    return value.toString(16).padStart(2, '0');
                }).join('');
                maintenanceFirmware = { file: file, fileName: file.name, sizeBytes: file.size, sha256: hex };
                return { fileName: file.name, sizeBytes: file.size, sha256: hex };
            });
        });
    }

    function setMaintenanceSecrets(values) {
        maintenanceSecrets = values ? {
            currentPassword: values.currentPassword || '', newPassword: values.newPassword || ''
        } : null;
    }

    function _maintenancePayload(job) {
        var payload = {
            operationId: job.operationId, currentRevision: job.currentRevision, approvalHash: job.approvalHash,
            deviceIdempotencyKey: job.deviceIdempotencyKey, action: job.action, target: job.target,
            parameters: job.parameters, channel: job.channel
        };
        if (maintenanceSecrets && ['FACTORY_RESET', 'ACCOUNT_UPDATE'].indexOf(job.action) >= 0) {
            payload.secretValues = {
                currentPassword: maintenanceSecrets.currentPassword,
                newPassword: maintenanceSecrets.newPassword
            };
        }
        return payload;
    }

    function _deviceOtaChunk(operationId, index, bytes, final) {
        maintenanceUploadController = new AbortController();
        var path = '/api/mcp/maintenance/ota?operationId=' + encodeURIComponent(operationId)
            + '&index=' + index + '&final=' + (final ? 'true' : 'false');
        return window.fetch(path, {
            method: 'POST', credentials: 'same-origin', headers: { 'Content-Type': 'application/octet-stream' },
            body: bytes, signal: maintenanceUploadController.signal
        }).then(function (resp) {
            return resp.json().then(function (body) {
                if (!resp.ok && (!body || body.success !== false)) throw new Error('OUTCOME_UNKNOWN');
                return _unwrapManaged(path, body);
            }, function () { throw new Error('OUTCOME_UNKNOWN'); });
        });
    }

    function _uploadMaintenanceOta(job) {
        var local = maintenanceFirmware;
        var parameters = job.parameters || {};
        if (!local || local.fileName !== parameters.fileName || local.sizeBytes !== parameters.sizeBytes
                || local.sha256 !== parameters.sha256) throw new Error('MAINTENANCE_UPLOAD_REQUIRED');
        var index = 0;
        var chain = Promise.resolve();
        while (index < local.file.size) {
            (function (offset) {
                chain = chain.then(function () {
                    var end = Math.min(offset + 65536, local.file.size);
                    return local.file.slice(offset, end).arrayBuffer().then(function (bytes) {
                        return _deviceOtaChunk(job.operationId, offset, bytes, end === local.file.size);
                    });
                });
            })(index);
            index += 65536;
        }
        return chain;
    }

    function _executeMaintenance(job) {
        return _devicePost('/api/mcp/maintenance/execute', _maintenancePayload(job)).then(function (result) {
            if (job.action === 'OTA_UPLOAD' && result.state === 'UPLOAD_REQUIRED') {
                return _uploadMaintenanceOta(job);
            }
            return result;
        }).finally(_clearMaintenanceLocal);
    }

    var JOB_HANDLERS = {
        'device.screen.read': async function (job) {
            if (!Number.isInteger(job.page) || job.page < 1 || job.page > 16 ||
                !['choices','state','history'].includes(job.kind)) throw new Error('INVALID_ARGUMENT');
            if (job.kind === 'history' && (typeof job.sourceRef !== 'string' ||
                !/^[a-zA-Z0-9_.:-]{1,96}$/.test(job.sourceRef))) throw new Error('INVALID_ARGUMENT');
            var revision = await readGlobalRevision();
            var result = { revision: revision };
            if (job.kind === 'choices') {
                result.choices = await _deviceGet('/api/screen-panel/choices?kind=all&page=' + job.page + '&pageSize=25');
                if (job.page === 1) {
                    var devices = await _deviceGetPeripheralConfig();
                    result.displays = devices.peripherals.filter(p => p.type === 56).map(p => ({
                        id:p.id, name:p.name, type:56, enabled:p.enabled, params:{
                            width:p.params?.width,height:p.params?.height,rotation:p.params?.rotation,
                            driver:p.params?.driver,touch:p.params?.touch
                        }
                    }));
                    var panel = await _deviceGet('/api/screen-panel/config');
                    result.capabilities = panel.capabilities;
                    result.application = panel.application;
                }
            } else if (job.kind === 'state') {
                var state = await _deviceGet('/api/screen-panel/state');
                result.state = {items:state.items || {}, clock:state.clock, available:state.available};
                result.application = state.application;
            } else result.history = await _deviceGet('/api/periph-exec/history?sourceRef=' + encodeURIComponent(job.sourceRef));
            if (!revision || revision !== await readGlobalRevision()) throw new Error('CONFIG_REVISION_CONFLICT');
            return result;
        },
        'device.info.read': function () {
            return _deviceGet('/api/device/info');
        },
        'device.capabilities.read': function () {
            // 能力刷新携带外设类型目录（原始 body，有界）与执行目录状态标记；
            // 执行目录本体经独立的 execution-catalog 任务通道（见下）；
            // 顶层附带当前固件版本，云端据此把刷新结果写回注册并做目录新鲜度绑定
            return _sequentialRequests([
                () => _deviceGet('/api/system/capabilities'),
                () => _deviceGetRaw('/api/peripherals/types'),
                () => _fetchExecutionCatalog(),
                () => _deviceGet('/api/system/info?brief=1'),
                () => _deviceGetRaw(EXEC_REVISION_PATH)
            ]).then(function (results) {
                return _buildCapabilities(results[0], results[1], results[2], results[4], results[3], true);
            });
        },
        'device.execution-catalog.read': function () {
            // 独立的执行目录读取任务：失败/畸形即明确 FAILED（云端据此保留旧注册），
            // 结果受 MAX_EXEC_CATALOG_BYTES 有界约束
            return _fetchExecutionCatalog().then(function (result) {
                if (!result || result.failed) throw new Error('DEVICE_API_FAILED');
                return result.catalog;
            });
        },
        'device.peripheral.read': function (job) {
            var query = job.action === 'scan' ? '&action=scan&startAddress=' + job.startAddress : '';
            return _deviceGet('/api/peripherals/read?id=' + encodeURIComponent(job.peripheralId) + query);
        },
        'device.config.section.read': function (job) {
            var path = SECTION_PATHS[job.section];
            if (!path) return Promise.reject(new Error('INVALID_ARGUMENT'));
            return job.section === 'peripherals' ? _deviceGetPeripheralConfig() : _deviceGet(path);
        },
        'device.config.snapshot.read': function (job) {
            var query = job.section ? '?sections=' + encodeURIComponent(job.section) : '';
            var attempts = 0;
            // 只读快照在瞬时内存压力下最多读取三次；离页立即停止，写任务不重试。
            function readSnapshot() {
                if (!running) return Promise.reject(new Error('DEVICE_API_FAILED'));
                attempts++;
                var lightPath = LIGHT_SNAPSHOT_PATHS[job.section];
                var request;
                if (lightPath) {
                    var revision = '', initialReview;
                    request = _deviceGetRaw(EXEC_REVISION_PATH).then(function (before) {
                        initialReview = _reviewMetadata(before);
                        revision = before && before.revision;
                        if (typeof revision !== 'string' || !revision) throw new Error('DEVICE_API_FAILED');
                        if (job.section === 'peripherals') return _deviceGetPeripheralConfig();
                        if (job.section !== 'periphExec') return _deviceGet(lightPath);
                        return _deviceGet(lightPath).then(function (rows) {
                            if (!Array.isArray(rows)) return rows;
                            if (rows.length > 32) throw new Error('DEVICE_API_FAILED');
                            var complete = [];
                            return rows.reduce(function (chain, row) {
                                if (Array.isArray(row.triggers) && Array.isArray(row.actions)) {
                                    complete.push(row);
                                    return chain;
                                }
                                return chain.then(function () {
                                    return _deviceGet('/api/periph-exec?id=' + encodeURIComponent(row.id)).then(function (detail) {
                                        complete.push(detail);
                                    });
                                });
                            }, Promise.resolve()).then(function () { return { rules: _persistedExecutionRules(complete) }; });
                        });
                    }).then(function (value) {
                        return _deviceGetRaw(EXEC_REVISION_PATH).then(function (after) {
                            if (!after || after.revision !== revision) throw new Error('DEVICE_API_FAILED');
                            var normalized = value;
                            if (Array.isArray(value) && job.section === 'peripherals') normalized = { peripherals: value };
                            else if (Array.isArray(value) && job.section === 'periphExec') normalized = { rules: value };
                            else if (Array.isArray(value) && job.section === 'ruleScripts') normalized = { scripts: value };
                            var sections = {};
                            var row = { revision: revision, value: normalized };
                            if (initialReview) {
                                if (JSON.stringify(initialReview) !== JSON.stringify(_reviewMetadata(after))) {
                                    throw new Error('DEVICE_API_FAILED');
                                }
                                row.schemaVersion = initialReview.sections[job.section].schemaVersion;
                                row.readOnly = initialReview.sections[job.section].readOnly;
                            }
                            sections[job.section] = row;
                            return { success: true, revision: revision, sections: sections };
                        });
                    });
                } else {
                    request = _deviceGet('/api/mcp/config/snapshot' + query);
                }
                return request.catch(function (err) {
                    var retryable = err && (err.message === 'DEVICE_API_FAILED' || err.status === 503 || err.status === 429);
                    if (attempts >= 3 || !running || !retryable) throw err;
                    return new Promise(function (resolve) {
                        setTimeout(resolve, attempts * 1000);
                    }).then(readSnapshot);
                });
            }
            return readSnapshot();
        },
        'device.config.revision.read': function () {
            return _deviceGetRaw(EXEC_REVISION_PATH).then(function (capabilities) {
                if (!capabilities || typeof capabilities.revision !== 'string' || !capabilities.revision) {
                    throw new Error('DEVICE_API_FAILED');
                }
                return capabilities;
            });
        },
        'device.config.preflight': function (job) {
            return _devicePost('/api/mcp/config/preflight', {
                baseRevision: job.baseRevision, operations: job.operations
            });
        },
        'device.config.apply': function (job) {
            return _devicePost('/api/mcp/config/apply', {
                draftId: job.draftId, baseRevision: job.baseRevision, approvalHash: job.approvalHash,
                idempotencyKey: job.deviceIdempotencyKey, operations: job.operations
            });
        },
        'device.config.operation.read': function (job) {
            return _deviceGet('/api/mcp/config/operations/' + encodeURIComponent(job.operationId));
        },
        'device.config.readback': function (job) {
            return _devicePost('/api/mcp/config/readback', { operationId: job.operationId });
        },
        'device.config.rollback': function (job) {
            return _devicePost('/api/mcp/config/rollback', {
                operationId: job.operationId, currentRevision: job.currentRevision,
                approvalHash: job.approvalHash, idempotencyKey: job.deviceIdempotencyKey
            });
        },
        // 有界 MQTT 连接测试：启动暂存探测后按 testId 有界轮询状态（不含任何秘密值；
        // 秘密由设备本地配置承载）。超时即失败，不自动重试、不自动重连循环。
        'device.mqtt.test': function (job) {
            var generation = sessionGeneration;
            return _devicePost('/api/mcp/mqtt/test', {
                draftId: job.draftId, baseRevision: job.baseRevision, operations: job.operations
            }).then(function (started) {
                return _pollMqttTest(started.testId, job, generation);
            });
        },
        'device.maintenance.execute': function (job) {
            return _executeMaintenance(job);
        },
        'device.maintenance.read': function (job) {
            return _deviceGet('/api/mcp/maintenance/operations/' + encodeURIComponent(job.operationId));
        }
    };

    var MQTT_TEST_POLL_INTERVAL_MS = 1000;
    // 设备测试窗口 20 秒 + 余量；绝不超出任务截止时间
    var MQTT_TEST_MAX_WAIT_MS = 25000;

    async function _pollMqttTest(testId, job, generation) {
        var budget = Math.min(Date.now() + MQTT_TEST_MAX_WAIT_MS, _expiresAt(job) - 2000);
        while (generation === sessionGeneration && Date.now() < budget) {
            var data = await _deviceGet('/api/mcp/mqtt/test?testId=' + encodeURIComponent(testId));
            if (!data || typeof data !== 'object') throw new Error('DEVICE_API_FAILED');
            if (data.finished === true) {
                var connected = data.connected === true && data.restoreBlocked !== true;
                var result = { success: connected, connected: data.connected === true,
                    finished: true, restoreBlocked: data.restoreBlocked === true };
                if (!connected) result.code = 'MQTT_CONNECT_FAILED';
                return result;
            }
            if (data.active !== true) throw new Error('DEVICE_API_FAILED');
            await new Promise(resolve => setTimeout(resolve, MQTT_TEST_POLL_INTERVAL_MS));
        }
        throw new Error('MQTT_TEST_TIMEOUT');
    }

    function _expiresAt(job) {
        return Math.min(job.deadlineAt ?? Infinity, job.leaseExpiresAt ?? Infinity);
    }

    function _validateJob(job) {
        if (!job || typeof job !== 'object') return 'INVALID_ARGUMENT';
        if (!job.jobId || typeof job.jobId !== 'string') return 'INVALID_ARGUMENT';
        if (!job.idempotencyKey || typeof job.idempotencyKey !== 'string') return 'INVALID_ARGUMENT';
        if (typeof JOB_HANDLERS[job.type] !== 'function') return 'INVALID_ARGUMENT';
        if ((job.status !== undefined && job.status !== 'LEASED') ||
            (job.duplicate !== undefined && job.duplicate !== false)) return 'INVALID_ARGUMENT';
        for (var i = 0; i < FORBIDDEN_JOB_KEYS.length; i++) {
            if (Object.prototype.hasOwnProperty.call(job, FORBIDDEN_JOB_KEYS[i])) return 'INVALID_ARGUMENT';
        }
        for (var key in job) {
            if (Object.prototype.hasOwnProperty.call(job, key) && ALLOWED_JOB_KEYS.indexOf(key) < 0) {
                return 'INVALID_ARGUMENT';
            }
        }
        if (job.type === 'device.peripheral.read'
                && (typeof job.peripheralId !== 'string' || !/^[A-Za-z0-9_.:@-]{1,64}$/.test(job.peripheralId)
                    || job.section !== undefined || (job.action !== undefined && job.action !== 'scan')
                    || (job.startAddress !== undefined
                        && (!Number.isInteger(job.startAddress) || job.startAddress < 1 || job.startAddress > 126)))) {
            return 'INVALID_ARGUMENT';
        }
        if (job.type === 'device.config.section.read' && !SECTION_PATHS[job.section]) return 'INVALID_ARGUMENT';
        if (job.type === 'device.config.snapshot.read' && job.section && !SNAPSHOT_SECTIONS[job.section]) {
            return 'INVALID_ARGUMENT';
        }
        if (job.type === 'device.config.revision.read' && job.section) return 'INVALID_ARGUMENT';
        if (['device.config.operation.read', 'device.config.readback', 'device.config.rollback'].indexOf(job.type) >= 0
                && (typeof job.operationId !== 'string' || !/^[A-Za-z0-9-]{1,128}$/.test(job.operationId))) {
            return 'INVALID_ARGUMENT';
        }
        if (['device.config.preflight', 'device.config.apply'].indexOf(job.type) >= 0
                && !Array.isArray(job.operations)) return 'INVALID_ARGUMENT';
        if (job.type === 'device.mqtt.test'
                && (!_isNonBlankString(job.draftId, 40) || !_isNonBlankString(job.baseRevision, 128)
                        || !Array.isArray(job.operations))) return 'INVALID_ARGUMENT';
        if (job.type === 'device.maintenance.execute') {
            if (!_isNonBlankString(job.operationId, 64) || !_isNonBlankString(job.approvalHash, 64)
                    || !_isNonBlankString(job.currentRevision, 128) || !_isNonBlankString(job.deviceIdempotencyKey, 128)
                    || ['OTA_UPLOAD', 'RESTART', 'FACTORY_RESET', 'ACCOUNT_UPDATE', 'ACCOUNT_UNLOCK',
                        'OUTPUT_COMMAND'].indexOf(job.action) < 0
                    || !_isNonBlankString(job.target, 64) || !_isObject(job.parameters)
                    || ['ADMIN', 'DEVICE_BROWSER'].indexOf(job.channel) < 0) return 'INVALID_ARGUMENT';
        }
        if (job.type === 'device.maintenance.read' && !_isNonBlankString(job.operationId, 64)) {
            return 'INVALID_ARGUMENT';
        }
        return null;
    }

    function _executeJob(job) {
        var generation = sessionGeneration;
        if (!job || typeof job !== 'object') return Promise.resolve(false);
        var invalid = _validateJob(job);
        if (invalid) {
            return _submitResult(job.jobId, job.idempotencyKey, 'FAILED', null, invalid);
        }
        var expires = _expiresAt(job);
        if (!(Date.now() < expires)) {
            return _submitResult(job.jobId, job.idempotencyKey, 'UNKNOWN', null, 'DEADLINE_EXCEEDED');
        }
        var writeJob = UNCERTAIN_RESULT_JOB_TYPES.indexOf(job.type) >= 0;
        return Promise.resolve()
            .then(function () { return JOB_HANDLERS[job.type](job); })
            .then(function (data) {
                if (generation !== sessionGeneration) return false;
                if (Date.now() >= expires) {
                    return _submitResult(job.jobId, job.idempotencyKey, 'UNKNOWN', null, 'DEADLINE_EXCEEDED');
                }
                var json;
                try {
                    json = JSON.stringify(data === undefined ? null : data);
                } catch (e) {
                    return _submitResult(job.jobId, job.idempotencyKey, writeJob ? 'UNKNOWN' : 'FAILED', null,
                        writeJob ? 'OUTCOME_UNKNOWN' : 'INVALID_ARGUMENT');
                }
                // 超限结果明确失败，不截断伪造成功；写后无法证明结果时保持 UNKNOWN。
                // 执行目录任务有独立的有界上限（生产尺寸依据见 MAX_EXEC_CATALOG_BYTES 注释）
                var limit = job.type === 'device.execution-catalog.read' ? MAX_EXEC_CATALOG_BYTES :
                    (['device.config.snapshot.read', 'device.config.section.read', 'device.config.revision.read']
                        .indexOf(job.type) >= 0 ? MAX_SNAPSHOT_RESULT_BYTES : MAX_RESULT_BYTES);
                if (_utf8Bytes(json) > limit) {
                    return _submitResult(job.jobId, job.idempotencyKey, writeJob ? 'UNKNOWN' : 'FAILED', null,
                        writeJob ? 'OUTCOME_UNKNOWN' : 'RESULT_TOO_LARGE');
                }
                return _submitResult(job.jobId, job.idempotencyKey, 'SUCCEEDED', data, null);
            })
            .catch(function (err) {
                if (generation !== sessionGeneration) return false;
                var code = (err && err.message === 'INVALID_ARGUMENT') ? 'INVALID_ARGUMENT' :
                    (err && err.message) || 'DEVICE_API_FAILED';
                if (writeJob && !(err && err.known)) {
                    return _submitResult(job.jobId, job.idempotencyKey, 'UNKNOWN', null, 'OUTCOME_UNKNOWN');
                }
                return _submitResult(job.jobId, job.idempotencyKey, 'FAILED', null, code);
            });
    }

    function _submitResult(jobId, idempotencyKey, status, result, error) {
        if (!session || !jobId) return Promise.resolve(false);
        return _cloudPost(session.cloudBase + '/connector/v1/jobs/' + encodeURIComponent(jobId) + '/result', {
            status: status,
            result: result === undefined ? null : result,
            error: error || null,
            idempotencyKey: idempotencyKey
        }, session.token, null, false, HEARTBEAT_REQUEST_TIMEOUT_MS).then(function (resp) {
            return resp.status === 200;
        }).catch(function () {
            return false;
        });
    }

    // ---------- 长轮询 ----------

    function _pollLoop(pollWaitMs) {
        if (!running || !session) return;
        var now = Date.now();
        if (now >= session.sessionExpiresAt) {
            _expireSession();
            return;
        }
        if (refreshInFlight) {
            pollAwaitingRefresh = true;
            return;
        }
        if (now >= session.tokenExpiresAt) {
            // 后台定时器延迟后的绝对时间复核：先续期再轮询，绝不携带已到期 token
            pollAwaitingRefresh = true;
            _requestImmediateRefresh();
            return;
        }
        activePollWaitMs = pollWaitMs;
        var waitMs = Math.min(MAX_POLL_WAIT_MS, pollWaitMs || MAX_POLL_WAIT_MS);
        pollController = new AbortController();
        var controller = pollController;
        var tokenAtStart = session.token;
        _cloudPost(session.cloudBase + '/connector/v1/jobs/poll', { waitMs: waitMs }, session.token,
            controller.signal, false, HEARTBEAT_REQUEST_TIMEOUT_MS)
            .then(function (resp) {
                if (!running || controller !== pollController) return 'stale';
                if (resp.status === 401) {
                    // 轮询期间 token 被续期轮换：直接用新 token 继续；否则会话已失效
                    if (session && (session.token !== tokenAtStart || refreshInFlight)) return 'ok';
                    _expireSession();
                    return 'stopped';
                }
                if (!resp || resp.status !== 200) return 'failed';
                consecutiveErrors = 0;
                var jobs = (resp.body && resp.body.jobs) || [];
                return jobs.slice(0, 8).reduce(function (p, job) {
                    return p.then(function () { return controller === pollController && _executeJob(job); });
                }, Promise.resolve()).then(function () { return 'ok'; });
            })
            .then(function (outcome) {
                if (!running || controller !== pollController) return;
                if (outcome === 'failed') {
                    _registerFailure(pollWaitMs);
                    return;
                }
                if (outcome === 'stale' || outcome === 'stopped') return;
                _pollLoop(pollWaitMs);
            })
            .catch(function (err) {
                if (!running || controller !== pollController) return;
                _registerFailure(pollWaitMs);
            });
    }

    // 有界失败计数：连续失败达到上限后停机并上报最后状态，不无限轮询
    function _registerFailure(pollWaitMs) {
        consecutiveErrors++;
        if (consecutiveErrors >= MAX_CONSECUTIVE_FAILURES) {
            _haltUnreachable();
            return;
        }
        var delay = Math.min(POLL_RETRY_MAX_MS, POLL_RETRY_BASE_MS * consecutiveErrors + Math.floor(Math.random() * 400));
        retryTimer = setTimeout(function () {
            retryTimer = null;
            if (running) _pollLoop(pollWaitMs);
        }, delay);
    }

    function _haltUnreachable() {
        _pause('unreachable', false);
    }

    // ---------- 心跳与续期 ----------

    function _readResourceSample(onStart) {
        var started = Date.now();
        var results = [];
        // 心跳到期时只读本轮已完成的指标，后续响应不补发到下一轮。
        if (onStart) onStart(snapshot);
        return _sequentialRequests([
            () => _deviceGet('/api/system/metrics'),
            () => _deviceGet('/api/mqtt/status'),
            () => _deviceGet('/api/modbus/status'),
            () => _deviceGetRaw(EXEC_REVISION_PATH)
        ], results).then(snapshot);
        function snapshot() {
            var metrics = results[0] || {};
            var memory = metrics.memory || metrics;
            var mqtt = results[1] || {};
            var modbus = results[2] || {};
            var capabilities = results[3] || {};
            var sample = { sampledAt: started, online: results.some(function (result) { return !!result; }) };
            var heap = metrics.heap || {};
            if (typeof heap.dram_free === 'number') sample.dramFree = heap.dram_free;
            if (typeof heap.dram_largest === 'number') sample.dramMaxBlock = heap.dram_largest;
            if (typeof heap.psram_free === 'number') sample.psramFree = heap.psram_free * 1024;
            if (!metrics.heap && typeof memory.freeHeap === 'number') sample.dramFree = memory.freeHeap;
            if (!metrics.heap && typeof memory.maxAlloc === 'number') sample.dramMaxBlock = memory.maxAlloc;
            if (!metrics.heap && typeof memory.psramFree === 'number') sample.psramFree = memory.psramFree;
            if (typeof metrics.taskStackMinFree === 'number') sample.taskStackMinFree = metrics.taskStackMinFree;
            if (typeof mqtt.state === 'string') sample.mqttState = mqtt.state;
            else if (typeof mqtt.connected === 'boolean') sample.mqttState = mqtt.connected ? 'CONNECTED' : 'DISCONNECTED';
            if (typeof modbus.status === 'string') sample.modbusState = modbus.status;
            else if (typeof modbus.state === 'string') sample.modbusState = modbus.state;
            else if (typeof modbus.connected === 'boolean') sample.modbusState = modbus.connected ? 'CONNECTED' : 'DISCONNECTED';
            if (typeof capabilities.revision === 'string' && capabilities.revision) sample.configRevision = capabilities.revision;
            return sample;
        }
    }

    function _notifyStatus() {
        window.dispatchEvent(new CustomEvent('fastbee:mcp-connector-status'));
    }

    function _refreshResourceSample() {
        if (resourceSamplePending) return;
        resourceSamplePending = true;
        var generation = sessionGeneration;
        _readResourceSample(function (snapshot) { resourceSample = snapshot; })
            .finally(function () {
                if (generation === sessionGeneration) resourceSamplePending = false;
            });
    }

    function _sendHeartbeat() {
        heartbeatTimer = null;
        if (!running || !session) return;
        // 绝对时间复核：会话到期即清除；token 已到期先触发单飞续期，不携带过期 token 心跳
        if (Date.now() >= session.sessionExpiresAt) {
            _expireSession();
            return;
        }
        if (Date.now() >= session.tokenExpiresAt) {
            _requestImmediateRefresh();
            _scheduleHeartbeat();
            return;
        }
        var body = { state: lastState };
        var sample = resourceSample && resourceSample();
        if (sample && Date.now() - sample.sampledAt <= HEARTBEAT_INTERVAL_MS) {
            body.resources = sample;
        } else if (resourceSamplePending || lastState === 'unreachable') {
            body.resources = { online: false };
        }
        if (body.resources) body.state = body.resources.online ? 'online' : 'unreachable';
        resourceSample = null;
        var generation = sessionGeneration;
        var heartbeatToken = session.token;
        _cloudPost(session.cloudBase + '/connector/v1/heartbeat', body, heartbeatToken, null, false,
            HEARTBEAT_REQUEST_TIMEOUT_MS)
            .then(function (resp) {
                if (generation !== sessionGeneration || !running) return;
                if (resp && resp.status === 401) {
                    // 旧令牌发出的心跳可能落后于续期。只用新令牌补发状态，不重放设备动作。
                    if (session && session.token !== heartbeatToken) return _sendHeartbeat();
                    if (refreshInFlight) {
                        heartbeatAwaitingRefresh = true;
                        return;
                    }
                    _expireSession();
                    return;
                }
                if (!resp || resp.status !== 200) {
                    lastHeartbeatError = 'HEARTBEAT_FAILED';
                    _notifyStatus();
                    _registerHeartbeatFailure();
                    return;
                }
                var grant = resp.body;
                if (session && session.selfService && grant && Number.isSafeInteger(grant.pairingCodeExpiresAt) &&
                    ['ACTIVE', 'REDEEMED', 'EXPIRED', 'LOCKED'].indexOf(grant.pairingCodeStatus) >= 0) {
                    grantStatus = grant.pairingCodeStatus;
                    grantExpiry = grant.pairingCodeExpiresAt;
                }
                lastHeartbeatAt = Date.now();
                lastHeartbeatError = '';
                lastState = body.state;
                heartbeatFailures = 0;
                _notifyStatus();
                _scheduleHeartbeat();
            })
            .catch(function () {
                if (generation !== sessionGeneration) return;
                lastHeartbeatError = 'CLOUD_UNREACHABLE';
                _notifyStatus();
                if (running) _registerHeartbeatFailure();
            });
    }

    function _scheduleHeartbeat() {
        clearTimeout(sampleTimer);
        clearTimeout(heartbeatTimer);
        // Start the next sample early. Slow device APIs must never delay a heartbeat.
        sampleTimer = setTimeout(_refreshResourceSample, HEARTBEAT_INTERVAL_MS - 5000);
        heartbeatTimer = setTimeout(_sendHeartbeat, HEARTBEAT_INTERVAL_MS);
    }

    // 轮询成功不能证明心跳成功。
    function _registerHeartbeatFailure() {
        if (++heartbeatFailures >= MAX_CONSECUTIVE_FAILURES) {
            _haltUnreachable();
            return;
        }
        _scheduleHeartbeat();
    }

    // 单飞续期请求：已有续期在途或已排程（含退避）时不重复触发，保留失败上限
    function _requestImmediateRefresh() {
        if (refreshInFlight || refreshTimer) return;
        _scheduleRefresh(0);
    }

    function _scheduleRefresh(retryDelay) {
        clearTimeout(refreshTimer);
        refreshTimer = null;
        if (!session) return;
        // 最后一次续期可能已封顶，不能在会话结束前一分钟连续零延迟刷新。
        if (session.tokenExpiresAt >= session.sessionExpiresAt) return;
        var remaining = session.tokenExpiresAt - Date.now();
        var delay = typeof retryDelay === 'number' ? retryDelay
            : remaining - TOKEN_REFRESH_MARGIN_MS;
        if (remaining > 0 && delay <= 0 && typeof retryDelay !== 'number') {
            delay = Math.max(1000, Math.floor(remaining / 2));
        }
        if (delay < 0) delay = 0;
        refreshTimer = setTimeout(function () {
            refreshTimer = null;
            if (!running || !session) return;
            if (Date.now() >= session.sessionExpiresAt) {
                _expireSession();
                return;
            }
            refreshInFlight = true;
            var refreshing = session;
            _cloudPost(session.cloudBase + '/connector/v1/token/refresh', {}, session.token, null, false, HEARTBEAT_REQUEST_TIMEOUT_MS)
                .then(function (resp) {
                    if (session !== refreshing) return;
                    refreshInFlight = false;
                    var body = resp && resp.status === 200 ? resp.body : null;
                    var validExpiry = body && typeof body.connectorToken === 'string' && body.connectorToken
                        && typeof body.tokenExpiresAt === 'number' && typeof body.sessionExpiresAt === 'number'
                        && Number.isFinite(body.tokenExpiresAt) && Number.isFinite(body.sessionExpiresAt)
                        && body.tokenExpiresAt > Date.now() && body.sessionExpiresAt > Date.now();
                    if (validExpiry) {
                        session.token = body.connectorToken;
                        session.tokenExpiresAt = body.tokenExpiresAt;
                        session.sessionExpiresAt = body.sessionExpiresAt;
                        refreshFailures = 0;
                        _save();
                    }
                    else if (resp && resp.status === 401) {
                        _expireSession();
                        return;
                    }
                    else {
                        _registerRefreshFailure();
                        return;
                    }
                    if (running) _scheduleRefresh();
                    if (heartbeatAwaitingRefresh) {
                        heartbeatAwaitingRefresh = false;
                        if (running) _sendHeartbeat();
                    }
                    // 轮询因 token 到期挂起时，续期成功后按原轮询参数恢复
                    if (pollAwaitingRefresh) {
                        pollAwaitingRefresh = false;
                        if (running) _pollLoop(activePollWaitMs);
                    }
                })
                .catch(function () {
                    if (session !== refreshing) return;
                    refreshInFlight = false;
                    if (running) _registerRefreshFailure();
                });
        }, delay);
    }

    function _registerRefreshFailure() {
        refreshFailures++;
        if (refreshFailures >= MAX_CONSECUTIVE_FAILURES) {
            _haltUnreachable();
            return;
        }
        var delay = Math.min(REFRESH_RETRY_MAX_MS,
            REFRESH_RETRY_BASE_MS * Math.pow(2, refreshFailures - 1));
        _scheduleRefresh(delay);
    }

    function _scheduleSessionCap() {
        clearTimeout(capTimer);
        capTimer = null;
        if (!session) return;
        var delay = session.sessionExpiresAt - Date.now();
        if (delay < 0) delay = 0;
        capTimer = setTimeout(function () {
            capTimer = null;
            _expireSession();
        }, delay);
    }

    // ---------- 生命周期 ----------

    function _stopPolling(resume) {
        running = false;
        wantResume = resume;
        sessionGeneration++;
        pollAwaitingRefresh = heartbeatAwaitingRefresh = false;
        resourceSample = null;
        resourceSamplePending = false;
        if (pairController) pairController.abort();
        if (pollController) pollController.abort();
        pollController = null;
        cancelVoiceTrial();
        clearTimeout(sampleTimer);
        clearTimeout(heartbeatTimer);
        clearTimeout(refreshTimer);
        clearTimeout(capTimer);
        clearTimeout(retryTimer);
        sampleTimer = heartbeatTimer = refreshTimer = capTimer = retryTimer = null;
    }

    function _expireSession() {
        stop();
        _clearSession();
    }

    function _pause(state, keepalive) {
        if (!running) {
            if (state === 'offline' && pairController) pairController.abort();
            return;
        }
        lastState = state;
        _stopPolling(true);
        if (session) {
            // 上报最后状态后暂停；keepalive 保证离页场景也能发出
            _cloudPost(session.cloudBase + '/connector/v1/heartbeat', { state: state }, session.token, null, keepalive)
                .catch(function () { /* 离线场景忽略失败 */ });
        }
    }

    function _resume() {
        if (!wantResume || running || !session) return;
        wantResume = false;
        lastState = 'online';
        start();
    }

    function _bindListeners() {
        if (listenersBound) return;
        listenersBound = true;
        window.addEventListener('pagehide', function () {
            _clearMaintenanceLocal();
            _pause('offline', true);
        });
        // bfcache 恢复：页面从缓存回显时继续轮询（pagehide 时已记录 wantResume）
        window.addEventListener('pageshow', function (event) {
            if (event && event.persisted) _resume();
        });
        window.addEventListener('offline', function () { _pause('offline', false); });
        window.addEventListener('online', function () { _resume(); });
        document.addEventListener('visibilitychange', function () {
            if (document.hidden) {
                cancelVoiceTrial();
                // 自助会话在页面打开期间自动后台运行；其他会话需显式授权
                if (_sessionBackgroundAllowed()) return;
                _pause('hidden', false);
            }
            else _resume();
        });
    }

    function start(options) {
        _load();
        if (!session || !session.token || !session.cloudBase) return false;
        if (running) return true;
        running = true;
        wantResume = false;
        pollAwaitingRefresh = false;
        consecutiveErrors = 0;
        heartbeatFailures = 0;
        refreshFailures = 0;
        lastState = 'online';
        _bindListeners();
        _sendHeartbeat();
        _scheduleRefresh();
        _scheduleSessionCap();
        var pollWaitMs = options && typeof options.pollWaitMs === 'number' ? options.pollWaitMs : MAX_POLL_WAIT_MS;
        _pollLoop(pollWaitMs);
        return true;
    }

    function stop() {
        _stopPolling(false);
        _clearMaintenanceLocal();
    }

    function revoke() {
        _load();
        if (!session) return Promise.resolve(false);
        var base = session.cloudBase;
        var token = session.token;
        stop();
        _clearSession();
        return _cloudPost(base + '/connector/v1/revoke', {}, token, null, false)
            .then(function (resp) { return resp.status === 200; })
            .catch(function () { return false; });
    }

    function _sessionBackgroundAllowed() {
        return !!session && (session.selfService === true || session.backgroundAllowed === true);
    }

    // 自助会话页面打开期间自动后台运行；其他会话只对当前配对显式授权，pagehide/offline/revoke/到期仍停止
    function setBackgroundAllowed(allowed) {
        _load();
        if (!session) return false;
        if (session.selfService === true) return true;
        session.backgroundAllowed = allowed === true;
        _save();
        if (session.backgroundAllowed) {
            // 已配对且当前因 hidden 暂停：立即恢复
            if (lastState === 'hidden') _resume();
        } else if (document.hidden) {
            // 撤销授权且页面仍 hidden：按原逻辑暂停
            _pause('hidden', false);
        }
        return true;
    }

    function status() {
        _load();
        return {
            paired: !!session,
            running: running,
            deviceId: session ? session.deviceId : null,
            cloudBase: session ? session.cloudBase : null,
            selfService: session ? session.selfService === true : false,
            tokenExpiresAt: session ? session.tokenExpiresAt : null,
            sessionExpiresAt: session ? session.sessionExpiresAt : null,
            backgroundAllowed: _sessionBackgroundAllowed(),
            state: lastState,
            lastHeartbeatAt: lastHeartbeatAt,
            pairingCodeStatus: session && session.selfService ? grantStatus : '',
            pairingCodeExpiresAt: session && session.selfService ? grantExpiry : 0,
            lastHeartbeatError: lastHeartbeatError,
            consecutiveErrors: consecutiveErrors,
            heartbeatFailures: heartbeatFailures,
            refreshFailures: refreshFailures
        };
    }

    function requestMaintenanceConfirmation(request) {
        _load();
        if (!session) return Promise.reject(new Error('MCP_UNPAIRED'));
        return _cloudPost(session.cloudBase + '/connector/v1/maintenance/confirmation', request,
            session.token, null, false).then(function (resp) {
                if (resp.status !== 200 || !resp.body || !resp.body.operationId) {
                    throw new Error((resp.body && (resp.body.error || resp.body.message)) || 'CONFIRMATION_REQUIRED');
                }
                return resp.body;
            });
    }

    function executeMaintenance(operationId, request, decision) {
        _load();
        if (!session) return Promise.reject(new Error('MCP_UNPAIRED'));
        return _cloudPost(session.cloudBase + '/connector/v1/maintenance/operations/'
            + encodeURIComponent(operationId) + '/execute', { request: request, decision: decision },
            session.token, null, false).then(function (resp) {
                if (resp.status !== 200 || !resp.body) {
                    throw new Error((resp.body && (resp.body.error || resp.body.message)) || 'MAINTENANCE_REJECTED');
                }
                return resp.body;
            });
    }

    function submitSecret(secretRef, value, idempotencyKey) {
        if (!isSecretRef(secretRef) ||
            typeof value !== 'string' || value.length > 1024 || typeof idempotencyKey !== 'string' ||
            !idempotencyKey || idempotencyKey.length > 80) return Promise.reject(new Error('INVALID_ARGUMENT'));
        return _devicePost('/api/mcp/secrets/' + encodeURIComponent(secretRef), { value: value, idempotencyKey: idempotencyKey });
    }

    function readGlobalRevision() {
        return JOB_HANDLERS['device.config.revision.read']().then(function (capabilities) {
            return capabilities.revision;
        });
    }

    window.FastBeeAiMcpConnector = {
        pair: pair,
        cancelEnterprisePair: cancelEnterprisePair,
        canStartVoiceTrial: canStartVoiceTrial,
        startVoiceTrial: startVoiceTrial,
        bindVoice: function (base, consent) { return startVoiceTrial(base, consent, false, true); },
        cancelVoiceTrial: cancelVoiceTrial,
        pairDeviceGenerated: pairDeviceGenerated,
        registerDevicePairingCode: registerDevicePairingCode,
        submitSecret: submitSecret,
        prepareMaintenanceOta: prepareMaintenanceOta,
        setMaintenanceSecrets: setMaintenanceSecrets,
        clearMaintenanceLocal: _clearMaintenanceLocal,
        requestMaintenanceConfirmation: requestMaintenanceConfirmation,
        executeMaintenance: executeMaintenance,
        readGlobalRevision: readGlobalRevision,
        readResourceSample: _readResourceSample,
        setBackgroundAllowed: setBackgroundAllowed,
        start: start,
        stop: stop,
        revoke: revoke,
        status: status
    };
})();
