/** Pure screen-panel configuration and layout helpers; loaded before the editor. */
(function() {
    if (typeof AppState === 'undefined') return;

    var SOURCE_KINDS = ['data', 'status', 'gauge', 'bar', 'line', 'weather'];
    var SYSTEM_ACTION_KINDS = ['brightness', 'volume', 'sleep', 'sleep-time', 'touch-beep', 'confirm-idle', 'buzzer', 'local-audio', /* jc-still:start */'jc-snapshot', /* jc-still:end */'voice-chat', 'restart'];
    // The device preview reserves this logical height for page navigation.
    // Template cards must be laid out above it; otherwise the footer paints
    // over the last row and makes a valid-looking layout appear overlapped.
    var DEVICE_FOOTER_HEIGHT = 72;
    var MAX_BOTTOM_NAV_PAGES = 5;
    var MIN_VISIBLE_BRIGHTNESS_PERCENT = 10;
    var CARD_LABELS = {
        data: '数值',
        status: '状态',
        gauge: '仪表',
        bar: '柱状',
        line: '10点折线',
        control: '控制', motor: '步进电机', 'sleep-time': '自动息屏', 'touch-beep': '触摸音', 'confirm-idle': '操作确认',
        clock: '时钟',
        weather: '天气',
        'page-link': '页面入口',
        brightness: '设置亮度',
        volume: '临时音量',
        sleep: '立即息屏',
        'voice-chat': 'AI 语音',
        'local-audio': '本地录放',
/* jc-still:start */        'jc-snapshot': '本机拍照',/* jc-still:end */
        buzzer: '蜂鸣器',
        restart: '重启'
    };
    var CARD_DEFAULTS = {
        data: { title: '数值', display: 'value', size: 'small' },
        status: { title: '状态', display: 'status', size: 'small' },
        gauge: { title: '仪表', display: 'gauge', size: 'wide', min: 0, max: 100 },
        bar: { title: '柱状图', display: 'bar', size: 'wide', min: 0, max: 100 },
        line: { title: '最近趋势', display: 'recent10', size: 'wide' },
        control: { title: '控制', display: 'action', size: 'wide', confirm: true, min: 0, max: 100, step: 1, initialValue: 0 },
        clock: { title: '时间', display: 'clock', size: 'wide' },
        weather: { title: '天气', display: 'weather', size: 'large' },
        'page-link': { title: '打开页面', display: 'page-link', size: 'small' },
        motor: { title: '步进电机', display: 'motor', size: 'large', confirm: true, motorSpeed: 10, motorPulse: 100, motorSpeedStep: 1, motorPulseStep: 100 },
        'sleep-time': { title: '自动息屏', display: 'sleep-time', size: 'wide', systemActionId: 'sleep-time' },
        'touch-beep': { title: '触摸音', display: 'touch-beep', size: 'wide', systemActionId: 'touch-beep' },
        'confirm-idle': { title: '操作确认', display: 'confirm-idle', size: 'wide', systemActionId: 'confirm-idle' },
        brightness: { title: '设置亮度', display: 'brightness', size: 'wide', systemActionId: 'brightness', actionValue: 70 },
        volume: { title: '临时音量', display: 'volume', size: 'wide', systemActionId: 'volume' },
        sleep: { title: '立即息屏', display: 'sleep', size: 'small', systemActionId: 'sleep' },
        'voice-chat': { title: 'AI 语音', display: 'voice-chat', size: 'large', systemActionId: 'voice-chat' },
/* jc-still:start */        'jc-snapshot': { title: '本机拍照', display: 'jc-snapshot', size: 'large', systemActionId: 'jc-snapshot' },/* jc-still:end */
        'local-audio': { title: '本地录放 · 不上传', display: 'local-audio', size: 'wide', systemActionId: 'local-audio' },
        buzzer: { title: '蜂鸣器', display: 'buzzer', size: 'small', systemActionId: 'buzzer' },
        restart: { title: '重启设备', display: 'restart', size: 'small', confirm: true, systemActionId: 'restart' }
    };
    var THEME_IDS = ['dark', 'light', 'high-contrast'];
    var WIRE_KINDS = {
        data: ['value', 'status', 'gauge', 'bar'],
        chart: ['line', 'bar'],
        control: ['switch', 'action', 'number', 'motor'],
        system: ['action', 'slider', 'select', 'switch'],
        clock: ['clock'],
        weather: ['weather'],
        'page-link': ['navigation']
    };

    function uiBackgroundPreset(value) {
        if (value === 'soft-gradient') return 'gradient';
        if (value === 'grid') return 'geometry';
        return value === 'gradient' || value === 'geometry' ? value : 'solid';
    }

    function wireBackgroundPreset(value) {
        if (value === 'gradient') return 'soft-gradient';
        if (value === 'geometry') return 'grid';
        return value === 'soft-gradient' || value === 'grid' ? value : 'solid';
    }

    function uiLayoutId(value) {
        return value === 'detail' ? 'data-detail' : (value || 'mixed-grid');
    }

    function wireLayoutId(value) {
        return value === 'data-detail' ? 'detail' : (value || 'mixed-grid');
    }

    function uiCardKind(card) {
        var kind = String(card && card.kind || 'data');
        var visual = String(card && (card.visualType || card.displayMode) || '');
        if (kind === 'control' && visual === 'motor') return 'motor';
        if (kind === 'chart') return visual === 'bar' ? 'bar' : 'line';
        if (kind === 'system') {
            var action = String(card && card.systemActionId || 'restart').toLowerCase();
            return SYSTEM_ACTION_KINDS.indexOf(action) >= 0 ? action : 'restart';
        }
        if (kind === 'data' && ['status', 'gauge', 'bar'].indexOf(visual) >= 0) return visual;
        if (CARD_DEFAULTS[kind]) return kind;
        return 'data';
    }

    function isSupportedCardInput(card) {
        if (!card || typeof card !== 'object') return false;
        if (CARD_DEFAULTS[card.kind]) return true;
        var visual = String(card.visualType || card.displayMode || '');
        return !!(WIRE_KINDS[card.kind] && WIRE_KINDS[card.kind].indexOf(visual) >= 0 &&
            (card.kind !== 'system' || SYSTEM_ACTION_KINDS.indexOf(String(card.systemActionId || '').toLowerCase()) >= 0));
    }

    function clone(value) {
        if (typeof structuredClone === 'function') return structuredClone(value);
        return JSON.parse(JSON.stringify(value));
    }

    function finiteNumber(value, fallback) {
        var number = Number(value);
        return Number.isFinite(number) ? number : fallback;
    }

    function clamp(value, min, max) {
        return Math.min(max, Math.max(min, value));
    }

    function snap(value, grid) {
        return Math.round(value / grid) * grid;
    }

    function normalizeBrightnessPercent(value) {
        var rounded = clamp(Math.round(finiteNumber(value, 70)), 0, 100);
        return rounded;
    }

    function validIdentifier(value) {
        return /^[A-Za-z0-9_-]{1,40}$/.test(String(value || ''));
    }

    function normalizeBottomNavPageIds(settings, pages) {
        var pageIds = pages.map(function(page) { return String(page.id || ''); }).filter(validIdentifier);
        var requested = Array.isArray(settings && settings.bottomNavPageIds) ? settings.bottomNavPageIds.map(String) : [];
        var seen = {};
        var out = requested.filter(function(id) {
            if (!validIdentifier(id) || pageIds.indexOf(id) < 0 || seen[id]) return false;
            seen[id] = true; return true;
        }).slice(0, MAX_BOTTOM_NAV_PAGES);
        return out.length ? out : pageIds.slice(0, MAX_BOTTOM_NAV_PAGES);
    }

    function safeId(prefix) {
        var suffix = '';
        if (typeof crypto !== 'undefined' && typeof crypto.randomUUID === 'function') {
            suffix = crypto.randomUUID().replace(/-/g, '').slice(0, 12);
        } else {
            suffix = Date.now().toString(36) + Math.random().toString(36).slice(2, 7);
        }
        return prefix + '-' + suffix;
    }

    function defaultConfig() {
        return {
            schemaVersion: 1,
            displayRef: null,
            settings: {
                brightnessPercent: 70,
                idleSleepSeconds: 120,
                touchBeepEnabled: true,
                controlConfirmIdleSeconds: 60,
                homePageId: 'home',
                themeId: 'dark',
                background: { presetId: 'solid' },
                allowSystemRestart: false,
                bottomNavPageIds: ['home']
            },
            pages: [{
                id: 'home',
                title: '首页',
                layoutId: 'mixed-grid',
                layoutMode: 'template',
                canvas: { width: 480, height: 480 },
                cards: []
            }]
        };
    }

    function normalizeConfig(input) {
        var fallback = defaultConfig();
        var config = input && typeof input === 'object' ? clone(input) : fallback;
        config.schemaVersion = 1;
        config.displayRef = config.displayRef || null;
        config.settings = Object.assign({}, fallback.settings, config.settings || {});
        delete config.settings.accentId;
        if (THEME_IDS.indexOf(String(config.settings.themeId || '')) < 0) config.settings.themeId = 'dark';
        config.settings.background = Object.assign({}, fallback.settings.background, config.settings.background || {});
        config.settings.background.presetId = uiBackgroundPreset(config.settings.background.presetId);
        if (!Array.isArray(config.pages) || config.pages.length === 0) config.pages = clone(fallback.pages);
        config.pages = config.pages.map(function(page, index) {
            var normalized = Object.assign({
                id: safeId('page'),
                title: '页面 ' + (index + 1),
                layoutId: 'mixed-grid',
                layoutMode: 'template',
                canvas: {},
                rotation: 0,
                cards: []
            }, page || {});
            normalized.id = String(normalized.id || safeId('page'));
            normalized.title = String(normalized.title || ('页面 ' + (index + 1))).slice(0, 64);
            normalized.layoutId = uiLayoutId(normalized.layoutId);
            if (normalized.themeId !== undefined && THEME_IDS.indexOf(String(normalized.themeId)) < 0) delete normalized.themeId;
            if (normalized.background && typeof normalized.background === 'object') {
                normalized.background = { presetId: uiBackgroundPreset(normalized.background.presetId) };
            }
            normalized.canvas = Object.assign({
                width: finiteNumber(normalized.logicalWidth, 480),
                height: finiteNumber(normalized.logicalHeight, 480)
            }, normalized.canvas || {});
            normalized.canvas.width = clamp(Math.round(finiteNumber(normalized.canvas.width, 480)), 128, 2048);
            normalized.canvas.height = clamp(Math.round(finiteNumber(normalized.canvas.height, 480)), 128, 2048);
            normalized.rotation = [0, 90, 180, 270].indexOf(Number(normalized.rotation)) >= 0 ? Number(normalized.rotation) : 0;
            normalized.cards = Array.isArray(normalized.cards) ? normalized.cards.map(function(card) {
                var kind = uiCardKind(card);
                var item = Object.assign({
                    id: safeId('card'), kind: kind, sourceRef: '', controlRef: '', targetPageId: '',
                    unit: '', precision: 1, min: 0, max: 100, step: 1, initialValue: 0,
                    confirm: false, actionValue: 70
                }, CARD_DEFAULTS[kind], card || {});
                item.id = String(item.id || safeId('card'));
                delete item.editorLocked;
                item.kind = kind;
                item.title = String(item.title || CARD_DEFAULTS[kind].title).slice(0, 64);
                item.unit = String(item.unit || '').slice(0, 16);
                item.precision = clamp(Math.round(finiteNumber(item.precision, 1)), 0, 6);
                item.display = String(card && (card.display || card.visualType || card.displayMode) || item.display || CARD_DEFAULTS[kind].display);
                if (kind === 'line') item.display = 'recent10';
                if (kind === 'page-link') item.display = 'page-link';
                if (SYSTEM_ACTION_KINDS.indexOf(kind) >= 0) {
                    item.systemActionId = kind;
                    item.display = kind === 'sleep-time' && item.display === 'switch' ? 'switch' : kind;
                }
                if (kind === 'brightness') item.actionValue = normalizeBrightnessPercent(item.actionValue);
                if (kind === 'volume') delete item.actionValue;
                item.targetPageId = String(item.targetPageId || item.pageId || '');
                // Older wire cards could omit requireConfirmation (firmware default false).
                item.confirm = card && card.confirm !== undefined ? card.confirm === true :
                    card && card.requireConfirmation !== undefined ? card.requireConfirmation === true :
                    kind === 'motor' && card.kind === 'control' ? false : item.confirm === true;
                item.min = finiteNumber(card && card.min !== undefined ? card.min : card && card.rangeMin, 0);
                item.max = finiteNumber(card && card.max !== undefined ? card.max : card && card.rangeMax, 100);
                item.step = finiteNumber(item.step, 1);
                item.initialValue = finiteNumber(item.initialValue, item.min);
                item.sourceRefs = Array.isArray(item.sourceRefs) ? item.sourceRefs.map(String) : [];
                item.iconId = String(item.iconId || '').slice(0, 24);
                item.bindingFingerprint = String(item.bindingFingerprint || '').slice(0, 64);
                if (item.rect) {
                    item.rect = {
                        x: Math.round(finiteNumber(item.rect.x, 12)), y: Math.round(finiteNumber(item.rect.y, 12)),
                        w: Math.round(finiteNumber(item.rect.w, 210)), h: Math.round(finiteNumber(item.rect.h, 96))
                    };
                }
                // The wire format stores rectangles, not editor size presets.
                item.size = ['small', 'wide', 'large', 'custom'].indexOf(card && card.size) >= 0
                    ? card.size : item.rect ? 'custom' : CARD_DEFAULTS[kind].size;
                return item;
            }) : [];
            return normalized;
        });
        config.settings.brightnessPercent = normalizeBrightnessPercent(config.settings.brightnessPercent);
        if (!config.pages.some(function(page) { return page.id === config.settings.homePageId; })) {
            config.settings.homePageId = config.pages[0].id;
        }
        config.settings.bottomNavPageIds = normalizeBottomNavPageIds(config.settings, config.pages);
        return config;
    }

    function sanitizeConfig(input, choices) {
        var config = normalizeConfig(input);
        return {
            schemaVersion: 1,
            displayRef: config.displayRef || null,
            settings: {
                brightnessPercent: normalizeBrightnessPercent(config.settings.brightnessPercent),
                ...(config.settings.palette !== undefined ? { palette: clone(config.settings.palette) } : {}),
                idleSleepSeconds: finiteNumber(config.settings.idleSleepSeconds, 120),
                touchBeepEnabled: config.settings.touchBeepEnabled !== false,
                controlConfirmIdleSeconds: finiteNumber(config.settings.controlConfirmIdleSeconds, 60),
                homePageId: String(config.settings.homePageId || config.pages[0].id),
                themeId: String(config.settings.themeId || 'dark'),
                background: { presetId: wireBackgroundPreset(config.settings.background && config.settings.background.presetId) },
                allowSystemRestart: config.settings.allowSystemRestart === true,
                bottomNavPageIds: normalizeBottomNavPageIds(config.settings, config.pages)
            },
            pages: config.pages.map(function(page) {
                var cleanPage = {
                    id: String(page.id),
                    title: String(page.title).slice(0, 64),
                    layoutId: wireLayoutId(page.layoutId),
                    layoutMode: page.layoutMode === 'canvas' ? 'canvas' : 'template',
                    logicalWidth: page.canvas.width,
                    logicalHeight: page.canvas.height,
                    rotation: page.rotation,
                    cards: page.cards.map(function(card) {
                        var wireKind = 'data';
                        var visualType = card.display || 'value';
                        if (card.kind === 'line') { wireKind = 'chart'; visualType = 'line'; }
                        else if (card.kind === 'motor') { wireKind = 'control'; visualType = 'motor'; }
                        else if (card.kind === 'control') {
                            wireKind = 'control';
                            if (visualType !== 'switch' && visualType !== 'action' && visualType !== 'number') {
                                var control = (choices || []).find(function(choice) { return choiceRef(choice) === card.controlRef; });
                                var controlType = String(control && control.type || '').toLowerCase();
                                visualType = controlType === 'switch' || controlType === 'number' ? controlType : 'action';
                            }
                        }
                        else if (card.kind === 'clock' || card.kind === 'weather') wireKind = visualType = card.kind;
                        else if (card.kind === 'page-link') { wireKind = 'page-link'; visualType = 'navigation'; }
                        else if (SYSTEM_ACTION_KINDS.indexOf(card.kind) >= 0) { wireKind = 'system'; visualType = ['brightness', 'volume'].includes(card.kind) ? 'slider' : card.kind === 'touch-beep' ? 'switch' : card.kind === 'sleep-time' && card.display === 'switch' ? 'switch' : ['sleep-time', 'confirm-idle'].includes(card.kind) ? 'select' : 'action'; }
                        else visualType = ['status', 'gauge', 'bar'].includes(card.kind) ? card.kind : 'value';
                        var clean = {
                            id: String(card.id), kind: wireKind, visualType: visualType,
                            title: String(card.title || '').slice(0, 64),
                            precision: clamp(Math.round(finiteNumber(card.precision, 1)), 0, 6),
                            rect: {
                                x: Math.round(finiteNumber(card.rect && card.rect.x, 0)),
                                y: Math.round(finiteNumber(card.rect && card.rect.y, 0)),
                                w: Math.round(finiteNumber(card.rect && card.rect.w, 0)),
                                h: Math.round(finiteNumber(card.rect && card.rect.h, 0))
                            },
                            requireConfirmation: card.confirm === true,
                            historyMode: card.kind === 'line' ? 'recent10' : 'none'
                        };
                        if (card.unit) clean.unit = String(card.unit).slice(0, 16);
                        if (card.sourceRef) clean.sourceRef = String(card.sourceRef);
                        if (Array.isArray(card.sourceRefs) && card.sourceRefs.length) clean.sourceRefs = card.sourceRefs.slice(0, 4).map(String);
                        if (card.controlRef) clean.controlRef = String(card.controlRef);
                        if (card.kind === 'page-link') clean.pageId = String(card.targetPageId || '');
                        if (SYSTEM_ACTION_KINDS.indexOf(card.kind) >= 0) clean.systemActionId = card.kind;
                        if (card.kind === 'motor') ['motorSpeed', 'motorPulse', 'motorSpeedStep', 'motorPulseStep'].forEach(function(key) { clean[key] = finiteNumber(card[key], CARD_DEFAULTS.motor[key]); });
                        if (card.kind === 'brightness') clean.actionValue = clamp(Math.round(finiteNumber(card.actionValue, 70)), 0, 100);
                        if (card.iconId) clean.iconId = String(card.iconId).slice(0, 24);
                        if (card.bindingFingerprint) clean.bindingFingerprint = String(card.bindingFingerprint).slice(0, 64);
                        if ((['gauge', 'bar'].indexOf(card.kind) >= 0 ||
                             (card.kind === 'control' && visualType === 'number')) &&
                            finiteNumber(card.max, 100) > finiteNumber(card.min, 0)) {
                            clean.rangeMin = finiteNumber(card.min, 0);
                            clean.rangeMax = finiteNumber(card.max, 100);
                        }
                        if (card.kind === 'control' && visualType === 'number') {
                            clean.step = finiteNumber(card.step, 1);
                            clean.initialValue = finiteNumber(card.initialValue, clean.rangeMin);
                        }
                        if (card.palette !== undefined) clean.palette = clone(card.palette);
                        if (card.pixelArt !== undefined) clean.pixelArt = card.pixelArt;
                        if (card.highAt !== undefined) clean.highAt = card.highAt;
                        if (card.highColor !== undefined) clean.highColor = card.highColor;
                        return clean;
                    })
                };
                if (page.palette !== undefined) cleanPage.palette = clone(page.palette);
                if (page.pixelArt !== undefined) cleanPage.pixelArt = page.pixelArt;
                if (THEME_IDS.indexOf(String(page.themeId || '')) >= 0) cleanPage.themeId = String(page.themeId);
                if (page.background && page.background.presetId) {
                    cleanPage.background = { presetId: wireBackgroundPreset(page.background.presetId) };
                }
                return cleanPage;
            })
        };
    }


    function configEqual(a, b) {
        if (a === b) return true;
        if (!a || !b || typeof a !== 'object' || typeof b !== 'object' || Array.isArray(a) !== Array.isArray(b)) return false;
        var keys = Object.keys(a);
        return keys.length === Object.keys(b).length && keys.every(function(key) {
            return Object.prototype.hasOwnProperty.call(b, key) && configEqual(a[key], b[key]);
        });
    }

    // Arrays are atomic: page order, card placement and navigation must agree.
    function mergeConfig(base, local, remote) {
        var conflicts = [];
        function merge(before, ours, theirs, path) {
            if (configEqual(ours, before)) return theirs;
            if (configEqual(theirs, before) || configEqual(ours, theirs)) return ours;
            var objects = [before, ours, theirs].every(function(value) {
                return value && typeof value === 'object' && !Array.isArray(value);
            });
            if (!objects) { conflicts.push(path); return ours; }
            var result = {};
            Array.from(new Set(Object.keys(before).concat(Object.keys(ours), Object.keys(theirs)))).forEach(function(key) {
                var value = merge(before[key], ours[key], theirs[key], path ? path + '.' + key : key);
                if (value !== undefined) result[key] = value;
            });
            return result;
        }
        return { config: clone(merge(base, local, remote, '')), conflicts: conflicts };
    }

    function minimumCardSize(card) {
        if (card.kind === 'motor') return { w: 280, h: 320 };
/* jc-still:start */        if (card.kind === 'jc-snapshot') return { w: 288, h: 144 };/* jc-still:end */
        if (['brightness', 'volume'].includes(card.kind)) return { w: 180, h: 80 };
        if (card.kind === 'control' && card.display === 'number') return { w: 180, h: 112 };
        if (card.kind === 'bar' && card.sourceRefs && card.sourceRefs.length) return { w: 100, h: 36 + 40 * card.sourceRefs.length };
        if (card.kind === 'line') return { w: 160, h: 136 };
        return { w: 72, h: 56 };
    }

    function choiceRef(item) {
        return String(item && (item.ref || item.sourceRef || item.controlRef || item.id) || '');
    }

    function choiceLabel(item) {
        var label = String(item && (item.label || item.name || item.title || choiceRef(item)) || '未命名项目');
        if (item?.type === 'motor' && item.slaveAddress) return label + ' · 从站 ' + item.slaveAddress;
        return ({ 'Air temperature': '空气温度', 'Air humidity': '空气湿度', 'System uptime': '运行时长', '心知天气 temperature': '心知天气温度' })[label] || label;
    }


    function isControlChoice(item) {
        var kind = String(item && (item.kind || item.category || item.choiceType || item.type) || '').toLowerCase();
        return kind === 'control' || kind === 'switch' || kind === 'action' || !!(item && item.controlRef);
    }

    function isWeatherChoice(item) {
        var kind = String(item && (item.kind || item.category || item.choiceType || item.type) || '').toLowerCase();
        return kind === 'weather' || !!(item && item.weather);
    }

    function unwrapList(response) {
        if (!response || response.success === false) return [];
        var data = response.data;
        if (Array.isArray(data)) return data;
        if (data && Array.isArray(data.items)) return data.items;
        if (data && Array.isArray(data.peripherals)) return data.peripherals;
        return [];
    }

    function displayStateMeta(application) {
        var panel = application && application.panel ? application.panel : application || {};
        var status = String(panel.status || panel.state || 'unknown').toLowerCase();
        var map = {
            running: ['运行中', 'status-badge-success'], active: ['运行中', 'status-badge-success'],
            applied: ['已应用', 'status-badge-neutral'], saved: ['已保存待应用', 'status-badge-warning'],
            draft: ['尚未持久化', 'status-badge-neutral'], apply_failed: ['应用失败', 'status-badge-danger'],
            disabled: ['未启用', 'status-badge-neutral'], pending_restart: ['待重启', 'status-badge-warning'],
            pending: ['待应用', 'status-badge-warning'], degraded: ['运行降级', 'status-badge-warning'],
            error: ['初始化失败', 'status-badge-danger'], no_display: ['未配置屏幕', 'status-badge-warning'],
            unavailable: ['不可用', 'status-badge-danger']
        };
        var meta = map[status] || ['状态未知', 'status-badge-neutral'];
        var runtime = panel.runtime || application?.runtime || {};
        var reason = panel.reason || panel.error || runtime.error || '';
        if (['applied', 'running', 'active'].includes(status)) {
            if (panel.error) meta = map.apply_failed;
            else if (runtime.error === 'SCREEN_DISPLAY_NOT_CONFIGURED') meta = map.no_display;
            else if (runtime.error === 'SCREEN_PANEL_DISABLED') meta = map.disabled;
            else if (runtime.error === 'SCREEN_UI_NOT_COMPILED') meta = ['未编译', 'status-badge-warning'];
            else if (runtime.error === 'SCREEN_RUNTIME_START_IN_PROGRESS') meta = ['初始化中', 'status-badge-warning'];
            else if (/^SCREEN_.*(BUDGET_DENIED|RAM_LOW|RAM_REQUIRED|MEMORY_REQUIRED|ALLOCATION_FAILED)$/.test(runtime.error))
                meta = ['内存不足', 'status-badge-danger'];
            else if (runtime.error === 'SCREEN_RENDER_INIT_FAILED') meta = map.error;
            else if (runtime.error && runtime.error !== 'SCREEN_RUNTIME_BUSY') meta = map.degraded;
            else if (runtime.running === false || runtime.error) meta = ['运行待确认', 'status-badge-warning'];
            else if (runtime.running === true) meta = map.running;
        }
        return {
            text: meta[0], className: meta[1], reason,
            appliedRevision: panel.applied !== false && !panel.pendingRestart && !panel.restartRequired && !panel.error &&
                (['applied', 'running', 'active'].indexOf(status) >= 0 || status === 'unknown' && (panel.applied === true || panel.appliedRevision !== undefined))
                ? finiteNumber(panel.appliedRevision !== undefined ? panel.appliedRevision : panel.revision, -1) : -1,
            pendingRestart: panel.pendingRestart === true || panel.restartRequired === true
        };
    }

    function weatherIconMarkup(iconId, condition, escape) {
        var requested = String(iconId || '').toLowerCase();
        var normalized = requested || String(condition || '').toLowerCase();
        var glyph = '&#9675;';
        if (/clear-night|night|moon/.test(normalized)) glyph = '&#9790;';
        else if (/thunder|storm|lightning/.test(normalized)) glyph = '&#9889;';
        else if (/rain|shower|雨/.test(normalized)) glyph = '&#9748;';
        else if (/snow|雪|cold/.test(normalized)) glyph = '&#10052;';
        else if (/clear|sun|晴|hot/.test(normalized)) glyph = '&#9728;';
        else if (/cloud|overcast|fog|阴|云|雾/.test(normalized)) glyph = '&#9729;';
        else if (/wind/.test(normalized)) glyph = '&#8776;';
        else if (requested) glyph = '&#9670;';
        return '<span class="sp-weather-icon" aria-hidden="true" data-icon-id="' +
            escape(requested || String(condition || 'unknown')) + '">' + glyph + '</span>';
    }

    function cardIconMarkup(iconId, escape) {
        var id = String(iconId || '').toLowerCase();
        if (!id) return '';
        var glyphs = {
            home: '&#8962;', data: '123', chart: '&#9585;', switch: '&#9679;', action: '&#9654;',
            scene: '&#10022;', clock: '&#9716;', weather: '&#9728;', link: '&#8594;', brightness: '&#9728;',
            sleep: '&#9680;', buzzer: '&#9834;', restart: '&#8635;',
            info: 'i', warning: '!'
        };
        return '<span class="sp-card-icon" aria-hidden="true" data-icon-id="' + escape(id) + '">' +
            (glyphs[id] || '&#9670;') + '</span>';
    }

    function isMotorChoice(choice) {
        return choice.type === 'motor' && choice.available === true && choice.allowPanelControl !== false && !!choiceRef(choice);
    }


    function buildThreeScreenTemplate(currentConfig, choices, size, rotation) {
        var available = (choices || []).filter(function(choice) { return choice && choice.available !== false; });
        var weather = (choices || []).find(isWeatherChoice);
        var numeric = available.filter(function(choice) { return isNumericChoice(choice) && !choiceRef(choice).startsWith('system.') && !choiceRef(choice).startsWith('weather.'); });
        var climate = numeric.filter(function(choice) { return /温|湿|temperature|humidity/i.test(choiceLabel(choice) + ' ' + choiceRef(choice)); });
        numeric = (climate.length ? climate : numeric).slice(0, 2);
        function card(kind, id, choice) { return Object.assign(clone(CARD_DEFAULTS[kind]), { id: id, kind: kind }, choice ? {
            title: kind === 'weather' ? CARD_LABELS.weather : choiceLabel(choice), sourceRef: choiceRef(choice), unit: choice.unit || '', precision: finiteNumber(choice.precision, 1)
        } : {}); }
        function page(id, title, cards) { return { id: id, title: title, layoutId: 'mixed-grid', layoutMode: 'template', rotation: rotation, canvas: clone(size), cards: cards }; }
        var home = [card('clock', 'home-clock')].concat(numeric.map(function(item, i) { return card('data', 'home-data-' + i, item); }));
        if (weather) home.push(card('weather', 'home-weather', weather));
        var pages = [page('home', '首页', home)];
        if (numeric.length) pages.push(page('trend', '温湿度趋势', numeric.map(function(item, i) { return card('line', 'trend-' + i, item); })));
        if (available.filter(isMotorChoice).length === 1) pages.push(page('motor', CARD_LABELS.motor, [card('motor', 'motor-main')]));
        var actions = available.filter(function(item) { return isControlChoice(item) && item.type !== 'motor' && item.allowPanelControl !== false; }).slice(0, 4);
        if (actions.length) pages.push(page('controls', '外设执行', actions.map(function(item, index) { return Object.assign(card('control', 'control-' + index), { title: choiceLabel(item), controlRef: choiceRef(item), display: item.type || 'action', confirm: item.requiresConfirmation === true }); })));
        var system = page('system', '系统设置', ['brightness', 'sleep-time', 'touch-beep', 'confirm-idle', 'sleep'].map(function(kind) { return card(kind, 'system-' + kind); }));
        system.layoutId = 'data-detail';
        pages.push(system);
        var config = normalizeConfig({ schemaVersion: 1, displayRef: currentConfig.displayRef || null, settings: clone(currentConfig.settings), pages: pages });
        config.settings.homePageId = 'home'; return config;
    }

    function buildPageTemplate(template, currentConfig, choices, size, rotation, id) {
        var starter = buildThreeScreenTemplate(currentConfig, choices, size, rotation);
        var sourceId = { weather: 'home', data: 'home', trend: 'trend', system: 'system' }[template];
        var page = clone(starter.pages.find(function(item) { return item.id === sourceId; }) || {
            title: '自定义页面', layoutId: 'mixed-grid', layoutMode: 'template', rotation: rotation, canvas: clone(size), cards: []
        });
        if (template === 'weather') {
            page.title = '天气与时间';
            page.cards = [page.cards[0], page.cards.find(card => card.kind === 'weather') || Object.assign({ kind: 'weather', sourceRef: '' }, CARD_DEFAULTS.weather)];
        }
        if (template === 'motor') {
            page.title = CARD_LABELS.motor;
            page.layoutMode = 'canvas';
            page.cards = [Object.assign({ kind: 'motor', controlRef: '' }, CARD_DEFAULTS.motor)];
        }
        if (template === 'control' || template === 'execute') {
            page.title = template === 'execute' ? '快捷执行' : '已绑定控制';
            page.cards = (choices || []).filter(function(choice) { return isControlChoice(choice) && choice.type !== 'motor' && choice.available !== false && choice.allowPanelControl !== false && (template !== 'execute' || choice.type === 'action'); }).slice(0, 3).map(function(choice) {
                return Object.assign(clone(CARD_DEFAULTS.control), { kind: 'control', title: choiceLabel(choice), controlRef: choiceRef(choice), display: choice.type || 'action' });
            });
        }
        page.id = id;
        page.cards.forEach(function(card, index) { card.id = id + '-card-' + index; }); return page;
    }

    function rectsOverlap(left, right) {
        return left.x < right.x + right.w && left.x + left.w > right.x &&
            left.y < right.y + right.h && left.y + left.h > right.y;
    }

    function rotationDegrees(value) {
        var rotation = finiteNumber(value, 0);
        if (rotation >= 0 && rotation <= 3) rotation *= 90;
        return [0, 90, 180, 270].indexOf(rotation) >= 0 ? rotation : 0;
    }

    function rotatedSize(size, rotation) {
        rotation = rotationDegrees(rotation);
        return rotation === 90 || rotation === 270
            ? { width: size.height, height: size.width }
            : { width: size.width, height: size.height };
    }

    // Page/card coordinates always stay in the unrotated logical coordinate space.
    function rotateRect(rect, size, rotation) {
        rotation = rotationDegrees(rotation);
        var source = {
            x: finiteNumber(rect && rect.x, 0),
            y: finiteNumber(rect && rect.y, 0),
            w: finiteNumber(rect && rect.w, 0),
            h: finiteNumber(rect && rect.h, 0)
        };
        if (rotation === 90) {
            return { x: size.height - source.y - source.h, y: source.x, w: source.h, h: source.w };
        }
        if (rotation === 180) {
            return { x: size.width - source.x - source.w, y: size.height - source.y - source.h, w: source.w, h: source.h };
        }
        if (rotation === 270) {
            return { x: source.y, y: size.width - source.x - source.w, w: source.h, h: source.w };
        }
        return source;
    }

    function unrotateRect(rect, size, rotation) {
        rotation = rotationDegrees(rotation);
        return rotateRect(rect, rotatedSize(size, rotation), (360 - rotation) % 360);
    }


    function referenceSize(page, config, context) {
        var model = context._spEnsureModel();
        config = config || model.config;
        var pageWidth = finiteNumber(page && page.canvas && page.canvas.width, 0);
        var pageHeight = finiteNumber(page && page.canvas && page.canvas.height, 0);
        if (pageWidth > 0 && pageHeight > 0) {
            return { width: clamp(pageWidth, 128, 2048), height: clamp(pageHeight, 128, 2048) };
        }
        var selectedDisplay = model.displays.find(function(item) {
            return String(item.id || item.ref || '') === String(config.displayRef || '');
        });
        var params = selectedDisplay && (selectedDisplay.params || selectedDisplay.config || selectedDisplay);
        var width = finiteNumber(params && params.width, page && page.canvas && page.canvas.width || 480);
        var height = finiteNumber(params && params.height, page && page.canvas && page.canvas.height || 480);
        var rotation = finiteNumber(params && params.rotation, 0);
        if (rotation === 1 || rotation === 3 || rotation === 90 || rotation === 270) {
            var swap = width; width = height; height = swap;
        }
        return { width: clamp(width, 128, 2048), height: clamp(height, 128, 2048) };
    }

    function templateMetrics(page, config, context) {
        var size = context._spReferenceSize(page, config);
        var gap = Math.max(8, Math.round(size.width / 48));
        var edge = Math.max(6, Math.round(size.width / 60));
        var template = page.layoutId || 'mixed-grid';
        var cols = size.width >= 720 ? 3 : 2;
        var contentHeight = Math.max(64, size.height - DEVICE_FOOTER_HEIGHT);
        var rowHeight = Math.max(66, Math.round(contentHeight / 4.7));
        if (template === 'data-detail') { cols = 1; rowHeight = Math.max(58, Math.round(contentHeight / 6)); }
        if (template === 'tile-grid') { cols = size.width >= 640 ? 3 : 2; rowHeight = Math.max(72, Math.round(contentHeight / 4.2)); }
        if (template === 'info-home') { cols = 2; rowHeight = Math.max(72, Math.round(contentHeight / 4)); }
        return { width: size.width, height: size.height, contentHeight: contentHeight, gap: gap, edge: edge, cols: cols, rowHeight: rowHeight };
    }

    function layoutTemplatePage(page, config, context) {
        var metrics = templateMetrics(page, config, context);
        if (page.cards.length === 1 && page.cards[0].kind === 'motor') {
            page.cards[0].rect = { x: metrics.edge, y: metrics.edge, w: Math.max(1, metrics.width - metrics.edge * 2), h: Math.max(1, metrics.contentHeight - metrics.edge * 2) }; return;
        }
        if (page.layoutId === 'data-detail' && page.cards.length === 5 && page.cards.every(function(card) { return SYSTEM_ACTION_KINDS.includes(card.kind); })) {
            var detailGap = Math.min(metrics.gap, 8);
            var detailX = Math.max(detailGap, metrics.edge);
            var detailColumns = Math.floor((metrics.contentHeight - detailGap * 6) / 5) < 44 ? 2 : 1;
            var detailRows = Math.ceil(page.cards.length / detailColumns);
            var detailWidth = Math.max(1, Math.floor((metrics.width - detailX * 2 - detailGap * (detailColumns - 1)) / detailColumns));
            var detailHeights = Array(detailRows).fill(44);
            page.cards.forEach(function(card, index) {
                var row = Math.floor(index / detailColumns);
                detailHeights[row] = Math.max(detailHeights[row], minimumCardSize(card).h);
            });
            var detailExtra = Math.max(0, metrics.contentHeight - detailGap * (detailRows + 1) - detailHeights.reduce(function(sum, height) { return sum + height; }, 0));
            detailHeights = detailHeights.map(function(height, row) { return height + Math.floor(detailExtra / detailRows) + (row < detailExtra % detailRows ? 1 : 0); });
            page.cards.forEach(function(card, index) {
                var column = index % detailColumns;
                var row = Math.floor(index / detailColumns);
                card.rect = {
                    x: detailX + column * (detailWidth + detailGap),
                    y: detailGap * (row + 1) + detailHeights.slice(0, row).reduce(function(sum, height) { return sum + height; }, 0),
                    w: detailWidth, h: detailHeights[row]
                };
            });
            return;
        }
        var occupied = [];
        var placements = [];
        var hasMotor = page.cards.some(function(card) { return card.kind === 'motor'; });
        function canPlace(row, col, colSpan, rowSpan) {
            for (var y = row; y < row + rowSpan; y++) {
                for (var x = col; x < col + colSpan; x++) {
                    if (occupied[y] && occupied[y][x]) return false;
                }
            }
            return col + colSpan <= metrics.cols;
        }
        function place(row, col, colSpan, rowSpan) {
            for (var y = row; y < row + rowSpan; y++) {
                if (!occupied[y]) occupied[y] = [];
                for (var x = col; x < col + colSpan; x++) occupied[y][x] = true;
            }
        }
        page.cards.forEach(function(card, index) {
            var size = card.size && card.size !== 'custom' ? card.size : CARD_DEFAULTS[card.kind].size;
            var colSpan = size === 'small' ? 1 : Math.min(2, metrics.cols);
            var rowSpan = size === 'large' ? 2 : 1;
            // Keep controls beside a motor when possible. This leaves one
            // full-height motor slot instead of shrinking the motor below its
            // 320px minimum just because two wide controls came first.
            if (hasMotor && card.kind === 'control' && metrics.cols > 1 && size !== 'small') colSpan = 1;
            if (page.layoutId === 'data-detail') { colSpan = 1; rowSpan = 1; }
            if (page.layoutId === 'info-home' && index === 0) { colSpan = metrics.cols; rowSpan = 2; }
            if (card.kind === 'bar' && card.sourceRefs && card.sourceRefs.length) {
                rowSpan = Math.max(rowSpan, Math.ceil((36 + 40 * card.sourceRefs.length + metrics.gap) /
                    (metrics.rowHeight + metrics.gap)));
            }
            if (card.kind === 'control' && card.display === 'number' && metrics.rowHeight < 112) {
                rowSpan = Math.max(rowSpan, 2);
            }
            if (card.kind === 'motor') {
                colSpan = metrics.cols;
                rowSpan = Math.max(hasMotor && page.cards.length > 1 ? 5 : 1,
                    Math.ceil((320 + metrics.gap) / (metrics.rowHeight + metrics.gap)));
            }
            if (card.kind === 'line') { colSpan = metrics.cols; rowSpan = Math.max(2, rowSpan); }
            var row = 0;
            var col = 0;
            var found = false;
            while (!found && row < 100) {
                for (col = 0; col < metrics.cols; col++) {
                    if (canPlace(row, col, colSpan, rowSpan)) { found = true; break; }
                }
                if (!found) row++;
            }
            place(row, col, colSpan, rowSpan);
            placements.push({ card: card, row: row, col: col, colSpan: colSpan, rowSpan: rowSpan });
        });

        // The number of rows is data-dependent. Fit the completed grid into
        // the usable area before assigning pixels, so adding a card cannot
        // push later cards past the footer or make them overlap visually.
        var usedRows = placements.reduce(function(max, item) { return Math.max(max, item.row + item.rowSpan); }, 0);
        if (!usedRows) return;
        var layoutGap = metrics.gap;
        var layoutEdge = metrics.edge;
        var fittedRowHeight = Math.floor((metrics.contentHeight - layoutEdge * 2 - layoutGap * (usedRows - 1)) / usedRows);
        if (fittedRowHeight < 44) {
            if (usedRows > 1) {
                layoutGap = Math.max(2, Math.min(layoutGap,
                    Math.floor((metrics.contentHeight - layoutEdge * 2 - 44 * usedRows) / (usedRows - 1))));
            }
            layoutEdge = Math.max(2, Math.min(layoutEdge,
                Math.floor((metrics.contentHeight - 44 * usedRows - layoutGap * (usedRows - 1)) / 2)));
            fittedRowHeight = Math.floor((metrics.contentHeight - layoutEdge * 2 - layoutGap * (usedRows - 1)) / usedRows);
        }
        var rowHeights = Array(usedRows).fill(1);
        placements.forEach(function(item) {
            var required = Math.ceil((minimumCardSize(item.card).h - layoutGap * (item.rowSpan - 1)) / item.rowSpan);
            for (var row = item.row; row < item.row + item.rowSpan; row++) rowHeights[row] = Math.max(rowHeights[row], required);
        });
        var extra = Math.max(0, metrics.contentHeight - layoutEdge * 2 - layoutGap * (usedRows - 1) - rowHeights.reduce(function(sum, height) { return sum + height; }, 0));
        rowHeights = rowHeights.map(function(height, row) { return height + Math.floor(extra / usedRows) + (row < extra % usedRows ? 1 : 0); });
        var colWidth = (metrics.width - layoutEdge * 2 - layoutGap * (metrics.cols - 1)) / metrics.cols;
        placements.forEach(function(item) {
            item.card.rect = {
                x: Math.round(layoutEdge + item.col * (colWidth + layoutGap)),
                y: layoutEdge + layoutGap * item.row + rowHeights.slice(0, item.row).reduce(function(sum, height) { return sum + height; }, 0),
                w: Math.round(colWidth * item.colSpan + layoutGap * (item.colSpan - 1)),
                h: rowHeights.slice(item.row, item.row + item.rowSpan).reduce(function(sum, height) { return sum + height; }, 0) + layoutGap * (item.rowSpan - 1)
            };
        });
    }

    function templateRectIsUsable(rect, size, contentHeight) {
        return !!rect && [rect.x, rect.y, rect.w, rect.h].every(Number.isInteger) &&
            rect.x >= 0 && rect.y >= 0 && rect.w > 0 && rect.h > 0 &&
            rect.x + rect.w <= size.width && rect.y + rect.h <= contentHeight;
    }

    function templatePageNeedsLayout(page, config, context) {
        if (!page || page.layoutMode !== 'template') return false;
        var size = context._spReferenceSize(page, config);
        var contentHeight = Math.max(64, size.height - DEVICE_FOOTER_HEIGHT);
        for (var index = 0; index < page.cards.length; index++) {
            if (!templateRectIsUsable(page.cards[index].rect, size, contentHeight)) return true;
            var minimum = minimumCardSize(page.cards[index]);
            if (page.cards[index].rect.w < minimum.w || page.cards[index].rect.h < minimum.h) return true;
            for (var compare = index + 1; compare < page.cards.length; compare++) {
                if (!templateRectIsUsable(page.cards[compare].rect, size, contentHeight) ||
                    rectsOverlap(page.cards[index].rect, page.cards[compare].rect)) return true;
            }
        }
        return false;
    }

    function ensurePageRects(page, config, context) {
        if (!page) return;
        if (page.layoutMode === 'template' && templatePageNeedsLayout(page, config, context)) {
            context._spLayoutTemplatePage(page, config);
        }
    }

    function validateConfig(config, context) {
        var limits = context._spLimits();
        var model = context._spEnsureModel();
        var errors = [];
        var cardCount = 0;
        if (hasScreenStyle(config) && !model.capabilities?.palette) errors.push('设备未声明自定义配色能力，请升级配套固件');
        if (!model.capabilities?.pixelArt && config.pages.some(page => page.pixelArt || page.cards.some(card => card.pixelArt))) {
            errors.push('设备未声明点阵图片能力');
        }
        checkStyle(config.settings, false, errors);
        config.pages.forEach(page => {
            checkStyle(page, false, errors);
            page.cards.forEach(card => checkStyle(card, true, errors));
        });
        if (!Number.isInteger(config.settings.idleSleepSeconds) || config.settings.idleSleepSeconds < 0 || config.settings.idleSleepSeconds > 86400) errors.push('自动息屏时间须为 0 到 86400 秒');
        if (!Number.isInteger(config.settings.controlConfirmIdleSeconds) || config.settings.controlConfirmIdleSeconds < 15 || config.settings.controlConfirmIdleSeconds > 600) errors.push('操作确认间隔须为 15 到 600 秒');
        if (!Array.isArray(config.pages) || config.pages.length === 0) errors.push('至少保留一个页面');
        if (config.pages.length > limits.maxPages) errors.push('页面数量超过设备上限 ' + limits.maxPages);
        var pageIds = {};
        var cardIds = {};
/* jc-still:start */        var snapshotCount = 0;/* jc-still:end */
        if (config.displayRef && !model.displays.some(function(display) {
            return String(display.id || display.ref || '') === String(config.displayRef);
        })) errors.push('显示设备引用已不可用');
        (config.settings.bottomNavPageIds || []).forEach(function(id) {
            if (!validIdentifier(id) || !config.pages.some(function(page) { return page.id === id; })) errors.push('底栏页面引用无效：' + id);
        });
        config.pages.forEach((page) => {
            if (!validIdentifier(page.id)) errors.push('页面 ID 格式无效：' + page.id);
            if (pageIds[page.id]) errors.push('页面 ID 重复：' + page.id);
            pageIds[page.id] = true;
            cardCount += page.cards.length;
            if (page.cards.length > limits.maxCardsPerPage) errors.push('“' + page.title + '”组件数量超过上限 ' + limits.maxCardsPerPage);
            context._spEnsurePageRects(page, config);
            var size = context._spReferenceSize(page, config);
            page.cards.forEach((card, index) => {
                var label = '“' + page.title + ' / ' + (card.title || CARD_LABELS[card.kind]) + '”';
                var rect = card.rect || {};
                var interactive = ['control', 'motor', 'page-link'].concat(SYSTEM_ACTION_KINDS).indexOf(card.kind) >= 0;
                if (![rect.x, rect.y, rect.w, rect.h].every(Number.isInteger) || rect.x < 0 || rect.y < 0 || rect.w < 1 || rect.h < 1 ||
                    rect.x + rect.w > size.width || rect.y + rect.h > size.height || (interactive && (rect.w < 44 || rect.h < 44))) {
                    errors.push(label + '超出画布或尺寸过小');
                }
                if (!validIdentifier(card.id)) errors.push(label + '的组件 ID 格式无效');
                if (cardIds[card.id]) errors.push('组件 ID 重复：' + card.id);
                cardIds[card.id] = true;
                if (SOURCE_KINDS.indexOf(card.kind) >= 0 && card.kind !== 'weather' && !card.sourceRef) errors.push(label + '未选择来源');
                if (card.sourceRef && !model.choices.some(function(choice) { return choiceRef(choice) === card.sourceRef && !isControlChoice(choice); })) {
                    errors.push(label + '的数据来源已不可用');
                }
                if (['gauge', 'bar', 'line'].indexOf(card.kind) >= 0 && card.sourceRef) {
                    var dataChoice = model.choices.find(function(choice) { return choiceRef(choice) === card.sourceRef; });
                    if (dataChoice && !isNumericChoice(dataChoice)) errors.push(label + '需要数值来源');
                }
                if (Array.isArray(card.sourceRefs) && card.sourceRefs.length) {
                    if (card.kind !== 'bar' || card.sourceRefs.length > 4 ||
                        card.sourceRefs[0] !== card.sourceRef || new Set(card.sourceRefs).size !== card.sourceRefs.length) {
                        errors.push(label + '柱状图最多四项，首项为主来源，不可重复');
                    }
                    var seriesChoices = card.sourceRefs.map(function(ref) {
                        return model.choices.find(function(choice) { return choiceRef(choice) === ref; });
                    });
                    if (seriesChoices.some(function(choice) { return !isNumericChoice(choice); }) ||
                        seriesChoices.some(function(choice) { return String(choice && choice.unit || '') !== String(seriesChoices[0] && seriesChoices[0].unit || ''); })) {
                        errors.push(label + '的对比来源必须是同单位数值');
                    }
                    if (rect.w < 100 || rect.h < 36 + 40 * card.sourceRefs.length) {
                        errors.push(label + '至少 100 × ' + (36 + 40 * card.sourceRefs.length));
                    }
                }
                if (card.kind === 'motor') {
                    // A missing reference is an inert layout. Never silently drop a stale binding.
                    if (model.capabilities?.motorControls === false || card.controlRef && !model.choices.some(function(choice) {
                        return isMotorChoice(choice) && choiceRef(choice) === card.controlRef;
                    })) errors.push(label + '请选择可用的 Modbus 电机');
                    if (rect.w < 280 || rect.h < 320) errors.push(label + '至少 280 × 320');
                    ['motorSpeed', 'motorPulse', 'motorSpeedStep', 'motorPulseStep'].forEach(function(key) {
                        var value = card[key]; if (!Number.isInteger(value) || value < (key.endsWith('Step') ? 1 : 0) || value > 65535) errors.push(label + '电机参数无效');
                    });
                }
                if (['gauge', 'bar'].indexOf(card.kind) >= 0 && !(Number(card.max) > Number(card.min))) {
                    errors.push(label + '量程上限必须大于下限');
                }
                if (card.kind === 'control' && !card.controlRef) errors.push(label + '未选择控制项');
                if (card.kind === 'control' && card.controlRef && !model.choices.some(function(choice) {
                    return choiceRef(choice) === card.controlRef && isControlChoice(choice) &&
                        choice.available !== false && choice.allowPanelControl !== false;
                })) errors.push(label + '的控制项已不可用');
                if (card.kind === 'control' && card.display === 'number') {
                    var numericValues = [card.min, card.max, card.step, card.initialValue].map(Number);
                    var precision = Number(card.precision);
                    var scale = Math.pow(10, precision);
                    var aligned = function(value) {
                        return Number.isFinite(value * scale) &&
                            Math.abs(value * scale - Math.round(value * scale)) <= 1e-7 * Math.max(1, Math.abs(value * scale));
                    };
                    var positions = (numericValues[3] - numericValues[0]) / numericValues[2];
                    if (!numericValues.every(Number.isFinite) || !Number.isInteger(precision) || precision < 0 || precision > 6 ||
                        !(numericValues[1] > numericValues[0]) || !(numericValues[2] > 0) ||
                        numericValues[2] > numericValues[1] - numericValues[0] ||
                        numericValues[3] < numericValues[0] || numericValues[3] > numericValues[1] ||
                        !numericValues.every(aligned) || !Number.isFinite(positions) ||
                        Math.abs(positions - Math.round(positions)) > 1e-7 * Math.max(1, Math.abs(positions))) {
                        errors.push(label + '的数值范围、步长、初始值或小数位无效');
                    }
                    if (rect.w < 180 || rect.h < 112) errors.push(label + '至少 180 × 112');
                    var numericChoice = model.choices.find(function(choice) { return choiceRef(choice) === card.controlRef; });
                    if (numericChoice && String(numericChoice.type || '').toLowerCase() !== 'number') {
                        errors.push(label + '绑定的规则不是数值控制');
                    }
                }
                if (card.kind === 'page-link' && !pageIds[card.targetPageId] && !config.pages.some(function(item) { return item.id === card.targetPageId; })) errors.push(label + '未选择有效目标页');
                if (card.kind === 'brightness' && !(Number(card.actionValue) >= 0 && Number(card.actionValue) <= 100)) errors.push(label + '亮度范围 0–100');
/* jc-still:start */                if (card.kind === 'jc-snapshot') {
                    if (!context._spSystemActionSupport(card.kind)) errors.push('当前设备不支持本机拍照');
                    if (++snapshotCount > 1) errors.push('整个面板只允许一个本机拍照按钮');
                    if (rect.w < 288 || rect.h < 144) errors.push(label + '至少 288 × 144');
                    if (card.confirm) errors.push('本机拍照自带触屏确认');
                }
                if (card.kind === 'voice-chat' && !context._spSystemActionSupport(card.kind))
                    errors.push('当前设备不支持 AI 语音');/* jc-still:end */
                if (['brightness', 'volume'].includes(card.kind) && (rect.w < 180 || rect.h < 80)) errors.push(label + '至少 180 × 80');
                if (card.kind === 'restart' && config.settings.allowSystemRestart !== true) errors.push(label + '需要先开启重启许可');
                if (card.kind === 'restart' && card.confirm !== true) errors.push(label + '必须开启执行前二次确认');
                for (var compare = index + 1; compare < page.cards.length; compare++) {
                    if (rectsOverlap(rect, page.cards[compare].rect || {})) errors.push(label + '与“' + (page.cards[compare].title || CARD_LABELS[page.cards[compare].kind]) + '”重叠');
                }
            });
        });
        if (cardCount > limits.maxCards) errors.push('组件总数超过设备上限 ' + limits.maxCards);
        return { errors: Array.from(new Set(errors)), cardCount: cardCount };
    }

    function isNumericChoice(choice) {
        return !!choice && !isControlChoice(choice) && !isWeatherChoice(choice) &&
            String(choice.type || choice.valueType || '').toLowerCase() === 'number';
    }

    var colorKeys = ['background', 'card', 'text', 'accent'];
    function hasScreenStyle(config) {
        return !!config.settings.palette || config.pages.some(page => page.palette || page.pixelArt ||
            page.cards.some(card => card.palette || card.highAt !== undefined || card.pixelArt));
    }
    function validHex(value) {
        return typeof value === 'string' && /^#[0-9a-f]{6}$/i.test(value);
    }
    function checkStyle(item, component, errors) {
        if (item.pixelArt !== undefined && (typeof item.pixelArt !== 'string' || !/^[0-9A-F]{64}$/.test(item.pixelArt) ||
            (component && !['data','status','bar','gauge','line','weather','clock'].includes(item.kind)))) {
            errors.push('点阵图片格式或组件类型不支持');
        }
        var colors = item.palette;
        if (colors !== undefined && (!colors || typeof colors !== 'object' || Array.isArray(colors) ||
            Object.keys(colors).some(key => !colorKeys.includes(key) || !validHex(colors[key])))) {
            errors.push('颜色必须使用 #RRGGBB 格式');
        }
        if ((item.highAt !== undefined || item.highColor !== undefined) &&
            (!component || !['data','bar','gauge'].includes(item.kind) || item.sourceRefs?.length ||
                !Number.isFinite(item.highAt) || !Number.isFinite(Math.fround(item.highAt)) || !validHex(item.highColor))) {
            errors.push('请同时填写有效阈值和超限颜色');
        }
    }
    function parseColor(input) {
        if (validHex(input)) return input.toLowerCase();
        var parts = input.split(',').map(value => value.trim());
        if (parts.length !== 3 || parts.some(value => !/^\d{1,3}$/.test(value) || Number(value) > 255)) return null;
        return '#' + parts.map(value => Number(value).toString(16).padStart(2, '0')).join('');
    }
    var helpers = {
        hasScreenStyle,
        validHex,
        colorKeys,
        parseColor,
        checkStyle,
        SOURCE_KINDS,
        SYSTEM_ACTION_KINDS,
        CARD_LABELS,
        CARD_DEFAULTS,
        isSupportedCardInput,
        clone,
        finiteNumber,
        clamp,
        snap,
        normalizeBrightnessPercent,
        normalizeBottomNavPageIds,
        safeId,
        defaultConfig,
        normalizeConfig,
        sanitizeConfig,
        configEqual,
        mergeConfig,
        minimumCardSize,
        referenceSize,
        templateMetrics,
        layoutTemplatePage,
        templatePageNeedsLayout,
        ensurePageRects,
        validateConfig,
        isNumericChoice,
        choiceRef,
        choiceLabel,
        unwrapList,
        isControlChoice,
        isMotorChoice,
        isWeatherChoice,
        buildThreeScreenTemplate,
        buildPageTemplate,
        rectsOverlap,
        displayStateMeta,
        weatherIconMarkup,
        cardIconMarkup,
        rotationDegrees,
        rotatedSize,
        rotateRect,
        unrotateRect,
    };
    if (typeof AppState.registerModule === 'function') {
        AppState.registerModule('screen-panel-model', { _screenPanelModelHelpers: helpers });
    } else {
        AppState._screenPanelModelHelpers = helpers;
    }
    // Settings share the existing lazy model asset and its helpers.
    function screenElement(id) { return document.getElementById(id); }
    AppState._screenPanelSettingsMethods = {
        _spCurrentPage() {
            var model = this._spEnsureModel();
            return model.config.pages.find(page => page.id === model.selectedPageId) || model.config.pages[0];
        },

        _spCurrentCard() {
            var model = this._spEnsureModel();
            var page = this._spCurrentPage();
            return page && page.cards.find(card => card.id === model.selectedCardId) || null;
        },

        _spReferenceSize(page, config) {
            return helpers.referenceSize(page, config, this);
        },

        _spSetMessage(message, tone) {
            var element = screenElement('sp-page-message');
            if (!element) return;
            element.textContent = message || '';
            element.classList.toggle('fb-hidden', !message);
            element.classList.toggle('is-error', tone === 'error');
            element.classList.toggle('is-success', tone === 'success');
        },

        _spSetLayoutError(message) {
            var element = screenElement('sp-layout-error');
            if (!element) return;
            element.textContent = message || '';
            element.classList.toggle('fb-hidden', !message);
        },

        _spLineSvg(card) {
            var history = this._spEnsureModel().histories[card.sourceRef] || {};
            var points = Array.isArray(history.points) ? history.points.slice(-10) : [];
            var valid = function(point) { return point.value !== null && point.value !== '' && typeof point.value !== 'boolean' && Number.isFinite(Number(point.value)); };
            var values = points.filter(valid).map(function(point) { return Number(point.value); });
            if (!values.length) return '<div class="sp-card-meta">暂无历史记录</div>';
            var min = Math.min.apply(Math, values);
            var max = Math.max.apply(Math, values);
            if (min === max) { min -= 1; max += 1; }
            var sameBoot = function(a, b) {
                return a.bootId || b.bootId ? !!a.bootId && a.bootId === b.bootId : !a.restored && !b.restored;
            };
            var delta = function(a, b) {
                if (!valid(a) || !valid(b)) return 0;
                if (sameBoot(a, b) && b.uptimeMs > a.uptimeMs) return b.uptimeMs - a.uptimeMs;
                if (a.bootId && b.bootId && a.bootId !== b.bootId) return 0;
                if (a.epochMs && b.epochMs > a.epochMs) return b.epochMs - a.epochMs;
                return 0;
            };
            var intervals = points.slice(1).map(function(point, i) { return delta(points[i], point); }).filter(function(value) { return value > 0; }).sort(function(a, b) { return a - b; });
            var cadence = intervals[Math.floor((intervals.length - 1) / 2)] || 0;
            var epochAxis = points.every(function(point, i) { return point.epochMs && (!i || point.epochMs >= points[i - 1].epochMs); });
            var uptimeAxis = points.every(function(point, i) { return (point.bootId || !point.restored) && Number.isFinite(point.uptimeMs) && (!i || sameBoot(points[i - 1], point) && point.uptimeMs >= points[i - 1].uptimeMs); });
            var timeKey = uptimeAxis ? 'uptimeMs' : epochAxis ? 'epochMs' : '';
            var span = timeKey ? points[points.length - 1][timeKey] - points[0][timeKey] : 0;
            var coords = points.map(function(point, i) {
                var fraction = span > 0 ? (point[timeKey] - points[0][timeKey]) / span : points.length > 1 ? i / (points.length - 1) : .5;
                return (4 + fraction * 92).toFixed(1) + ',' + (92 - (Number(point.value) - min) * 78 / (max - min)).toFixed(1);
            });
            var drawing = points.map(function(point, i) {
                if (!valid(point)) return '';
                var xy = coords[i].split(','), elapsed = i ? delta(points[i - 1], point) : 0;
                return (elapsed && cadence && elapsed <= cadence * 3 ? '<polyline points="' + coords[i - 1] + ' ' + coords[i] + '"></polyline>' : '') +
                    '<circle cx="' + xy[0] + '" cy="' + xy[1] + '" r="2"></circle>';
            }).join('');
            return '<svg class="sp-line-chart" viewBox="0 0 100 100" preserveAspectRatio="none" aria-hidden="true">' +
                '<line x1="0" y1="92" x2="100" y2="92"></line><line x1="0" y1="53" x2="100" y2="53"></line>' +
                drawing + '</svg>';
        },

        _spBarSeriesContent(card, state) {
            var choices = this._spEnsureModel().choices;
            var sources = (card.sourceRefs || []).slice(0, 4);
            var units = sources.map(function(ref) {
                var series = (state.series || []).find(function(item) { return item.sourceRef === ref; }) || {};
                var choice = choices.find(function(item) { return choiceRef(item) === ref; });
                return String(series.unit !== undefined ? series.unit : choice && choice.unit || '');
            });
            return '<div class="sp-bar-series">' + sources.map((ref, index) => {
                var series = (state.series || []).find(function(item) { return item.sourceRef === ref; }) || {};
                var choice = choices.find(function(item) { return choiceRef(item) === ref; });
                var quality = String(series.quality || 'unknown').toLowerCase();
                var labels = { good: '正常', stale: '已过期', offline: '离线', error: '错误', unknown: '未知' };
                if (!labels[quality]) quality = 'unknown';
                var matchingUnit = units[index] === units[0];
                var value = series.value;
                var valid = matchingUnit && quality !== 'unknown' && value !== undefined && value !== null &&
                    typeof value !== 'boolean' && String(value).trim() !== '' && Number.isFinite(Number(value));
                var min = finiteNumber(card.min, 0), max = finiteNumber(card.max, 100);
                var percent = valid && max > min ? clamp((Number(value) - min) * 100 / (max - min), 0, 100) : 0;
                var status = matchingUnit ? labels[quality] : '单位不一致';
                if (matchingUnit && Number(series.updatedMs) > 0) status += ' · T+' + Math.floor((Number(series.updatedMs) >>> 0) / 1000) + 's';
                return '<div class="sp-bar-series-row" data-quality="' + (matchingUnit ? quality : 'error') + '">' +
                    '<div class="sp-bar-series-label"><span>' + escapeHtml(series.label || choice && choiceLabel(choice) || ref) + '</span><strong>' +
                    escapeHtml(valid ? this._spFormatValue(value, card.precision) + (units[index] ? ' ' + units[index] : '') : '--') + '</strong></div>' +
                    '<div class="sp-bar-track"><div class="sp-bar-fill" style="--sp-progress:' + percent.toFixed(1) + '%"></div></div>' +
                    '<div class="sp-card-meta">' + escapeHtml(status) + '</div></div>';
            }).join('') + '</div>';
        },
        _spCardContent(card, config) {
            var state = this._spCardState(card);
            var value = state.value !== undefined ? state.value : state.text;
            var unit = card.unit || state.unit || '';
            var title = escapeHtml(card.title || CARD_LABELS[card.kind] || '组件');
            var quality = String(state.quality || '').toLowerCase();
            var meta = ({ stale: '数据已过期', offline: '离线', error: '读取失败' })[quality] || '';
            var icon = card.kind === 'data' && card.sourceRef === 'system.wifiRssi' ? 'status' :
                card.kind === 'touch-beep' ? 'buzzer' : card.kind;
            var titleIcon = card.kind === 'weather' ? '' : cardIconMarkup(card.iconId, escapeHtml) ||
                (['brightness', 'volume', 'sleep-time', 'confirm-idle', 'buzzer', 'restart'].includes(card.kind) ? '' : this._spIcon(icon));
            var content = '<div class="sp-card-title">' + titleIcon + '<span>' + title + '</span></div>';
            if (card.kind === 'data') {
                content += '<div class="sp-card-value-row"><span class="sp-card-value">' + escapeHtml(this._spFormatValue(value, card.precision)) + '</span>' +
                    (unit ? '<span class="sp-card-unit">' + escapeHtml(unit) + '</span>' : '') + '</div>';
            } else if (card.kind === 'status') {
                var status = String(state.state !== undefined ? state.state : value !== undefined && value !== null ? value : 'unknown').toLowerCase();
                var dot = status === 'on' || status === 'true' || status === '1' ? 'is-on' :
                    (status === 'off' || status === 'false' || status === '0' ? 'is-off' : 'is-pending');
                var label = state.text;
                if (card.sourceRef === 'system.network') {
                    if (quality !== 'good') status = 'unknown';
                    label = ({ connected: '已连接', disconnected: '未连接', connecting: '连接中', ap_mode: '热点模式', failed: '连接失败' })[status];
                    dot = status === 'connected' ? 'is-on' : status === 'failed' || status === 'disconnected' ? 'is-off' : 'is-pending';
                }
                content += '<div class="sp-status-value"><span class="sp-status-dot ' + dot + '"></span><span class="sp-card-value">' +
                    escapeHtml(label || (dot === 'is-on' ? '开启' : dot === 'is-off' ? '关闭' : '未知')) + '</span></div>';
            } else if (card.kind === 'bar' && card.sourceRefs && card.sourceRefs.length) {
                content += this._spBarSeriesContent(card, state);
            } else if (card.kind === 'gauge' || card.kind === 'bar') {
                var numeric = Number(value);
                var min = finiteNumber(card.min, 0);
                var max = finiteNumber(card.max, 100);
                var percent = Number.isFinite(numeric) && max > min ? clamp((numeric - min) * 100 / (max - min), 0, 100) : 0;
                content += '<div class="sp-card-value-row"><span class="sp-card-value">' + escapeHtml(this._spFormatValue(value, card.precision)) + '</span>' +
                    (unit ? '<span class="sp-card-unit">' + escapeHtml(unit) + '</span>' : '') + '</div>' +
                    (card.kind === 'gauge' ? '<div class="sp-gauge-track">' +
                        (quality === 'good' && value != null && String(value).trim() && Number.isFinite(numeric) ?
                            '<div class="sp-gauge-fill" style="transform:rotate(' + (percent * .047 - 2.35).toFixed(4) + 'rad)"></div>' : '') +
                        '</div>' : '<div class="sp-bar-track"><div class="sp-bar-fill" style="--sp-progress:' + percent.toFixed(1) + '%"></div></div>') +
                    '<div class="sp-gauge-labels"><span>' + escapeHtml(String(min)) + '</span><span>' + escapeHtml(String(max)) + '</span></div>';
            } else if (card.kind === 'line') {
                content += this._spLineSvg(card) + '<div class="sp-card-meta">' +
                    (card.sourceRef === 'system.wifiRssi' ? '无线信号 · 临时采样，不写入历史' : '最近 10 条有效采样') + '</div>';
            } else if (card.kind === 'motor') {
                var motor = this._spEnsureModel().choices.find(function(choice) { return choiceRef(choice) === card.controlRef; });
                var precision = state.motorPrecision ?? motor?.precision ?? 0;
                content += this._spMotorPreview(card, state, precision);
            } else if (card.kind === 'control') {
                if (card.display === 'number') {
                    var numericValue = finiteNumber(card.initialValue, finiteNumber(card.min, 0));
                    content += '<div class="sp-number-control-preview" aria-label="数值控制预览">' +
                        '<button type="button" disabled aria-disabled="true">-</button>' +
                        '<span><strong>' + escapeHtml(this._spFormatValue(numericValue, card.precision)) + '</strong>' +
                        (card.unit ? '<small>' + escapeHtml(card.unit) + '</small>' : '') + '</span>' +
                        '<button type="button" disabled aria-disabled="true">+</button></div>' +
                        '<button class="sp-number-execute" type="button" disabled aria-disabled="true">执行</button>';
                } else {
                    var controlText = !card.controlRef ? '待配置操作' : state.pending ? '等待回读' : (state.text || (card.display === 'action' ? '执行一次' : state.state === true || state.state === 'on' ? '开启' : state.state === false || state.state === 'off' ? '关闭' : '状态未知'));
                    content += '<div class="sp-control-preview"><span class="sp-card-value">' + escapeHtml(controlText) +
                        '</span><button type="button" disabled aria-disabled="true">仅预览</button></div>';
                }
            } else if (card.kind === 'clock') {
                var clock = this._spEnsureModel().state.clock || {};
                var validClock = clock.valid === true && /^\d{2}:\d{2}$/.test(String(clock.time || '')) && /^\d{4}-\d{2}-\d{2}$/.test(String(clock.date || ''));
                content += '<div class="sp-card-value sp-clock-value">' + escapeHtml(validClock ? clock.time : '时间未同步') + '</div>' +
                    '<div class="sp-card-meta">' + escapeHtml(clock.quality === 'offline' ? '设备时间未更新' : validClock ? clock.date : '等待设备校时') + '</div>';
            } else if (card.kind === 'weather') {
                if (this._spEnsureModel().weather?.enabled === false) return content + '天气未开启';
                if (quality === 'stale') return content + meta;
                var condition = state.condition || state.conditionCode;
                var temperature = state.temperature ?? value;
                var weatherMeta = !card.sourceRef ? '请配置天气' : state.description || state.city || (temperature === undefined ? '暂无天气数据' : '');
                content += '<div class="sp-weather-main">' + weatherIconMarkup(card.iconId, condition, escapeHtml) +
                    '<div class="sp-weather-copy"><div class="sp-card-value">' + escapeHtml(state.text || this._spFormatValue(temperature, card.precision)) +
                    (unit ? ' ' + escapeHtml(unit) : '') + '</div><div class="sp-card-meta">' + escapeHtml(weatherMeta) + '</div></div></div>' +
                    '';
            } else if (card.kind === 'page-link') {
                var target = (config || this._spEnsureModel().config).pages.find(function(page) { return page.id === card.targetPageId; });
                content += '<div class="sp-page-link-preview"><button type="button" disabled aria-disabled="true">' + escapeHtml(target ? target.title : '目标页不可用') + '</button></div>';
            } else if (SYSTEM_ACTION_KINDS.indexOf(card.kind) >= 0) {
                content += this._spSystemPreview(card, (config || this._spEnsureModel().config).settings);
            }
            if (state.error) meta = state.error;
            if (meta) content += '<div class="sp-card-meta">' + escapeHtml(meta) + '</div>';
            return content;
        },


        _spMotorPreview(card, state, precision) {
            var values = [['速度', this._spFormatValue(card.motorSpeed / Math.pow(10, precision), precision), this._spFormatValue(state.motorSpeed / Math.pow(10, precision), precision)], ['脉冲', card.motorPulse, state.motorPulse]];
            var status = state.pending ? '指令处理中' : state.error ? '指令失败' : state.motorReadError ? '读取失败' :
                state.motorSoftLimitEnabled && !state.motorReferenceKnown ? '参考位置未确认' :
                state.motorCommandSuccess ? '指令已应答' : card.controlRef ? '仅预览' : '未绑定 · 通信协议 → Modbus 电机';
            return '<div class="sp-motor-preview"><small>' + escapeHtml(status) + '</small>' + values.map(function(item) {
                return '<div class="sp-motor-param"><span><small>' + item[0] + '</small><strong>' + escapeHtml(item[1]) + '</strong><small>读回 ' + escapeHtml(state.motorKnown ? item[2] : '--') + '</small></span><button disabled>−</button><button disabled>＋</button><button disabled>应用</button></div>';
            }).join('') + '<div class="sp-motor-actions"><button class="sp-motor-forward" disabled>正转</button><button class="sp-motor-stop" disabled>停止</button><button class="sp-motor-reverse" disabled>反转</button></div></div>';
        },
        _spSystemPreview(card, settings) {
            var kind = card.kind, value;
            if (kind === 'volume') return '<div class="sp-system-preview">' + (this._spSystemActionSupport(kind) ?
                '<output>1–100%</output><input type="range" min="1" max="100" disabled aria-label="临时音量示意">' : '不可用') + '</div>';
            if (kind === 'brightness') {
                value = finiteNumber(settings.brightnessPercent, 70);
                return '<div class="sp-system-preview"><output>' + (value ? value + '%' : '最低亮度') + '</output><input type="range" min="0" max="100" value="' + value + '" disabled aria-label="亮度预览"></div>';
            }
            if (kind === 'sleep-time' || kind === 'confirm-idle') {
                if (kind === 'sleep-time' && card.display === 'switch') {
                    var keepAwake = finiteNumber(settings.idleSleepSeconds, 120) === 0;
                    return '<div class="sp-system-preview"><button role="switch" aria-checked="' + keepAwake + '" disabled>' + (keepAwake ? '开启' : '关闭') + '</button></div>';
                }
                value = kind === 'sleep-time' ? finiteNumber(settings.idleSleepSeconds, 120) : finiteNumber(settings.controlConfirmIdleSeconds, 60);
                return '<div class="sp-system-preview sp-preset-preview"><button disabled aria-label="上一选项">−</button><output>' + (value ? value + ' 秒' : '永不') + '</output><button disabled aria-label="下一选项">＋</button></div>';
            }
            if (kind === 'touch-beep') return '<div class="sp-system-preview"><button role="switch" aria-checked="' + (settings.touchBeepEnabled !== false) + '" disabled>' + (settings.touchBeepEnabled !== false ? '开启' : '关闭') + '</button></div>';
/* voice-illustration:start */            if (kind === 'voice-chat') {
                // Layout illustration only. Never request audio or display a private reply in the editor.
                return '<div class="sp-voice-preview">' +
                    '<small>就绪示意</small>' +
                    '<svg viewBox="0 0 164 68" aria-hidden="true" stroke="currentColor" stroke-width="4" stroke-linecap="round">' +
                    [3,5,10,6,15,24,16,10,26,42,32,18,32,42,26,10,16,24,15,6,10,5,3].map((h,i) =>
                        '<path d="M' + (5 + i*7) + ' ' + (34 - h*.7) + 'v' + (h*1.4) + '" opacity="' + (1 - Math.abs(i-11)*.055) + '"/>').join('') +
                    '</svg><b>在触屏说话</b><span>松开上传，移出取消</span><strong><svg viewBox="0 0 24 32" aria-hidden="true" fill="none" stroke="currentColor" stroke-width="2">' +
                    '<rect x="7" y="1" width="10" height="18" rx="5" fill="currentColor"/><path d="M2 14a10 10 0 0 0 20 0M12 24v6M6 30h12"/></svg>按住说话</strong></div>';
            }/* voice-illustration:end */
            return '<div class="sp-system-preview"><button disabled>' + ({ sleep: '立即息屏', buzzer: '短响一次', 'local-audio': '仅在设备触屏操作', /* jc-still:start */'jc-snapshot': '仅在设备触屏拍照', 'voice-chat': '当前设备不支持 AI 语音', /* jc-still:end */restart: '重启设备' })[kind] + '</button></div>';
        },
        _spChoiceOptions(select, items, selected, placeholder) {
            if (!select) return;
            items = items.slice();
            if (selected && !items.some(function(item) { return choiceRef(item) === selected; })) items.push({ ref: selected, label: selected, available: false });
            select.innerHTML = '<option value="">' + escapeHtml(placeholder || '请选择') + '</option>' + items.filter(function(item) {
                return choiceRef(item);
            }).map(function(item) {
                return '<option value="' + escapeHtml(choiceRef(item)) + '"' + (item.available === false ? ' disabled' : '') + '>' +
                    escapeHtml(choiceLabel(item)) + (item.available === false ? '（不可用）' : '') + '</option>';
            }).join('');
            select.value = selected || '';
        },

    // @device-only
        _spRenderWeather() {
            var weather = this._spEnsureModel().weather || {};
            screenElement('sp-weather-provider').value = weather.provider || 'seniverse';
            screenElement('sp-weather-provider-field').classList.toggle('fb-hidden', !weather.provider);
            this._spWeatherProviderChanged();
            screenElement('sp-weather-enabled').checked = weather.enabled === true;
            screenElement('sp-weather-location').value = weather.location || 'beijing';
            screenElement('sp-weather-interval').value = weather.intervalSeconds || 1800;
            var key = screenElement('sp-weather-key');
            key.placeholder = weather.hasApiKey ? '已设置，留空保留' : '输入密钥';
            var migration = weather.migration || {};
            screenElement('sp-weather-migration').classList.toggle('fb-hidden', migration.required !== true);
            screenElement('sp-weather-legacy').innerHTML = '<option value="">请选择</option>' + (migration.candidates || []).filter(function(item) { return item.compatible; }).map(function(item) {
                return '<option value="' + escapeHtml(item.id) + '">' + escapeHtml(item.label || item.location || item.id) + '</option>';
            }).join('') + '<option value="new">重新配置天气</option>';
            this._spWeatherStatus(weather.status);
        },

        _spWeatherProviderChanged() {
            var free = screenElement('sp-weather-provider').value === 'open-meteo';
            screenElement('sp-weather-credentials').classList.toggle('fb-hidden', free);
            screenElement('sp-weather-credits').classList.toggle('fb-hidden', !free);
            screenElement('sp-weather-key').value = '';
            screenElement('sp-weather-clear-key').checked = false;
        },

        _spWeatherStatus(status) {
            status = status || {};
            var now = Date.now(), elapsed = status.seenAt ? now - status.seenAt : 0;
            ['manualRetryAfterMs', 'automaticRetryAfterMs'].forEach(function(key) { if (status[key] != null) status[key] = Math.max(0, Number(status[key]) - elapsed); });
            status.seenAt = now;
            var preview = status.preview || status.weather || {};
            var model = this._spEnsureModel(); model.weatherStatus = status;
            if (model.weather) model.weather.status = status;
            var message = !model.weather ? '天气配置暂不可用' : model.weatherDirty ? '请先保存天气配置' : !model.weather.enabled ? '天气已停用' : status.message || status.error ||
                (status.pending ? '正在更新天气' : status.stale ? '数据已过期' : preview.temperature !== undefined ?
                    [preview.city, preview.description, preview.temperature + '℃', preview.providerUpdatedAt].filter(Boolean).join(' · ') : '暂无天气数据');
            if (!status.blocked && status.automaticRetryAfterMs > 0) message += ' · 自动更新约 ' + Math.ceil(status.automaticRetryAfterMs / 1000) + ' 秒后';
            screenElement('sp-weather-status').textContent = message;
            var refresh = screenElement('sp-weather-refresh');
            if (refresh) refresh.disabled = !model.weather?.enabled || status.pending || status.manualRetryAfterMs > 0;
        },

        async _spRefreshWeather(auto) {
            var model = this._spEnsureModel(), weather = model.weather, loadId = model.loadId;
            if (!weather?.enabled || model.saving) return;
            if (model.weatherDirty) {
                if (!auto) this._spSetMessage('请先保存天气配置', 'error');
                return;
            }
            // Saving a city returns before the device fetch completes. The 8s tick
            // reads status only when due. A manual refresh supersedes a slow read.
            if (weather.read?.manual || auto && (weather.read || weather.status?.automaticRetryAfterMs > 0 || !screenElement('sp-weather-status')?.offsetWidth)) return;
            var read = weather.read = { manual: !auto };
            var active = () => read === weather.read && loadId === model.loadId && weather === model.weather &&
                !model.weatherDirty && this.currentPage === 'screen-panel' && document.visibilityState !== 'hidden';
            try {
                if (auto) {
                    var data = (await apiGetSilentFresh('/api/screen-panel/weather'))?.data;
                    if (active() && data?.revision === weather.revision && data?.status) this._spWeatherStatus(data.status);
                    return;
                }
                screenElement('sp-weather-refresh').disabled = true;
                for (var i = 0; i <= 15; i++) {
                    if (i) await new Promise(resolve => setTimeout(resolve, 1000));
                    if (!active()) return;
                    var response = i ? await apiGet('/api/screen-panel/weather/refresh', { id: model.weather.id })
                                     : await apiPost('/api/screen-panel/weather/refresh', { id: model.weather.id });
                    if (!active()) return;
                    if (!response?.success || !response.data) throw new Error(response?.error || '天气更新失败');
                    this._spWeatherStatus(response.data);
                    if (!(i ? response.data.pending : response.data.accepted)) return;
                }
                this._spSetMessage('请稍后重载配置', 'error');
            } catch (error) { if (!auto && active()) this._spSetMessage(error.data?.error || error.message, 'error'); }
            finally {
                if (!auto && active()) this._spWeatherStatus(model.weatherStatus);
                if (read === weather.read) weather.read = null;
            }
        },

        async _spSaveAll() {
            if (!this.guardDeveloperModeAction()) return false;
            var model = this._spEnsureModel();
            if (model.saving) return false;
            // Validate all resource groups before the first write; successful groups remain saved on retry.
            var weather = this._spWeatherPayload();
            // Legacy sources disappear from choices during migration. Only validate
            // those cards as unbound on a copy until the device accepts the choice.
            var migrate = model.weatherDirty && model.weather?.migration?.required;
            var draft = migrate ? clone(model.config) : model.config;
            var cards = draft.pages.flatMap(page => page.cards).filter(card => card.kind === 'weather' && (migrate || !card.sourceRef));
            if (migrate) cards.forEach(card => card.sourceRef = '');
            var validation = this._spValidateConfig(draft);
            var history = this._spHistoryPayload();
            if (model.weatherDirty) {
                if (!model.weather) validation.errors.push('天气配置尚未加载');
                if (weather.enabled && !weather.location) validation.errors.push('请填写城市');
                if (weather.enabled && weather.provider !== 'open-meteo' && !(weather.apiKey || model.weather?.hasApiKey || weather.legacySourceId && weather.legacySourceId !== 'new')) validation.errors.push('请填写心知密钥');
                if (migrate && !weather.legacySourceId) validation.errors.push('请选择天气来源');
            }
            var sources = Array.from(new Set(model.config.pages.flatMap(page => page.cards
                .filter(card => card.kind === 'line' && card.sourceRef !== 'system.wifiRssi')
                .map(card => card.sourceRef).filter(Boolean))));
            if (sources.length && !model.historyConfig) validation.errors.push('设备未提供最近记录设置');
            if (history && sources.length) {
                history.sourceAllowlist = history.enabled && !history.sourceAllowlist.length ? [] : Array.from(new Set(history.sourceAllowlist.concat(sources)));
                history.enabled = true;
            }
            if (history && history.sourceAllowlist.length > finiteNumber(model.historyConfig.maxSources, 16)) validation.errors.push('最近记录来源超过设备上限');
            if (validation.errors.length) { this._spSetMessage(validation.errors.join('；'), 'error'); return false; }
            var saved = [];
            var loadId = model.loadId;
            var active = () => loadId === model.loadId && (!this.currentPage || this.currentPage === 'screen-panel');
            model.saving = true;
            var form = screenElement('sp-config'); form.inert = true;
            try {
                if (model.weatherDirty) {
                    var response = await apiPostJson('/api/screen-panel/weather', weather);
                    if (!active()) return false;
                    if (!response?.success || !response.data) throw new Error(response?.error || '天气保存失败');
                    model.weather = response.data; model.weatherDirty = false; saved.push('天气'); this._spRenderWeather();
                    if (cards.length && model.weather.id) {
                        cards.forEach(card => card.sourceRef = 'weather.' + model.weather.id);
                        model.config = draft; model.dirty = true;
                    }
                    var choices = await this._spLoadAllChoices(typeof apiGetFresh === 'function' ? apiGetFresh : apiGet);
                    if (!active()) return false;
                    model.choices = choices.items || model.choices;
                }
                if (history && (history.enabled !== model.historyConfig.enabled || JSON.stringify(history.sourceAllowlist) !== JSON.stringify(model.historyConfig.sourceAllowlist || []))) {
                    var result = await apiPostJson('/api/periph-exec/history/config', history);
                    if (!active()) return false;
                    if (!result?.success || !result.data?.config) throw new Error(result?.message || '最近记录保存失败');
                    model.historyConfig = result.data.config; model.historyDraft = helpers.clone(model.historyConfig); model.historyDirty = false;
                    model.historyStatus = result.data.status || model.historyStatus; saved.push('最近记录');
                    this._spRenderHistorySettings();
                }
                if ((model.dirty || !model.persisted) && !await this._spSave()) {
                    var detail = screenElement('sp-page-message');
                    throw new Error(detail?.textContent || '布局未保存');
                }
                model.historyDirty = false;
                this._spRenderAll(); this._spSetMessage(model.application?.pendingRestart ? '已保存，重启后生效' : '已保存', 'success'); return true;
            } catch (error) {
                if (!active()) return false;
                this._spSetMessage((saved.length ? saved.join('、') + '已保存；' : '') + (error.status === 409 ? '配置冲突，已保留草稿，请重载核对' : error.data?.error || error.data?.message || error.message || '保存失败'), 'error'); return false;
            } finally { model.saving = false; form.inert = false; this._spRenderDirtyState(); }
        },

        _spWeatherPayload() {
            var model = this._spEnsureModel(), get = function(id) { return screenElement(id); };
            var payload = { expectedRevision: model.weather && model.weather.revision, enabled: get('sp-weather-enabled').checked,
                location: get('sp-weather-location').value.trim(), intervalSeconds: Number(get('sp-weather-interval').value),
                legacySourceId: get('sp-weather-legacy').value };
            if (model.weather?.provider) payload.provider = get('sp-weather-provider').value;
            if (payload.provider !== 'open-meteo') {
                payload.clearApiKey = get('sp-weather-clear-key').checked;
                if (payload.clearApiKey) payload.enabled = false;
                payload.apiKey = payload.clearApiKey ? '' : get('sp-weather-key').value;
            }
            return payload;
        },

    // @end-device
    };
})();
