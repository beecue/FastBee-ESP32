/**
 * Screen panel editor and read-only browser preview.
 * Physical controls are intentionally absent from this module.
 */
(function() {
    if (typeof AppState === 'undefined') return;

    var helpers = AppState._screenPanelModelHelpers;
    function screenElement(id) { return document.getElementById(id); }
    function layoutBytes(config, revision) {
        var text = JSON.stringify({ storageVersion: 1, touchUiMigration: 2, revision: (revision + 1) >>> 0 || 1, config });
        return typeof TextEncoder === 'function' ? new TextEncoder().encode(text).length :
            encodeURIComponent(text).replace(/%[0-9A-F]{2}/g, '_').length;
    }
    // @device-only
    var STORAGE_KEY = 'fastbee.screenPanel.draft.v2.' + (typeof location !== 'undefined' ? location.host : 'device');
    // @end-device
    var HISTORY_LIMIT = 20;
    var DEFAULT_LIMITS = { maxPages: 8, maxCards: 24, maxCardsPerPage: 12 };
    var SOURCE_KINDS = helpers.SOURCE_KINDS;
    var SYSTEM_ACTION_KINDS = helpers.SYSTEM_ACTION_KINDS;
    var CARD_LABELS = helpers.CARD_LABELS;
    var CARD_DEFAULTS = helpers.CARD_DEFAULTS;
    var isSupportedCardInput = helpers.isSupportedCardInput;
    var clone = helpers.clone;
    var finiteNumber = helpers.finiteNumber;
    var clamp = helpers.clamp;
    var safeId = helpers.safeId;
    var defaultConfig = helpers.defaultConfig;
    var normalizeConfig = helpers.normalizeConfig;
    var sanitizeConfig = helpers.sanitizeConfig;
    var unwrapList = helpers.unwrapList;
    var choiceRef = helpers.choiceRef;
    var choiceLabel = helpers.choiceLabel;
    function isDisplayPeripheral(item) {
        return Number(item && item.type) === 56 || String(item && item.type || '').toLowerCase() === 'display';
    }
    var isControlChoice = helpers.isControlChoice;
    var isWeatherChoice = helpers.isWeatherChoice;
    var displayStateMeta = helpers.displayStateMeta;
    var capabilityKey = { motor: 'motorControls', 'sleep-time': 'sleep', 'touch-beep': 'buzzer', 'confirm-idle': 'controlConfirmIdle', brightness: 'brightnessContinuous', restart: 'systemRestart' };
    var rotationDegrees = helpers.rotationDegrees;
    var rotatedSize = helpers.rotatedSize;
    var rotateRect = helpers.rotateRect;
    var methods = {
        _spModel: null,
        _screenPanelEventsBound: false,

        _spEnsureModel() {
            if (this._spModel) return this._spModel;
            this._spModel = {
                revision: 0,
                config: defaultConfig(),
                savedConfig: defaultConfig(),
                capabilities: {},
                application: {},
                state: { items: {} },
                choices: [],
                displays: [],
                histories: {},
                historyConfig: null,
                historyStatus: null,
                choiceCapabilities: {},
                selectedPageId: 'home',
                selectedCardId: '',
                undo: [],
                redo: [],
                dirty: false,
                draftTimer: null,
                stateTimer: null,
                pointer: null,
                orderPointer: null,
                loaded: false
            };
            return this._spModel;
        },

        _spLimits() {
            var model = this._spEnsureModel();
            var raw = model.capabilities && (model.capabilities.limits || model.capabilities);
            return {
                maxPages: finiteNumber(raw && (raw.maxPages || raw.pageLimit), DEFAULT_LIMITS.maxPages),
                maxCards: finiteNumber(raw && (raw.maxCards || raw.cardLimit), DEFAULT_LIMITS.maxCards),
                maxCardsPerPage: finiteNumber(raw && (raw.maxCardsPerPage || raw.pageCardLimit), DEFAULT_LIMITS.maxCardsPerPage)
            };
        },

    // @device-only
        _spPersistDraftSoon() {
            var model = this._spEnsureModel();
            if (model.draftTimer) clearTimeout(model.draftTimer);
            model.draftTimer = null;
            model.flushDraft = null;
            if (!model.deviceMac) return;
            var deviceMac = model.deviceMac, storageKey = STORAGE_KEY + '.' + deviceMac;
            model.flushDraft = function() {
                if (model.draftTimer) clearTimeout(model.draftTimer);
                model.draftTimer = null;
                model.flushDraft = null;
                if (model.deviceMac !== deviceMac) return;
                try {
                    if (!model.dirty && !model.historyDirty) {
                        localStorage.removeItem(storageKey);
                        return;
                    }
                    localStorage.setItem(storageKey, JSON.stringify({
                        deviceMac: deviceMac,
                        baseRevision: model.revision,
                        baseConfig: model.savedConfig ? sanitizeConfig(model.savedConfig, model.choices) : null,
                        historyRevision: model.historyConfig && model.historyConfig.revision,
                        historyDraft: model.historyDraft,
                        config: sanitizeConfig(model.config, model.choices),
                        selectedPageId: model.selectedPageId,
                        selectedCardId: model.selectedCardId,
                        updatedAt: Date.now()
                    }));
                } catch (_) { /* A full/disabled storage area must not block device saving. */ }
            };
            model.draftTimer = setTimeout(model.flushDraft, 160);
        },

        _spFlushDraft() {
            var model = this._spModel;
            if (model && model.flushDraft) model.flushDraft();
        },

        _spClearDraft() {
            var model = this._spEnsureModel();
            if (model.draftTimer) clearTimeout(model.draftTimer);
            model.draftTimer = null;
            model.flushDraft = null;
            if (model.deviceMac) try { localStorage.removeItem(STORAGE_KEY + '.' + model.deviceMac); } catch (_) { /* ignore */ }
        },

        _spRecoverDraft() {
            var model = this._spEnsureModel(), draft = model.recoverableDraft;
            if (!draft) return;
            model.config = draft.config; model.savedConfig = draft.baseConfig; model.revision = draft.baseRevision;
            model.configConflict = draft.conflict; model.selectedPageId = draft.selectedPageId; model.selectedCardId = '';
            if (draft.historyDraft && model.historyConfig && draft.historyRevision === model.historyConfig.revision) {
                model.historyDraft = draft.historyDraft; model.historyDirty = !helpers.configEqual(model.historyDraft, model.historyConfig);
            }
            this._spMarkDirty();
            if (draft.conflict) this._spConflictMessage();
        },

        _spRestoreDraft(serverConfig, revision) {
            var deviceMac = this._spEnsureModel().deviceMac;
            if (!deviceMac) return null;
            try {
                var raw = localStorage.getItem(STORAGE_KEY + '.' + deviceMac);
                if (!raw) return null;
                var draft = JSON.parse(raw);
                if (!draft || draft.deviceMac !== deviceMac || !draft.config) return null;
                var sameRevision = finiteNumber(draft.baseRevision, -1) === finiteNumber(revision, 0);
                if (!sameRevision && !draft.baseConfig) return null;
                var remote = sanitizeConfig(serverConfig), base = sameRevision ? remote : draft.baseConfig;
                var merged = helpers.mergeConfig(base, draft.config, remote);
                return {
                    config: normalizeConfig(merged.config),
                    baseConfig: normalizeConfig(merged.conflicts.length ? base : remote),
                    baseRevision: merged.conflicts.length ? draft.baseRevision : revision,
                    conflict: merged.conflicts.length ? { revision: revision, config: clone(serverConfig), paths: merged.conflicts } : null,
                    selectedPageId: draft.selectedPageId,
                    selectedCardId: draft.selectedCardId, historyRevision: draft.historyRevision, historyDraft: draft.historyDraft
                };
            } catch (_) {
                return null;
            }
        },

    // @end-device
        _spSnapshot(config) {
            var model = this._spEnsureModel();
            return { config: config || clone(model.config), page: model.selectedPageId, card: model.selectedCardId, mode: model.propertyMode };
        },

        _spPushUndo(config) {
            var model = this._spEnsureModel();
            model.undo.push(this._spSnapshot(config));
            if (model.undo.length > HISTORY_LIMIT) model.undo.shift();
            model.redo = [];
        },

        _spMarkDirty(options) {
            var model = this._spEnsureModel();
            model.config.settings.bottomNavPageIds = helpers.normalizeBottomNavPageIds(model.config.settings, model.config.pages);
            model.dirty = !helpers.configEqual(sanitizeConfig(model.config, model.choices), sanitizeConfig(model.savedConfig, model.choices));
            this._spPersistDraftSoon();
            this._spRenderDirtyState();
            if (!options || options.render !== false) this._spRenderAll();
        },

        _spMutate(callback, options) {
            this._spPushUndo();
            callback(this._spEnsureModel().config);
            this._spMarkDirty(options);
        },

        _spRenderDirtyState() {
            var model = this._spEnsureModel();
            var dirty = screenElement('sp-dirty-state');
            if (dirty) {
                dirty.textContent = (model.dirty || model.weatherDirty || model.historyDirty) ? '有未保存修改' :
                    model.persisted === false ? '默认布局' : '已保存';
                dirty.classList.toggle('is-dirty', model.dirty || model.weatherDirty || model.historyDirty);
            }
            var undo = screenElement('sp-undo');
            var redo = screenElement('sp-redo');
            if (undo) undo.disabled = model.undo.length === 0;
            if (redo) redo.disabled = model.redo.length === 0;
        },

        _spApplyStatus() {
            var model = this._spEnsureModel();
            var meta = displayStateMeta(model.application);
            var badge = screenElement('sp-runtime-badge');
            var summary = screenElement('sp-apply-summary');
            if (badge) {
                badge.className = 'status-badge ' + meta.className;
                badge.textContent = meta.pendingRestart && meta.text !== '待重启' ? meta.text + ' · 待重启' : meta.text;
            }
            if (summary) {
                summary.textContent = meta.reason || '';
                summary.classList.toggle('fb-hidden', !meta.reason);
            }
        },

        _spApplySurfaceTheme(surface, config, page) {
            if (!surface) return;
            var settings = (config || this._spEnsureModel().config).settings;
            surface.dataset.theme = page && page.themeId || settings.themeId || 'dark';
            this._spPaint(surface, settings, page);
            surface.dataset.background = page && page.background && page.background.presetId ||
                settings.background && settings.background.presetId || 'solid';
        },

        _spApplySurfaceSize(surface, page, config) {
            if (!surface || !page) return;
            var logical = this._spReferenceSize(page, config);
            var rotation = rotationDegrees(page.rotation);
            var output = rotatedSize(logical, rotation);
            surface.style.setProperty('--sp-aspect', output.width + ' / ' + output.height);
            surface.dataset.logicalWidth = String(logical.width);
            surface.dataset.logicalHeight = String(logical.height);
            surface.dataset.outputWidth = String(output.width);
            surface.dataset.outputHeight = String(output.height);
            surface.dataset.rotation = String(rotation);
            var canvasSize = screenElement('sp-canvas-size');
            if (canvasSize && surface.id === 'sp-editor-canvas') {
                surface.parentElement?.style.setProperty('--sp-ratio', String(output.width / output.height));
                canvasSize.textContent = '逻辑尺寸 ' + logical.width + ' × ' + logical.height +
                    (rotation ? (' · 输出 ' + output.width + ' × ' + output.height + ' · 旋转 ' + rotation + '°') : '');
            }
        },

        _spLayoutTemplatePage(page, config) {
            return helpers.layoutTemplatePage(page, config, this);
        },

        _spEnsurePageRects(page, config) {
            return helpers.ensurePageRects(page, config, this);
        },

        _spCardState(card) {
            var state = this._spEnsureModel().state || {};
            var items = state.items || {};
            var ref = card.controlRef || card.sourceRef || '';
            if (card.kind === 'bar' && card.sourceRefs && card.sourceRefs.length) {
                var match = (state.cards || []).find(function(item) {
                    return item.id === card.id && item.sourceRef === card.sourceRef &&
                        JSON.stringify((item.series || []).map(series => series.sourceRef)) === JSON.stringify(card.sourceRefs);
                });
                if (match) return match;
                return { series: card.sourceRefs.map(function(sourceRef) {
                    return Object.assign({}, items[sourceRef] || {}, { sourceRef: sourceRef });
                }) };
            }
            return items[ref] || {};
        },

        _spFormatValue(value, precision) {
            if (value === undefined || value === null || value === '') return '--';
            var number = Number(value);
            if (Number.isFinite(number)) return number.toFixed(clamp(finiteNumber(precision, 1), 0, 6));
            return String(value);
        },


        _spApplyCardRect(element, card, page, config, heightScale) {
            var logical = this._spReferenceSize(page, config);
            var output = rotatedSize(logical, page.rotation);
            var source = card.rect || { x: 0, y: 0, w: logical.width, h: logical.height };
            var rect = rotateRect(source, logical, page.rotation);
            element.style.left = (rect.x * 100 / output.width) + '%';
            heightScale = heightScale || 1;
            element.style.top = (rect.y * heightScale * 100 / output.height) + '%';
            element.style.width = (rect.w * 100 / output.width) + '%';
            element.style.height = (rect.h * heightScale * 100 / output.height) + '%';
            if (card.kind === 'voice-chat') {
                element.classList.toggle('is-voice-dialog', rect.w >= 180 && Math.round(rect.h * heightScale) >= 148);
            }
        },

        _spRenderSurface(surface, page, editing, config) {
            if (!surface || !page) return;
            var model = this._spEnsureModel();
            config = config || model.config;
            this._spEnsurePageRects(page, config);
            this._spApplySurfaceTheme(surface, config, page);
            this._spApplySurfaceSize(surface, page, config);
            surface.classList.toggle('is-canvas-mode', editing && page.layoutMode === 'canvas');
            surface.innerHTML = '';
            var footerRatio = Math.min(0.3, 72 / rotatedSize(this._spReferenceSize(page, config), page.rotation).height);
            this._spDrawArt(surface, page, footerRatio);
            {
                var footer = document.createElement('nav'); footer.className = 'sp-device-footer';
                footer.style.height = (footerRatio * 100) + '%';
                var ids = [config.settings.homePageId].concat(config.settings.bottomNavPageIds || []).concat(config.pages.map(item => item.id));
                var navPages = ids.filter(function(id, index) { return ids.indexOf(id) === index; }).map(function(id) { return config.pages.find(item => item.id === id); }).filter(Boolean);
                var more = config.pages.length > 5;
                navPages = navPages.slice(0, more ? 4 : 5);
                if (more) navPages.push({ id: '__more__', title: '更多' });
                footer.style.gridTemplateColumns = 'repeat(' + Math.max(1, navPages.length) + ', minmax(0, 1fr))';
                footer.innerHTML = navPages.map(item => {
                    var active = item.id === page.id;
                    return '<button type="button"' + (active ? ' class="is-active" aria-current="page"' : '') +
                        ' data-sp-editor-page="' + escapeHtml(item.id) + '">' + this._spPageIcon(item, config) +
                        '<span>' + escapeHtml(item.title) + '</span></button>';
                }).join('');
                surface.appendChild(footer);
            }
            if (page.cards.length === 0) {
                var empty = document.createElement('div');
                empty.className = 'sp-empty-surface';
                empty.innerHTML = '<strong>空页面</strong><span>' + (editing ? '从内容库添加组件' : '尚未配置显示内容') + '</span>';
                surface.appendChild(empty);
                return;
            }
            page.cards.forEach((card) => {
                var element = document.createElement('article');
                element.className = 'sp-panel-card' + (editing && this._spSelection().includes(card) ? ' is-selected' : '');
                element.dataset.cardId = card.id;
                element.dataset.kind = card.kind;
                if (card.iconId) element.dataset.iconId = card.iconId;
                element.innerHTML = this._spCardContent(card, config);
                this._spPaint(element, config.settings, page, card);
                this._spApplyCardRect(element, card, page, config, 1 - footerRatio);
                if (editing) {
                    element.setAttribute('tabindex', '0');
                    element.setAttribute('aria-label', (card.title || CARD_LABELS[card.kind]) + '，' + CARD_LABELS[card.kind]);
                    element.classList.toggle('is-locked', !!card.editorLocked);
                    if (page.layoutMode === 'canvas' && !card.editorLocked) {
                        var handle = document.createElement('button');
                        handle.type = 'button';
                        handle.className = 'sp-resize-handle';
                        handle.dataset.spResize = 'true';
                        handle.setAttribute('aria-label', '调整组件大小');
                        handle.title = '调整大小';
                        element.appendChild(handle);
                        ['n','s','w','e','nw','ne','sw'].forEach(function(direction) {
                            var grip = document.createElement('span');
                            grip.className = 'sp-grip';
                            grip.dataset.spResize = direction;
                            element.appendChild(grip);
                        });
                    }
                }
                surface.appendChild(element);
            });
        },

        _spRenderPageTabs() {
            var model = this._spEnsureModel();
            var container = screenElement('sp-page-tabs');
            if (!container || model.orderPointer) return;
            container.innerHTML = model.config.pages.map(page => {
                var active = page.id === model.selectedPageId;
                return '<button type="button" class="sp-page-tab' + (active ? ' is-active' : '') + '" data-page-id="' + escapeHtml(page.id) +
                    '" role="tab" aria-selected="' + active + '" title="拖动调整页面顺序"><span class="sp-sort-handle" aria-hidden="true">' +
                    this._spPageIcon(page, model.config) + '</span>' + escapeHtml(page.title) +
                    (page.id === model.config.settings.homePageId && page.title !== '首页' ? '<span class="sp-home-mark">首页</span>' : '') + '</button>';
            }).join('');
            var currentIndex = model.config.pages.findIndex(page => page.id === model.selectedPageId);
            var moveUp = screenElement('sp-page-up');
            var moveDown = screenElement('sp-page-down');
            if (moveUp) moveUp.disabled = currentIndex <= 0;
            if (moveDown) moveDown.disabled = currentIndex < 0 || currentIndex >= model.config.pages.length - 1;
        },

        _spRenderPreview() {
            var model = this._spEnsureModel();
            var page = this._spCurrentPage();
            if (!page || model.pointer || model.orderPointer) return;
            this._spRenderSurface(screenElement('sp-editor-canvas'), page, !model.preview);
            this._spLoadVisibleHistories(page);
        },

        _spRenderSettings() {
            var model = this._spEnsureModel();
            var settings = model.config.settings;
            var setValue = function(id, value) { var el = screenElement(id); if (el) el.value = value; };
            setValue('sp-theme-id', settings.themeId || 'dark');
            setValue('sp-background-id', settings.background && settings.background.presetId || 'solid');
            setValue('sp-brightness', finiteNumber(settings.brightnessPercent, 70));
            setValue('sp-confirm-idle', finiteNumber(settings.controlConfirmIdleSeconds, 60));
            var beep = screenElement('sp-touch-beep');
            if (beep) beep.checked = settings.touchBeepEnabled !== false;
            var nav = screenElement('sp-bottom-nav');
            if (nav) nav.innerHTML = model.config.pages.map(page => '<option value="' + escapeHtml(page.id) + '"' + ((settings.bottomNavPageIds || []).indexOf(page.id) >= 0 ? ' selected' : '') + '>' + escapeHtml(page.title) + '</option>').join('');
            var allowRestart = screenElement('sp-allow-restart');
            if (allowRestart) allowRestart.checked = settings.allowSystemRestart === true;
            this._spRenderSystemCapabilities();
            this._spChoiceOptions(screenElement('sp-display-ref'), model.displays.map(function(display) {
                var params = display.params || display.config || display;
                return { ref: String(display.id || display.ref || ''), label: choiceLabel(display) +
                    (params.width && params.height ? ' · ' + params.width + '×' + params.height : '') };
            }), model.config.displayRef, '未绑定屏幕');
            var page = this._spCurrentPage();
            var pageLimit = screenElement('sp-page-limit');
            if (pageLimit) pageLimit.textContent = model.config.pages.length + '/' + this._spLimits().maxPages + ' 页';
            setValue('sp-rotation', page.rotation || 0);
            setValue('sp-layout-template', page.layoutId || 'mixed-grid');
            document.querySelectorAll('[data-sp-layout-mode]').forEach(function(button) {
                button.classList.toggle('is-active', button.dataset.spLayoutMode === page.layoutMode);
            });
            this._spRenderHistorySettings();
        },

        _spSystemActionSupport(kind) {
            var capabilities = this._spEnsureModel().capabilities || {};
            if (kind === 'motor') return capabilities.motorControls !== false;
            if (/* jc-still:start */kind === 'jc-snapshot' || /* jc-still:end */kind === 'local-audio' || kind === 'voice-chat' || kind === 'volume') return Array.isArray(capabilities.systemActions) && capabilities.systemActions.includes(kind);
            if (kind === 'touch-beep' && typeof capabilities.touchBeep === 'boolean') return capabilities.touchBeep;
            var direct = capabilities[capabilityKey[kind] || kind];
            if (direct !== undefined) return direct !== false;
            var actions = capabilities.systemActions || capabilities.displayActions || {};
            if (kind === 'sleep-time') kind = 'sleep';
            if (kind === 'touch-beep') kind = 'buzzer';
            if (Array.isArray(actions)) return actions.indexOf(kind) >= 0;
            return Object.prototype.hasOwnProperty.call(actions, kind) ? actions[kind] !== false : null;
        },

        _spSystemActionReason(kind) {
            var model = this._spEnsureModel();
            var caps = model.capabilities || {};
            if (kind === 'voice-chat' || kind === 'local-audio') return '请检查触屏和音频功能配置';
            if (kind === 'touch-beep' && caps.disabledReasons?.touchBeep) return caps.disabledReasons.touchBeep;
            var reason = caps.disabledReasons?.[capabilityKey[kind] || kind];
            if (reason) return reason;
            if (caps.touchReady === false && caps.touchConfigured) return '触摸未就绪，正在重试';
            if (caps.touchWake === false && model.application.runtime?.running) return '请检查触摸配置';
            return CARD_LABELS[kind] + '不可用';
        },

        _spBrightness(value) {
            var output = screenElement('sp-brightness-output');
            if (output) output.textContent = this._spSystemActionSupport('brightness') === false ? this._spSystemActionReason('brightness') :
                (this._spEnsureModel().capabilities.brightnessSoftware === true ? '画面' : '') + (Number(value) ? value + '%' : '最低亮度');
        },

        _spRenderSystemCapabilities() {
            var model = this._spEnsureModel();
            screenElement('sp-generate-four-screen')?.classList.toggle('fb-hidden', !model.capabilities?.fourPageTemplate);
            var container = screenElement('sp-system-capabilities');
            var reasons = [];
            document.querySelectorAll('[data-sp-add]').forEach((button) => {
                var kind = button.dataset.spAdd;
                if (kind !== 'motor' && SYSTEM_ACTION_KINDS.indexOf(kind) < 0) return;
                var unavailable = this._spSystemActionSupport(kind) === false;
                button.disabled = unavailable;
                button.draggable = !unavailable;
/* jc-still:start */                if (kind === 'jc-snapshot') {
                    button.classList.toggle('fb-hidden', unavailable);
                    button.title = '在触屏确认拍照，照片仅在屏上显示 8 秒';
                    return;
                }/* jc-still:end */
                if (kind === 'volume') {
                    button.classList.toggle('fb-hidden', unavailable);
                    button.title = '触屏调节 1–100%，重启后恢复';
                    return;
                }
                button.title = unavailable ? this._spSystemActionReason(kind) : CARD_LABELS[kind];
                if (unavailable && reasons.indexOf(button.title) < 0) reasons.push(button.title);
                if (kind === 'voice-chat') {
                    var hint = screenElement('sp-voice-hint');
                    button.title = unavailable ? button.dataset.disabledHint : button.dataset.readyHint;
                    if (hint) hint.textContent = button.title;
                }
            });
            if (container) {
                container.textContent = reasons.join('；');
                container.classList.toggle('fb-hidden', !reasons.length);
            }
            [['sp-brightness', 'brightness'], ['sp-touch-beep', 'touch-beep']].forEach(([id, kind]) => {
                var input = screenElement(id);
                if (!input) return;
                input.disabled = this._spSystemActionSupport(kind) === false;
                input.title = input.disabled ? this._spSystemActionReason(kind) : '';
            });
            this._spBrightness(model.config.settings.brightnessPercent);
            var beepInfo = screenElement('sp-beep-capability');
            if (beepInfo) beepInfo.textContent = this._spSystemActionSupport('touch-beep') === false ? this._spSystemActionReason('touch-beep') : '触摸时播放短提示音';
            this._spRenderAutoSleep();
        },

        _spRenderHistorySettings() {
            var model = this._spEnsureModel();
            var enabledInput = screenElement('sp-history-enabled');
            var sourceSelect = screenElement('sp-history-sources');
            var status = screenElement('sp-history-status');
            if (!enabledInput || !sourceSelect || !status) return;
            var capability = model.choiceCapabilities && model.choiceCapabilities.history || {};
            var supported = capability.supported !== false && !!model.historyConfig;
            var config = model.historyDraft || model.historyConfig || { enabled: false, sourceAllowlist: [] };
            var allowlist = config.sourceAllowlist || [];
            var choices = [{ ref: '__all__', label: '全部已开启记录的数值来源' }].concat(model.choices.filter(function(choice) {
                return choiceRef(choice) !== 'system.wifiRssi' && helpers.isNumericChoice(choice);
            }));
            allowlist.forEach(function(ref) { if (!choices.some(item => choiceRef(item) === ref)) choices.push({ ref: ref, label: ref + '（不可用，保留）', preserve: true }); });
            sourceSelect.innerHTML = choices.map(function(choice) { var ref = choiceRef(choice); return '<option value="' + escapeHtml(ref) + '"' +
                (allowlist.indexOf(ref) >= 0 || ref === '__all__' && !allowlist.length ? ' selected' : '') + (choice.preserve ? ' disabled data-preserve="true"' : '') + '>' + escapeHtml(choiceLabel(choice)) + '</option>'; }).join('');

            enabledInput.checked = config.enabled === true;
            enabledInput.disabled = !supported || config.writesPaused === true;
            sourceSelect.disabled = !supported || config.writesPaused === true;
            var persistence = model.historyStatus || {};
            status.textContent = !supported ? '不支持最近记录' : config.writesPaused === true ? '历史写入已暂停' :
                (config.enabled ? (persistence.persisted === false ? '已启用，配置待持久化' : '已启用，每个来源最多 10 条') : '已停用');
        },

        _spHistoryPayload() {
            var model = this._spEnsureModel();
            if (!model.historyConfig) return null;
            var draft = model.historyDraft || model.historyConfig;
            return { expectedRevision: model.historyConfig.revision, enabled: draft.enabled === true,
                sourceAllowlist: (draft.sourceAllowlist || []).slice() };
        },

        _spChangeHistoryDraft() {
            var model = this._spEnsureModel();
            if (!model.historyConfig) return;
            var selected = Array.from(screenElement('sp-history-sources').options).filter(function(option) {
                return option.selected || option.dataset.preserve === 'true';
            }).map(option => option.value);
            model.historyDraft = Object.assign({}, model.historyConfig, { enabled: screenElement('sp-history-enabled').checked,
                sourceAllowlist: selected.indexOf('__all__') >= 0 ? [] : selected });
            model.historyDirty = JSON.stringify(model.historyDraft) !== JSON.stringify(model.historyConfig);
            this._spRenderDirtyState(); this._spPersistDraftSoon();
        },

        _spOpenProperties(mode) {
            var model = this._spEnsureModel();
            model.propertyMode = typeof mode === 'string' ? mode : mode === true ? 'global' : this._spCurrentCard() ? 'component' : 'page';
            model.globalProperties = model.propertyMode === 'global';
            this._spShowInspector(true);
            this._spRenderInspector();
        },

        _spRenderInspector() {
            var model = this._spEnsureModel();
            var card = this._spCurrentCard();
            var empty = screenElement('sp-inspector-empty');
            var form = screenElement('sp-inspector-form');
            if (!empty || !form) return;
            var mode = model.propertyMode || (model.globalProperties ? 'global' : card ? 'component' : 'page');
            this._spRenderColors(mode);
            var component = mode === 'component';
            var toggle = function(id, show) { var el = screenElement(id); if (el) el.classList.toggle('fb-hidden', !show); };
            toggle('sp-global-properties', mode === 'global');
            toggle('sp-component-inspector', component);
            this._spRenderGeometry(component && card);
            toggle('sp-weather-properties', mode === 'weather' || component && card && card.kind === 'weather');
            toggle('sp-history-properties', mode === 'history' || component && card && card.kind === 'line');
            toggle('sp-page-properties', mode === 'page');
            [['sp-properties-toggle', 'page'], ['sp-component-properties', 'component'], ['sp-global-settings', 'global']].forEach(function(pair) {
                var button = screenElement(pair[0]); if (button) { button.setAttribute('aria-pressed', String(mode === pair[1])); button.classList.toggle('is-active', mode === pair[1]); }
            });
            var page = this._spCurrentPage();
            screenElement('sp-page-theme').value = page.themeId || '';
            screenElement('sp-page-background').value = page.background && page.background.presetId || '';
            empty.classList.toggle('fb-hidden', !!card);
            form.classList.toggle('fb-hidden', !card);
            if (!card) return;
            var kind = screenElement('sp-inspector-kind');
            var title = screenElement('sp-card-title');
            if (kind) kind.textContent = CARD_LABELS[card.kind] || card.kind;
            if (title) title.value = card.title || '';

            var numericControl = card.kind === 'control' && card.display === 'number';
            toggle('sp-source-field', card.kind !== 'weather' && SOURCE_KINDS.indexOf(card.kind) >= 0);
            toggle('sp-bar-sources-field', card.kind === 'bar');
            toggle('sp-control-field', card.kind === 'control' || card.kind === 'motor');
            toggle('sp-page-link-field', card.kind === 'page-link');
            toggle('sp-motor-fields', card.kind === 'motor');
            toggle('sp-numeric-fields', ['data', 'gauge', 'bar', 'line'].indexOf(card.kind) >= 0 || numericControl);
            toggle('sp-card-step-field', numericControl); toggle('sp-card-initial-field', numericControl);
            ['sp-card-min', 'sp-card-max'].forEach(function(id) { screenElement(id).closest('label').classList.toggle('fb-hidden', !numericControl && ['gauge', 'bar'].indexOf(card.kind) < 0); });
            toggle('sp-confirm-field', /* jc-still:start */card.kind !== 'jc-snapshot' && /* jc-still:end */['control', 'motor'].concat(SYSTEM_ACTION_KINDS).indexOf(card.kind) >= 0);
            [['speed','motorSpeed'], ['pulse','motorPulse'], ['speed-step','motorSpeedStep'], ['pulse-step','motorPulseStep']].forEach(function(pair) {
                var field = screenElement('sp-motor-' + pair[0]); if (field) field.value = card[pair[1]] === undefined ? CARD_DEFAULTS.motor[pair[1]] : card[pair[1]];
            });
            var dataChoices = model.choices.filter(function(item) {
                if (['bar', 'gauge', 'line'].indexOf(card.kind) >= 0) return helpers.isNumericChoice(item);
                return !isControlChoice(item) && !isWeatherChoice(item) && String(item.kind || '').toLowerCase() !== 'system';
            });
            this._spChoiceOptions(screenElement('sp-card-source'), dataChoices, card.sourceRef, '请选择数据来源');
            for (var seriesIndex = 1; seriesIndex < 4; seriesIndex++) {
                this._spChoiceOptions(screenElement('sp-card-source-' + seriesIndex), dataChoices,
                    card.sourceRefs && card.sourceRefs[seriesIndex] || '', '不添加对比来源');
            }
            var motor = card.kind === 'motor';
            var controls = model.choices.filter(motor ? helpers.isMotorChoice : choice => isControlChoice(choice) && choice.type !== 'motor');
            this._spChoiceOptions(screenElement('sp-card-control'), controls, card.controlRef,
                motor ? (controls.length ? '选择电机' : '请先配置 Modbus 电机') : '请选择控制项');

            this._spChoiceOptions(screenElement('sp-card-target-page'), model.config.pages, card.targetPageId, '选择目标页');

            var display = screenElement('sp-card-display');
            if (display) {
                var displayOptions = card.kind === 'control' ? [['switch', '开关'], ['action', '执行一次'], ['number', '数值调节']] : [[card.display || CARD_DEFAULTS[card.kind].display, CARD_LABELS[card.kind]]];
                display.innerHTML = displayOptions.map(option => '<option value="' + option[0] + '">' + option[1] + '</option>').join('');
                display.value = card.display || '';
                display.disabled = card.kind === 'control' && model.choices.some(choice => choiceRef(choice) === card.controlRef);
            }
            var values = {
                'sp-card-unit': card.unit || '', 'sp-card-precision': finiteNumber(card.precision, 1),
                'sp-card-min': finiteNumber(card.min, 0), 'sp-card-max': finiteNumber(card.max, 100),
                'sp-card-step': finiteNumber(card.step, 1), 'sp-card-initial': finiteNumber(card.initialValue, card.min || 0),
                'sp-card-size': card.size || CARD_DEFAULTS[card.kind].size
            };
            this._spRenderCardSize(card);
            ['x', 'y', 'w', 'h'].forEach(function(key) { values['sp-card-' + key] = card.rect && card.rect[key]; });
            Object.keys(values).forEach(function(key) { var input = screenElement(key); if (input) input.value = values[key]; });
            var confirm = screenElement('sp-card-confirm');
            if (confirm) confirm.checked = card.confirm === true;
            toggle('sp-display-field', card.kind === 'control');
        },

        _spRenderAll() {
            var model = this._spEnsureModel();
            if (!screenElement('screen-panel-page')) return;
            if (!model.config.pages.some(page => page.id === model.selectedPageId)) model.selectedPageId = model.config.pages[0].id;
            var page = this._spCurrentPage();
            this._spEnsurePageRects(page);
            this._spRenderSettings();
            this._spRenderPageTabs();
            this._spMountInspector();
            this._spRenderCanvasTools();
            this._spRenderPreview();
            var title = screenElement('sp-editor-title'); if (title) title.textContent = page.title;
            this._spRenderDirtyState();
            this._spApplyStatus();
            var validation = this._spValidateConfig(model.config);
            var summary = screenElement('sp-validation-summary');
            if (summary) summary.textContent = validation.errors.length ? (validation.errors.length + ' 项需要处理') : (model.config.pages.length + ' 页 · ' + validation.cardCount + ' 个组件');
        },

        _spValidateConfig(config) {
            return helpers.validateConfig(config, this);
        },

        _spSetupEvents() {
            var root = screenElement('screen-panel-page');
            if (!root || this._screenPanelEventsRoot === root) return;
            this._screenPanelEventsRoot = root;
            root.querySelectorAll('[data-sp-add]').forEach(button =>
                button.insertAdjacentHTML('afterbegin', this._spIcon(button.dataset.spAdd)));

            this._spMountTools(root);
            root.addEventListener('click', (event) => {
                if (Date.now() < (this._spEnsureModel().suppressClickUntil || 0) && event.target.closest('.sp-page-tab, .sp-panel-card')) { event.preventDefault(); return; }
                if (!event.target.closest('.sp-more summary')) root.querySelector('.sp-more')?.removeAttribute('open');
                if (this._spCanvasClick(event)) return;
                var nav = event.target.closest('[data-sp-nav]');
                if (nav) { this._spNavigate(nav.dataset.spNav, nav.dataset.spTargetTab); return; }
                var pageTab = event.target.closest('.sp-page-tab[data-page-id]');
                if (pageTab) {
                    this._spEnsureModel().selectedPageId = pageTab.dataset.pageId;
                    this._spEnsureModel().selectedCardId = '';
                    this._spEnsureModel().propertyMode = 'page';
                    this._spRenderAll();
                    return;
                }
                var previewPage = event.target.closest('[data-sp-editor-page]');
                if (previewPage) {
                    var id = previewPage.dataset.spEditorPage;
                    if (id === '__more__') {
                        var surface = previewPage.closest('.sp-render-surface'), existing = surface.querySelector('.sp-nav-more');
                        if (existing) existing.remove(); else {
                            var menu = document.createElement('div'); menu.className = 'sp-nav-more';
                            menu.innerHTML = this._spEnsureModel().config.pages.map(function(page) {
                                return '<button type="button" data-sp-editor-page="' + escapeHtml(page.id) + '">' + escapeHtml(page.title) + '</button>';
                            }).join(''); surface.appendChild(menu);
                        }
                    } else { this._spEnsureModel().selectedPageId = id; this._spEnsureModel().selectedCardId = ''; this._spEnsureModel().propertyMode = 'page'; this._spRenderAll(); }
                    return;
                }
                var add = event.target.closest('[data-sp-add]');
                if (add) { this._spAddCard(add.dataset.spAdd); return; }
                var mode = event.target.closest('[data-sp-layout-mode]');
                if (mode) { this._spChangeLayoutMode(mode.dataset.spLayoutMode); return; }
                var cardElement = event.target.closest('#sp-editor-canvas .sp-panel-card[data-card-id]');
                if (cardElement && !event.target.closest('[data-sp-resize]')) {
                    if (this._spMultiGesture(event)) {
                        var selected = this._spSelection().map(item => item.id);
                        var key = cardElement.dataset.cardId;
                        this._spSelect(selected.includes(key) ? selected.filter(id => id !== key) : selected.concat(key));
                        this._spRenderAll();
                        return;
                    }
                    this._spEnsureModel().groupPage = null;
                    if (Date.now() < (this._spEnsureModel().suppressClickUntil || 0)) return;
                    this._spEnsureModel().selectedCardId = cardElement.dataset.cardId;
                    this._spEnsureModel().globalProperties = false;
                    this._spRenderAll(); this._spOpenProperties(false);
                    return;
                }
                switch (event.target.closest('button')?.id || event.target.id) {
                    case 'sp-refresh-btn': this.loadScreenPanelPage({ noCache: true, preserveDraft: true }); break;
                    case 'sp-preview-refresh-btn': this._spRefreshState(true); break;
                    case 'sp-generate-three-screen': this._spGenerateThreeScreenTemplate(); break;
                    case 'sp-generate-four-screen': this._spGenerateThreeScreenTemplate(true); break;
                    case 'sp-page-motor': this._spAddPage('motor'); break;
                    case 'sp-page-add': this._spAddPage(); break;
                    case 'sp-page-rename': this._spRenamePage(); break;
                    case 'sp-page-up': this._spMovePage(-1); break;
                    case 'sp-page-down': this._spMovePage(1); break;
                    case 'sp-page-home': this._spSetHomePage(); break;
                    case 'sp-page-delete': this._spDeletePage(); break;
                    case 'sp-apply-template': this._spApplyTemplate(); break;
                    case 'sp-undo': this._spUndo(); break;
                    case 'sp-redo': this._spRedo(); break;
                    case 'sp-copy': this._spCopy(); break;
                    case 'sp-paste': this._spPaste(); break;
                    case 'sp-multi': {
                        var state = this._spEnsureModel();
                        state.multi = !state.multi;
                        if (!state.multi) state.groupPage = null;
                        this._spRenderAll(); break;
                    }
                    case 'sp-card-delete': this._spDeleteCard(); break;
                    case 'sp-import-config': screenElement('sp-import-file')?.click(); break;
                    case 'sp-export-page': this._spExportConfig(true); break;
                    case 'sp-export-config': this._spExportConfig(); break;
                    case 'sp-reset-draft': this._spResetDraft(); break;
                    case 'sp-draft-restore': {
                        this._spRecoverDraft();
                        screenElement('sp-draft-recovery').classList.add('fb-hidden'); break;
                    }
                    case 'sp-draft-discard': this._spClearDraft(); screenElement('sp-draft-recovery').classList.add('fb-hidden'); break;
                    case 'sp-global-settings': this._spOpenProperties('global'); break;
                    case 'sp-properties-toggle': this._spOpenProperties('page'); break;
                    case 'sp-component-properties': this._spOpenProperties('component'); break;
                    case 'sp-history-settings': this._spOpenProperties('history'); break;
                    case 'sp-weather-settings': this._spOpenProperties('weather'); break;
                    case 'sp-properties-close': this._spShowInspector(false); screenElement('sp-properties-toggle').focus({ preventScroll: true }); break;
                    case 'sp-weather-save':
                    case 'sp-save-config': this._spSaveAll(); break;
                    case 'sp-weather-refresh': this._spRefreshWeather(); break;
                }
            });

            root.addEventListener('change', (event) => {
                if (this._spEditCoordinate(event)) return;
                if (event.target.id === 'sp-auto-sleep-enabled') { this._spSetAutoSleepEnabled(event.target.checked); return; }
                if (event.target.id === 'sp-idle-sleep' && Number(event.target.value) > 0 && this._spSystemActionSupport('sleep-time') === false) { this._spRenderAutoSleep(); return; }
                if (event.target.id.startsWith('sp-history-')) { this._spChangeHistoryDraft(); return; }
                if (event.target.id === 'sp-bottom-nav') {
                    this._spMutate(function(config) { config.settings.bottomNavPageIds = Array.from(event.target.selectedOptions).map(option => option.value).slice(0, 5); }); return;
                }
                if (event.target.id === 'sp-page-theme' || event.target.id === 'sp-page-background') {
                    this._spMutate(() => { var page = this._spCurrentPage(); if (event.target.id === 'sp-page-theme') { if (event.target.value) page.themeId = event.target.value; else delete page.themeId; }
                        else { if (event.target.value) page.background = { presetId: event.target.value }; else delete page.background; } }); return;
                }
                if (event.target.closest('#sp-inspector-form')) { this._spApplyInspector(true, event.target); if (event.target.tagName === 'SELECT') this._spRenderInspector(); return; }
                if (event.target.id.startsWith('sp-weather-')) {
                    if (event.target.id === 'sp-weather-provider') this._spWeatherProviderChanged();
                    if (event.target.id === 'sp-weather-clear-key' && event.target.checked) screenElement('sp-weather-enabled').checked = false;
                    if (event.target.id === 'sp-weather-enabled' && event.target.checked) screenElement('sp-weather-clear-key').checked = false;
                    this._spEnsureModel().weatherDirty = true;
                    this._spWeatherStatus(this._spEnsureModel().weatherStatus);
                    this._spRenderDirtyState(); return;
                }
                if (event.target.id === 'sp-rotation') {
                    var angle = Number(event.target.value);
                    if (!this._spEnsureModel().preview && [0,90,180,270].includes(angle)) this._spMutate(() => { this._spCurrentPage().rotation = angle; });
                    return;
                }
                if (event.target.id === 'sp-layout-template') {
                    if (this._spPageLocked()) { this._spRenderSettings(); return; }
                    this._spMutate(() => { var page = this._spCurrentPage(); page.layoutId = event.target.value; this._spLayoutTemplatePage(page); });
                    return;
                }
                var settingMap = {
                    'sp-display-ref': 'displayRef', 'sp-theme-id': 'themeId',
                    'sp-idle-sleep': 'idleSleepSeconds', 'sp-allow-restart': 'allowSystemRestart',
                    'sp-touch-beep': 'touchBeepEnabled', 'sp-confirm-idle': 'controlConfirmIdleSeconds'
                };
                if (event.target.id === 'sp-background-id') {
                    this._spMutate(function(config) { config.settings.background.presetId = event.target.value; });
                } else if (settingMap[event.target.id]) {
                    var key = settingMap[event.target.id];
                    var value = event.target.type === 'checkbox' ? event.target.checked : event.target.value;
                    if (key === 'idleSleepSeconds' || key === 'controlConfirmIdleSeconds') value = Number(value);
                    this._spMutate((config) => {
                        if (key === 'displayRef') {
                            config.displayRef = value || null;
                            var selectedDisplay = this._spEnsureModel().displays.find(function(display) {
                                return String(display.id || display.ref || '') === String(config.displayRef || '');
                            });
                            var params = selectedDisplay && (selectedDisplay.params || selectedDisplay.config || selectedDisplay);
                            if (params && Number(params.width) > 0 && Number(params.height) > 0) {
                                var rotation = Number(params.rotation) || 0;
                                var degrees = rotation >= 0 && rotation <= 3 ? rotation * 90 : rotation;
                                var width = Number(params.width);
                                var height = Number(params.height);
                                config.pages.forEach(function(page) {
                                    page.canvas = { width: width, height: height };
                                    page.rotation = [0, 90, 180, 270].indexOf(degrees) >= 0 ? degrees : 0;
                                });
                            }
                        }
                        else config.settings[key] = value;
                        if (key === 'displayRef') config.pages.forEach((page) => {
                            if (page.layoutMode === 'template') this._spLayoutTemplatePage(page);
                        });
                    });
                }
            });

            root.addEventListener('input', (event) => {
                if (this._spEditCoordinate(event)) return;
                if (event.target.id.startsWith('sp-weather-')) { this._spEnsureModel().weatherDirty = true; this._spRenderDirtyState(); }
                if (event.target.closest('#sp-inspector-form') && event.target.tagName === 'INPUT') this._spApplyInspector(true, event.target);
                if (event.target.id === 'sp-brightness') this._spBrightness(event.target.value);
            });
            root.addEventListener('focusin', (event) => {
                if (event.target.closest('#sp-inspector-form')) this._spEnsureModel().inspectorEdit = { element: event.target, saved: false };
            });
            var brightness = screenElement('sp-brightness');
            if (brightness) brightness.addEventListener('change', (event) => {
                var model = this._spEnsureModel(), value = finiteNumber(event.target.value, 70);
                if (model.preview || model.config.settings.brightnessPercent === value) return;
                this._spMutate(function(config) { config.settings.brightnessPercent = value; });
            });
            root.addEventListener('submit', (event) => {
                if (event.target.id === 'sp-inspector-form') {
                    event.preventDefault();
                    if (!this._spEnsureModel().preview) this._spApplyInspector();
                }
            });
            var importFile = screenElement('sp-import-file');
            if (importFile) importFile.addEventListener('change', (event) => {
                if (!this._spEnsureModel().preview) this._spImportConfig(event.target.files && event.target.files[0]);
            });
            root.addEventListener('dragstart', (event) => {
                var button = event.target.closest('[data-sp-add]');
                if (button && event.dataTransfer) { event.dataTransfer.setData('application/x-fastbee-component', button.dataset.spAdd); event.dataTransfer.effectAllowed = 'copy'; }
            });
            root.addEventListener('pointerdown', (event) => {
                if (this._spEnsureModel().preview || this._spEnsureModel().pointer) return;
                var pageTab = event.target.closest('.sp-page-tab[data-page-id]');
                if (pageTab) this._spOrderPointerDown(event, 'page', pageTab);
            });
            var canvas = screenElement('sp-editor-canvas');
            if (canvas) {
                canvas.addEventListener('dragover', function(event) {
                    if (Array.from(event.dataTransfer.types).indexOf('application/x-fastbee-component') >= 0) { event.preventDefault(); event.dataTransfer.dropEffect = 'copy'; }
                });
                canvas.addEventListener('drop', (event) => {
                    var kind = event.dataTransfer.getData('application/x-fastbee-component'); if (!kind) return;
                    event.preventDefault(); this._spDropComponent(kind, event.clientX, event.clientY);
                });
                canvas.addEventListener('pointerdown', (event) => {
                    if (this._spEnsureModel().preview || this._spEnsureModel().orderPointer || this._spEnsureModel().pointer) return;
                    var card = event.target.closest('.sp-panel-card[data-card-id]');
                    if (this._spMultiGesture(event) && (!card || !this._spSelection().some(item => item.id === card.dataset.cardId) ||
                        event.ctrlKey || event.shiftKey || event.metaKey)) {
                        if (!card && event.target === canvas) this._spMarquee(event, canvas);
                        return;
                    }
                    if (card && this._spCurrentPage().layoutMode === 'template') this._spOrderPointerDown(event, 'card', card);
                    else this._spPointerDown(event);
                });
                canvas.addEventListener('keydown', (event) => this._spCanvasKeydown(event));
            }
            root.addEventListener('keydown', (event) => {
                if (this._spEnsureModel().preview || this._spEnsureModel().pointer) {
                    if (event.key === 'Escape') this._spCancelInteraction();
                    return;
                }
                if (event.key === 'Escape' && this._spEnsureModel().orderPointer) { event.preventDefault(); this._spOrderPointerUp({ type: 'pointercancel' }); return; }
                if (event.key === 'Escape') { this._spShowInspector(false); root.querySelector('.sp-more')?.removeAttribute('open'); }
                if (event.target.matches('input, textarea, select, [contenteditable]') || this._spEnsureModel().orderPointer || event.defaultPrevented) return;
                if (event.key === 'Delete') { event.preventDefault(); this._spDeleteCard(); return; }
                if ((event.ctrlKey || event.metaKey) && ['c','v','y'].includes(event.key.toLowerCase())) {
                    event.preventDefault();
                    if (event.key.toLowerCase() === 'c') this._spCopy();
                    else if (event.key.toLowerCase() === 'v') this._spPaste();
                    else this._spRedo();
                    return;
                }
                if ((event.ctrlKey || event.metaKey) && event.key.toLowerCase() === 'z') {
                    event.preventDefault();
                    if (event.shiftKey) this._spRedo(); else this._spUndo();
                }
            });
        },

        _spNavigate(target, targetTab) {
            var pageMap = { features: 'features', peripheral: 'peripheral', 'periph-exec': 'periph-exec', protocol: 'protocol' };
            var page = pageMap[target];
            if (!page) return;
            this._spPersistDraftSoon();
            Promise.resolve(this.changePage(page)).then(() => {
                if (targetTab && page === 'protocol') this.showConfigTab('protocol-page', targetTab);
            });
        },

        _spSupportedTemplate(page) {
            page.cards = page.cards.filter((card) => SYSTEM_ACTION_KINDS.indexOf(card.kind) < 0 || this._spSystemActionSupport(card.kind) !== false);
            return page;
        },

        async _spGenerateThreeScreenTemplate(four = false) {
            var model = this._spEnsureModel(), baseline = model.config, loadId = model.loadId;
            var limits = this._spLimits(), current = this._spCurrentPage(), config;
            if (limits.maxPages < 4 || limits.maxCards < 5) return this._spSetMessage('资源不足，请单独添加页面', 'error');
    // @device-only
            if (four) {
                if (!model.capabilities.fourPageTemplate || model.saving) return;
                try {
                    var response = await apiGet('/api/screen-panel/config', { preset: 1 });
                    if (!response?.success || response.data?.config?.pages?.length !== 4) throw new Error();
                    config = normalizeConfig(response.data.config);
                } catch (_) {
                    if (loadId === model.loadId) this._spSetMessage('读取四页模板失败', 'error');
                    return;
                }
                config.displayRef = baseline.displayRef;
                config.settings = Object.assign({}, baseline.settings, { homePageId: config.settings.homePageId, bottomNavPageIds: config.settings.bottomNavPageIds });
                var source = baseline.pages.flatMap(page => page.cards).find(card => card.kind === 'weather' && card.sourceRef);
                config.pages.forEach(page => {
                    page.rotation = current.rotation;
                    // Loading a preset must not grant a previously disabled maintenance permission.
                    if (config.settings.allowSystemRestart !== true) {
                        page.cards = page.cards.filter(card => card.kind !== 'restart');
                    }
                    page.cards.forEach(card => {
                        if (card.kind === 'weather' && source) card.sourceRef = source.sourceRef;
                        if (card.kind === 'motor') { card.controlRef = ''; card.bindingFingerprint = ''; card.confirm = true; }
                    });
                });
            } else {
    // @end-device
                config = helpers.buildThreeScreenTemplate(baseline, model.choices, this._spReferenceSize(current), current.rotation || 0);
                config.pages.forEach(page => this._spLayoutTemplatePage(this._spSupportedTemplate(page), config));
    // @device-only
            }
    // @end-device
            var active = () => loadId === model.loadId && baseline === model.config && !model.saving && this.currentPage === 'screen-panel';
            if (!active()) return;
            if ((four || baseline.pages.length > 1 || baseline.pages[0].cards.length) && !await FBConfirm({
                message: config.pages.map(page => page.title).join(' · ') + '\n替换当前布局草稿，可撤销。电机需重新绑定。保存后生效。',
                confirmText: '生成草稿'
            })) return;
            if (!active()) return;
            this._spPushUndo();
            model.config = config;
            model.selectedPageId = config.settings.homePageId;
            model.selectedCardId = '';
            model.propertyMode = 'page';
            this._spMarkDirty();
            this._spSetMessage('起始界面已生成', 'success');
        },

        async _spAddPage(template = screenElement('sp-page-preset')?.value || 'blank') {
            var model = this._spEnsureModel();
            var limits = this._spLimits();
            if (model.config.pages.length >= limits.maxPages) { this._spSetMessage('页面数量已达上限', 'error'); return; }
            var motor = template === 'motor';
            if (motor && !this._spSystemActionSupport(template)) return this._spSetMessage(this._spSystemActionReason(template), 'error');
            var id = safeId('page');
            var currentPage = this._spCurrentPage();
            var newPage = helpers.buildPageTemplate(template, model.config, model.choices,
                this._spReferenceSize(currentPage), currentPage.rotation || 0, id);
            this._spSupportedTemplate(newPage);
            var existingCards = model.config.pages.reduce(function(total, page) { return total + page.cards.length; }, 0);
            if (newPage.cards.length > limits.maxCardsPerPage || existingCards + newPage.cards.length > limits.maxCards) {
                this._spSetMessage('组件超限，请添加空白页', 'error');
                return;
            }
            var baseline = model.config;
            var title = await FBConfirm({ input: { label: '页面名称', value: newPage.title } });
            if (title === null || model.config !== baseline || currentPage !== this._spCurrentPage()) return;
            newPage.title = title.trim().slice(0, 64) || newPage.title;
            this._spLayoutTemplatePage(newPage, model.config);
            this._spMutate(function(config) {
                config.pages.push(newPage);
                model.selectedPageId = id;
                model.selectedCardId = motor ? newPage.cards[0].id : '';
            });
            if (motor) this._spOpenProperties(false);
        },

        async _spRenamePage() {
            var page = this._spCurrentPage();
            var title = await FBConfirm({ input: { label: '页面名称', value: page.title } });
            if (title === null) return;
            title = title.trim().slice(0, 64);
            if (!title || title === page.title) return;
            this._spMutate(function() { page.title = title; });
        },

        _spOrderPointerDown(event, kind, element) {
            var model = this._spEnsureModel();
            if (event.button !== 0 || event.isPrimary === false || model.pointer || model.orderPointer || !model.loaded) return;
            if (kind === 'page' && event.pointerType === 'touch' && !event.target.closest('.sp-sort-handle')) return;
            event.preventDefault();
            var pointer = model.orderPointer = { kind: kind, pointerId: event.pointerId,
                sourceId: kind === 'page' ? element.dataset.pageId : element.dataset.cardId,
                pageId: model.selectedPageId, config: model.config,
                startX: event.clientX, startY: event.clientY, moved: false, targetId: '', element: element };
            pointer.cleanup = helpers._spTrackPointer(
                e => this._spOrderPointerMove(e), e => this._spOrderPointerUp(e),
                () => this._spOrderPointerUp({ type: 'pointercancel' }));
        },

        _spOrderPointerMove(event) {
            var pointer = this._spEnsureModel().orderPointer;
            if (!pointer || event.pointerId !== pointer.pointerId) return;
            if (!pointer.moved && Math.hypot(event.clientX - pointer.startX, event.clientY - pointer.startY) < 6) return;
            pointer.moved = true;
            pointer.element.classList.add('is-sorting');
            var container = screenElement(pointer.kind === 'page' ? 'sp-page-tabs' : 'sp-editor-canvas');
            var hit = document.elementFromPoint(event.clientX, event.clientY);
            var target = hit && hit.closest(pointer.kind === 'page' ? '.sp-page-tab[data-page-id]' : '.sp-panel-card[data-card-id]');
            pointer.targetId = target && container?.contains(target) ? (pointer.kind === 'page' ? target.dataset.pageId : target.dataset.cardId) : '';
            if (pointer.targetId === pointer.sourceId) pointer.targetId = '';
            container?.querySelectorAll('.is-sort-target').forEach(function(item) { item.classList.remove('is-sort-target'); });
            if (pointer.targetId) target.classList.add('is-sort-target');
        },

        _spOrderPointerUp(event) {
            var model = this._spEnsureModel(), pointer = model.orderPointer;
            if (!pointer || (event.pointerId !== undefined && event.pointerId !== pointer.pointerId)) return;
            if (event.type === 'pointerup') this._spOrderPointerMove(event);
            pointer.cleanup(); model.orderPointer = null;
            pointer.element.classList.remove('is-sorting');
            screenElement('screen-panel-page')?.querySelectorAll('.is-sort-target').forEach(function(item) { item.classList.remove('is-sort-target'); });
            if (!pointer.moved) return;
            model.suppressClickUntil = Date.now() + 250;
            if (event.type === 'pointerup' && pointer.config === model.config && pointer.pageId === model.selectedPageId && pointer.targetId) {
                this._spReorderItem(pointer.kind, pointer.sourceId, pointer.targetId);
            }
        },

        async _spDeletePage() {
            var model = this._spEnsureModel();
            var page = this._spCurrentPage();
            if (model.config.pages.length <= 1) {
                this._spSetMessage('至少保留一个页面', 'error');
                return;
            }
            if (!await FBConfirm({ message: '删除“' + page.title + '”及其组件？', danger: true })) return;
            this._spMutate(function(config) {
                config.pages = config.pages.filter(item => item.id !== page.id);
                config.pages.forEach(function(item) {
                    item.cards.forEach(function(card) { if (card.targetPageId === page.id) card.targetPageId = ''; });
                });
                if (config.settings.homePageId === page.id) config.settings.homePageId = config.pages[0].id;
                model.selectedPageId = config.pages[0].id;
                model.selectedCardId = '';
            });
        },

        _spAddCard(kind, dropped) {
            var executeOnce = kind === 'execute';
            if (executeOnce) kind = 'control';
            var model = this._spEnsureModel();
            var page = this._spCurrentPage();
            var limits = this._spLimits();
            var total = model.config.pages.reduce(function(sum, item) { return sum + item.cards.length; }, 0);
            if (total >= limits.maxCards || page.cards.length >= limits.maxCardsPerPage) {
                this._spSetMessage('组件超限，请添加空白页', 'error');
                return;
            }
            if (!Object.prototype.hasOwnProperty.call(CARD_DEFAULTS, kind)) return;
            if (kind === 'restart' && model.config.settings.allowSystemRestart !== true) {
                this._spOpenProperties('global');
                this._spSetMessage('请先在全局属性中开启“允许从屏幕重启设备”', 'error');
                return;
            }
            var systemSupport = kind === 'motor' || SYSTEM_ACTION_KINDS.indexOf(kind) >= 0 ? this._spSystemActionSupport(kind) : null;
            if (systemSupport === false) {
                this._spSetMessage(this._spSystemActionReason(kind), 'error');
                return;
            }
            var historyRequired = kind === 'line' && (!model.historyConfig || model.historyConfig.enabled !== true);
            var card = Object.assign({
                id: safeId('card'), kind: kind, sourceRef: '', controlRef: '', targetPageId: '',
                unit: '', precision: 1, min: 0, max: 100, step: 1, initialValue: 0,
                confirm: false
            }, clone(CARD_DEFAULTS[kind]));
            if (kind === 'weather') {
                var source = model.choices.find(isWeatherChoice); card.sourceRef = source ? choiceRef(source) : '';
            }
            if (executeOnce) { card.title = '执行一次'; card.display = 'action'; }
            if (kind === 'brightness') card.actionValue = clamp(Math.round(finiteNumber(model.config.settings.brightnessPercent, 70)), 0, 100);
            if (kind === 'page-link') card.targetPageId = model.config.pages.find(item => item.id !== page.id)?.id || page.id;
            // A voice card starts in canvas mode so adding it never reflows existing widgets.
            var voice = kind === 'voice-chat';
            if (voice || page.layoutMode === 'canvas' || dropped) {
                if (!this._spPlaceCard(page, card, dropped)) {
                    this._spSetLayoutError('空间不足，请换位置或缩小组件');
                    return;
                }
            }
            this._spSetLayoutError('');
            this._spMutate(() => {
                if (voice || dropped) page.layoutMode = 'canvas';
                page.cards.push(card);
                if (page.layoutMode === 'template') this._spLayoutTemplatePage(page);
                model.selectedCardId = card.id; model.globalProperties = false; model.propertyMode = 'component';
            });
            this._spOpenProperties(false);
            this._spSetMessage(voice ? '保存后在触屏按住说话' : historyRequired ?
                '保存时启用记录，无线信号仅临时显示' : '已添加“' + card.title + '”', historyRequired ? 'error' : 'success');
        },

        _spDeleteCard() {
            var model = this._spEnsureModel();
            var page = this._spCurrentPage();
            var card = this._spCurrentCard();
            var selection = this._spSelection();
            if (!card || selection.some(item => item.editorLocked)) return;
            this._spMutate(() => {
                page.cards = page.cards.filter(item => !selection.includes(item));
                if (page.layoutMode === 'template') this._spLayoutTemplatePage(page);
                model.selectedCardId = '';
            });
        },

        _spMinimumSize(card) {
            return helpers.minimumCardSize(card);
        },

        _spRenderCardSize(card) {
            var select = screenElement('sp-card-size');
            if (!select) return;
            select.innerHTML = '<option value="small">小</option><option value="wide">宽</option><option value="large">大</option>' +
                '<option value="custom" disabled>自定义' + (card.rect ? '（' + Number(card.rect.w) + ' × ' + Number(card.rect.h) + '）' : '') + '</option>';
            select.value = card.size || CARD_DEFAULTS[card.kind].size;
        },

        _spApplyInspector(live, input) {
            var card = this._spCurrentCard();
            var page = this._spCurrentPage();
            if (!card) return;
            if (input && input.type === 'number' && (input.value === '' || !input.validity.valid)) return;
            var model = this._spEnsureModel(), before = clone(model.config), oldSize = card.size;
            var get = id => screenElement(id);
            var barRefs = [];
            if (card.kind === 'bar') {
                barRefs = [get('sp-card-source')?.value || '', get('sp-card-source-1')?.value || '',
                    get('sp-card-source-2')?.value || '', get('sp-card-source-3')?.value || ''].filter(Boolean);
                var selectedChoices = barRefs.map((ref) => this._spEnsureModel().choices.find(choice => choiceRef(choice) === ref));
                if ((barRefs.length && !get('sp-card-source')?.value) || new Set(barRefs).size !== barRefs.length ||
                    selectedChoices.some(choice => choice && !helpers.isNumericChoice(choice)) ||
                    selectedChoices.some(choice => choice && selectedChoices[0] && String(choice.unit || '') !== String(selectedChoices[0].unit || ''))) {
                    this._spSetMessage('请选择不重复的同单位数值来源', 'error');
                    return;
                }
            }
            {
                card.title = String(get('sp-card-title')?.value || CARD_LABELS[card.kind]).trim().slice(0, 64);
                if (card.kind !== 'weather') card.sourceRef = get('sp-card-source')?.value || '';
                if (card.kind === 'bar') card.sourceRefs = barRefs.length > 1 ? barRefs : [];
                card.controlRef = get('sp-card-control')?.value || '';
                card.targetPageId = get('sp-card-target-page')?.value || '';
                card.display = get('sp-card-display')?.value || card.display;
                if (card.kind === 'control') {
                    var selectedControl = this._spEnsureModel().choices.find(function(choice) {
                        return choiceRef(choice) === card.controlRef;
                    });
                    var controlType = String(selectedControl && selectedControl.type || '').toLowerCase();
                    if (controlType === 'switch' || controlType === 'action' || controlType === 'number') card.display = controlType;
                }
                if (card.kind === 'motor') [['speed','motorSpeed'], ['pulse','motorPulse'], ['speed-step','motorSpeedStep'], ['pulse-step','motorPulseStep']].forEach(function(pair) { card[pair[1]] = Number(get('sp-motor-' + pair[0]).value); });
                card.unit = String(get('sp-card-unit')?.value || '').trim().slice(0, 16);
                card.precision = clamp(finiteNumber(get('sp-card-precision')?.value, 1), 0, 6);
                card.min = finiteNumber(get('sp-card-min')?.value, 0);
                card.max = finiteNumber(get('sp-card-max')?.value, 100);
                card.step = finiteNumber(get('sp-card-step')?.value, 1);
                card.initialValue = finiteNumber(get('sp-card-initial')?.value, card.min);
                card.size = get('sp-card-size')?.value || card.size || CARD_DEFAULTS[card.kind].size;
                if (card.kind === 'control' && card.display === 'number' && card.size === 'small') card.size = 'large';
                card.confirm = get('sp-card-confirm')?.checked === true;
                if (card.size !== oldSize) {
                    var rect = this._spPresetRect(card, page);
                    if (card.editorLocked || !this._spCanPlace(page, card, rect)) {
                        model.config = before;
                        this._spSetLayoutError('无法调整尺寸，请检查位置锁和周围空间'); return;
                    }
                    card.rect = rect; page.layoutMode = 'canvas';
                }
            }
            if (JSON.stringify(before) === JSON.stringify(model.config)) return;
            var edit = model.inspectorEdit;
            if (!input || input.tagName === 'SELECT' || !edit || edit.element !== input || !edit.saved) {
                this._spPushUndo(before);
                if (edit && edit.element === input) edit.saved = true;
            }
            this._spSetLayoutError('');
            this._spMarkDirty({ render: !live });
            if (live) {
                if (oldSize !== card.size) this._spRenderCanvasTools();
                this._spRenderSurface(screenElement('sp-editor-canvas'), page, true);
                document.querySelectorAll('[data-sp-layout-mode]').forEach(function(button) { button.classList.toggle('is-active', button.dataset.spLayoutMode === page.layoutMode); });
                this._spLoadVisibleHistories(page);
                    var validation = this._spValidateConfig(this._spEnsureModel().config);
                screenElement('sp-validation-summary').textContent = validation.errors.length ? validation.errors.length + ' 项需要处理' : '修改已加入草稿';
            }
        },

        _spChangeLayoutMode(mode) {
            var page = this._spCurrentPage();
            if (mode !== 'template' && mode !== 'canvas') return;
            if (page.layoutMode === mode || this._spPageLocked()) return;
            this._spMutate(() => {
                page.layoutMode = mode;
                if (mode === 'template') this._spLayoutTemplatePage(page);
            });
        },

        async _spApplyTemplate() {
            if (this._spPageLocked()) return;
            var page = this._spCurrentPage();
            if (page.cards.length > 0 && !await FBConfirm({ message: '按模板重新排版？绑定保留。' })) return;
            this._spMutate(() => { page.layoutMode = 'template'; this._spLayoutTemplatePage(page); });
        },

        _spUndo() { this._spTravelHistory(false); },
        _spRedo() { this._spTravelHistory(true); },
        _spTravelHistory(forward) {
            var model = this._spEnsureModel();
            var source = forward ? model.redo : model.undo, target = forward ? model.undo : model.redo;
            if (!source.length) return;
            target.push(this._spSnapshot());
            var previous = source.pop();
            model.config = previous.config;
            model.selectedPageId = previous.page;
            model.selectedCardId = previous.card;
            model.propertyMode = previous.mode || (previous.card ? 'component' : 'page');
            model.globalProperties = model.propertyMode === 'global';
            model.inspectorEdit = null;
            this._spSetLayoutError('');
            this._spMarkDirty();
        },

        async _spResetDraft() {
            var model = this._spEnsureModel();
            if ((model.dirty || model.weatherDirty || model.historyDirty) && !await FBConfirm({ message: '撤销未保存修改？', danger: true })) return;
            if (model.configConflict) {
                model.revision = model.configConflict.revision;
                model.savedConfig = normalizeConfig(model.configConflict.config);
                model.configConflict = null;
            }
            model.weatherDirty = false; model.historyDirty = false; model.historyDraft = clone(model.historyConfig); this._spRenderWeather();
            model.config = normalizeConfig(model.savedConfig);
            model.selectedPageId = model.config.settings.homePageId || model.config.pages[0].id;
            model.selectedCardId = '';
            model.undo = [];
            model.redo = [];
            model.dirty = false;
            this._spClearDraft();
            this._spSetMessage('已恢复设备保存的配置', 'success');
            this._spRenderAll();
        },

    // @device-only
        _spLoadVisibleHistories(page) {
            var model = this._spEnsureModel(), loadId = model.loadId, deviceMac = model.deviceMac;
            var active = () => model === this._spModel && model.loadId === loadId && model.deviceMac === deviceMac;
            var idle = () => this.currentPage === 'screen-panel' && !model.pointer && !model.orderPointer;
            page.cards.filter(card => card.kind === 'line' && card.sourceRef && card.sourceRef !== 'system.wifiRssi').forEach((card) => {
                var ref = card.sourceRef, previous = model.histories[ref];
                if (previous && (previous.loading ? previous.loadId === loadId : Date.now() - previous.loadedAt < 8000)) return;
                var request = Object.assign({}, previous || { points: [] }, { loading: true, loadId: loadId });
                model.histories[ref] = request;
                var getter = typeof apiGetFresh === 'function' ? apiGetFresh : apiGet;
                getter('/api/periph-exec/history', { sourceRef: ref }).then(response => response?.success && response.data, () => null).then(data => {
                    if (!active() || model.histories[ref] !== request) return;
                    var entry = model.histories[ref] = Object.assign({}, data || previous || { points: [] },
                        data ? null : { loading: false, stale: true }, { loadedAt: Date.now() });
                    if (!idle()) return;
                    // Only the paint is shared. A newer request replaces its entry before the frame.
                    var frame = model.historyFrame;
                    if (frame && frame.loadId === loadId) return frame.items.add(entry);
                    frame = model.historyFrame = { loadId, items: new Set([entry]) };
                    frame.id = requestAnimationFrame(() => {
                        if (model.historyFrame !== frame) return;
                        model.historyFrame = null;
                        if (!active() || !idle()) return;
                        var current = this._spCurrentPage();
                        if (current?.cards.some(item => item.kind === 'line' && frame.items.has(model.histories[item.sourceRef]))) {
                            this._spRenderSurface(screenElement('sp-editor-canvas'), current, !model.preview);
                        }
                    });
                });
            });
        },

        _spConflictMessage(revision) {
            var version = revision === undefined ? '' : '（版本 ' + revision + '）';
            this._spSetMessage('设备配置已更新' + version + '，草稿冲突。请先导出草稿，再刷新核对。', 'error');
        },

        _spReadApplication(state) {
            var model = this._spEnsureModel();
            // The signal chart uses only this device's current, volatile samples.
            var ref = 'system.wifiRssi', signal = state.items?.[ref];
            var points = model.histories[ref]?.points || [], last = points[points.length - 1]?.uptimeMs;
            if (signal?.quality === 'good' && Number.isFinite(signal.updatedMs) && Number(signal.value) < 0) {
                if (signal.updatedMs < last) points = [];
                if (signal.updatedMs !== last) points.push({ uptimeMs: signal.updatedMs, value: signal.value });
                model.histories[ref] = { points: points.slice(-10) };
            } else delete model.histories[ref];
            model.application = Object.assign({}, state.application || state.panel || {});
            if (state.appliedRevision !== undefined) model.application.appliedRevision = state.appliedRevision;
            if (state.capabilities) model.capabilities = state.capabilities;
        },

        _spRefreshState(notify) {
            var model = this._spEnsureModel(), loadId = model.loadId, request = model.stateRequest = {};
            var active = () => this._spModel === model && model.loadId === loadId && request === model.stateRequest;
            if (model.weatherStatus) {
                this._spWeatherStatus(model.weatherStatus);
                this._spRefreshWeather(true);
            }
            if (notify) Object.keys(model.histories).forEach(function(ref) { model.histories[ref].loadedAt = 0; });
            var getter = typeof apiGetFresh === 'function' ? apiGetFresh : apiGet;
            return getter('/api/screen-panel/state').then((response) => {
                if (!active()) return null;
                if (response && response.success && response.data) {
                    model.state = response.data;
                    this._spReadApplication(response.data);
                    if (this.currentPage === 'screen-panel') {
                        this._spRenderPreview();
                        this._spApplyStatus();
                        this._spRenderSystemCapabilities();
                    }
                    if (notify) this._spSetMessage('状态已刷新', 'success');
                } else throw new Error('状态不可用');
                return response;
            }).catch((error) => {
                if (!active()) return null;
                if (model.state.clock) model.state.clock.quality = 'offline';
                if (this.currentPage === 'screen-panel' && !(error && error._pageAborted)) {
                    this._spRenderPreview();
                }
                if (notify && !(error && error._pageAborted)) this._spSetMessage('刷新失败，保留上次数据', 'error');
                return null;
            });
        },

    // @end-device
        _spExportConfig(single) {
            var model = this._spEnsureModel();
            var envelope = {
                storageVersion: 1,
                touchUiMigration: 2,
                revision: model.revision,
                config: sanitizeConfig(model.config, model.choices)
            };
            if (single) {
                var page = envelope.config.pages.find(p => p.id === model.selectedPageId);
                envelope = { schemaVersion: 1, pageTemplate: page };
            }
            var blob = new Blob([JSON.stringify(envelope, null, 2) + '\n'], { type: 'application/json' });
            var url = URL.createObjectURL(blob);
            var link = document.createElement('a');
            link.href = url;
            link.download = single ? 'screen-page.json' : 'screen-panel-layout.json';
            document.body.appendChild(link);
            link.click();
            link.remove();
            setTimeout(function() { URL.revokeObjectURL(url); }, 0);
            this._spSetMessage('布局已导出', 'success');
        },

        _spImportConfig(file) {
            var input = screenElement('sp-import-file');
            if (!file) return Promise.resolve(false);
            if (file.size > 64 * 1024) {
                this._spSetMessage('文件超过 64 KiB', 'error');
                if (input) input.value = '';
                return Promise.resolve(false);
            }
            var owner = this._spEnsureModel(), loadId = owner.loadId, baseline = JSON.stringify(owner.config);
            var active = () => owner === this._spModel && owner.loadId === loadId && !owner.preview && !owner.saving &&
                this.currentPage === 'screen-panel' && JSON.stringify(owner.config) === baseline;
            return file.text().then((text) => {
                if (!active()) return false;
                var parsed = JSON.parse(text);
                if (!parsed || typeof parsed !== 'object') throw new Error('文件不是 JSON 对象');
                if (parsed.storageVersion !== undefined && Number(parsed.storageVersion) !== 1) throw new Error('不支持的存储版本');
                var rawConfig = parsed.config && typeof parsed.config === 'object' ? parsed.config : parsed;
                if (Number(rawConfig.schemaVersion || 1) !== 1) throw new Error('不支持的布局 schemaVersion');
                var added = parsed.pageTemplate;
                if (added !== undefined) {
                    if (!added || parsed !== rawConfig || parsed.pages !== undefined || !Array.isArray(added.cards))
                        throw new Error('单页格式无效');
                    rawConfig = { pages: [added] };
                }
                if (!Array.isArray(rawConfig.pages) || rawConfig.pages.length === 0) throw new Error('布局至少需要一页');
                rawConfig.pages.forEach(function(page) {
                    if (!page || !Array.isArray(page.cards)) throw new Error('页面组件格式无效');
                    page.cards.forEach(function(card) {
                        if (!isSupportedCardInput(card)) throw new Error('包含不支持的组件类型');
                    });
                });
                if (added) {
                    var limits = this._spLimits();
                    if (owner.config.pages.length >= limits.maxPages || added.cards.length > limits.maxCardsPerPage ||
                        owner.config.pages.reduce((n, p) => n + p.cards.length, added.cards.length) > limits.maxCards)
                        throw new Error('页面或组件超限');
                    var id = safeId('page');
                    added.cards.forEach(card => {
                        card.id = safeId('card');
                        var target = card.targetPageId || card.pageId;
                        delete card.pageId;
                        if (target) card.targetPageId = target === added.id ? id : '';
                    });
                    added.id = id;
                }
                var clean = normalizeConfig(rawConfig);
/* jc-still:start */                if (!this._spSystemActionSupport('jc-snapshot') &&
                    clean.pages.some(page => page.cards.some(card => card.kind === 'jc-snapshot'))) {
                    throw new Error('当前设备不支持本机拍照');
                }
                if (!this._spSystemActionSupport('voice-chat') &&
                    clean.pages.some(page => page.cards.some(card => card.kind === 'voice-chat'))) {
                    throw new Error('当前设备不支持 AI 语音');
                }/* jc-still:end */
                if (added) clean = { ...owner.config, pages: owner.config.pages.concat(clean.pages) };
                var wireConfig = sanitizeConfig(clean, this._spEnsureModel().choices);
                var bytes = layoutBytes(wireConfig, owner.revision);
                if (bytes > 20 * 1024) throw new Error('布局超过 20 KiB');
                var model = this._spEnsureModel();
                this._spPushUndo();
                model.config = clean;
                model.selectedPageId = added?.id || clean.settings.homePageId || clean.pages[0].id;
                model.selectedCardId = '';
                this._spMarkDirty();
                var validation = this._spValidateConfig(clean);
                this._spSetMessage(validation.errors.length
                    ? ('草稿有 ' + validation.errors.length + ' 项错误：' + validation.errors[0])
                    : '布局已导入为草稿', validation.errors.length ? 'error' : 'success');
                return true;
            }).catch((error) => {
                if (active()) this._spSetMessage('导入失败：' + (error && error.message || '文件格式无效'), 'error');
                return false;
            }).finally(function() {
                if (input) input.value = '';
            });
        },

    // @device-only
        _spStartStatePolling() {
            var model = this._spEnsureModel();
            if (model.stateTimer) clearInterval(model.stateTimer);
            model.stateTimer = setInterval(() => {
                if (this.currentPage === 'screen-panel' && document.visibilityState !== 'hidden') this._spRefreshState(false);
            }, 8000);
        },

        _spStopStatePolling() {
            var model = this._spEnsureModel();
            model.loadId = (model.loadId || 0) + 1;
            if (model.historyFrame) cancelAnimationFrame(model.historyFrame.id);
            model.historyFrame = null;
            this._spCancelInteraction(true);
            this._spOrderPointerUp({ type: 'pointercancel' });
            model.weatherDirty = false;
            if (model.stateTimer) clearInterval(model.stateTimer);
            model.stateTimer = null;
        },

        _spLoadAllChoices(getter) {
            var all = [];
            var seen = {};
            var capabilities = {};
            var loadPage = function(page) {
                return getter('/api/screen-panel/choices', { kind: 'all', page: page, pageSize: 50, q: '' }).then(function(response) {
                    var data = response && response.data || {};
                    if (page === 1 && data.capabilities && typeof data.capabilities === 'object') capabilities = data.capabilities;
                    unwrapList(response).forEach(function(item) {
                        var ref = choiceRef(item);
                        if (!ref || seen[ref]) return;
                        seen[ref] = true;
                        all.push(item);
                    });
                    if (data.hasMore === true && page < 8) return loadPage(page + 1);
                    return { items: all, capabilities: capabilities };
                });
            };
            return loadPage(1);
        },

        async _spSave() {
            var model = this._spEnsureModel();
            if (model.layoutSaving || model.preview) return false;
            var validation = this._spValidateConfig(model.config);
            if (validation.errors.length) {
                this._spSetMessage(validation.errors[0], 'error');
                this._spSetLayoutError(validation.errors.join('；'));
                return false;
            }
            var cleanConfig = sanitizeConfig(model.config, model.choices);
            var payloadBytes = layoutBytes(cleanConfig, model.revision);
            if (payloadBytes > 20 * 1024) {
                this._spSetMessage('布局超过 20 KiB，请减少组件', 'error');
                return false;
            }
            var button = screenElement('sp-save-config');
            if (button) { button.disabled = true; button.textContent = '保存中…'; }
            model.layoutSaving = true;
            var submittedConfig = clone(cleanConfig), baseConfig = sanitizeConfig(model.savedConfig, model.choices);
            var expectedRevision = model.revision, deviceMac = model.deviceMac, loadId = model.loadId;
            var active = () => this._spModel === model && model.deviceMac === deviceMac && model.loadId === loadId &&
                (!this.currentPage || this.currentPage === 'screen-panel');
            var response;
            function checked(result) {
                if (!result || result.success === false) {
                    var error = new Error(result && (result.error || result.message) || '保存失败');
                    error.status = result && result.code; error.data = result; throw error;
                }
                return result;
            }
            try {
                try {
                    response = checked(await apiPostJson('/api/screen-panel/config', { expectedRevision: expectedRevision, config: cleanConfig }));
                } catch (error) {
                    if (!active() || !error || error.status !== 409) throw error;
                    var getter = typeof apiGetFresh === 'function' ? apiGetFresh : apiGet;
                    var latest = checked(await getter('/api/screen-panel/config', { _t: Date.now() }));
                    if (!active()) return false;
                    var current = latest.data;
                    if (!current || !current.config || !Number.isInteger(current.revision) || current.revision < 1 || model.deviceMac !== deviceMac) throw error;
                    var remoteConfig = sanitizeConfig(current.config, model.choices);
                    var merged = helpers.mergeConfig(baseConfig, cleanConfig, remoteConfig);
                    if (merged.conflicts.length) {
                        model.configConflict = { revision: current.revision, config: clone(current.config), paths: merged.conflicts };
                        error.data = { currentRevision: current.revision };
                        throw error;
                    }
                    cleanConfig = merged.config;
                    var mergedValidation = this._spValidateConfig(normalizeConfig(cleanConfig));
                    if (mergedValidation.errors.length) throw new Error(mergedValidation.errors.join('；'));
                    if (layoutBytes(cleanConfig, current.revision) > 20 * 1024) throw new Error('布局超过 20 KiB，请减少组件');
                    expectedRevision = current.revision;
                    // A lost response may be retried even though the first save succeeded.
                    response = helpers.configEqual(cleanConfig, remoteConfig) ? latest : checked(await apiPostJson('/api/screen-panel/config', {
                        expectedRevision: expectedRevision, config: cleanConfig
                    }));
                }
                if (!active()) return false;
                var data = response.data || {};
                var saved = data.config && sanitizeConfig(data.config, model.choices);
                if (!saved || helpers.hasScreenStyle(baseConfig) || helpers.hasScreenStyle(cleanConfig)) {
                    var read = typeof apiGetFresh === 'function' ? apiGetFresh : apiGet;
                    var result = checked(await read('/api/screen-panel/config', { _t: Date.now() })).data;
                    if (!active()) return false;
                    if (!result?.config || result.persisted === false || !Number.isInteger(data.revision) ||
                        data.revision < 1 || result.revision !== data.revision) throw new Error('版本回读失败，已保留草稿，请重载核对');
                    var verified = sanitizeConfig(result.config, model.choices);
                    if (saved && !helpers.configEqual(saved, verified)) throw new Error('设备回读不一致，已保留草稿');
                    // The firmware can add a binding fingerprint when a rule is first linked.
                    var expected = clone(cleanConfig);
                    expected.pages.forEach((page, i) => page.cards.forEach((card, j) => {
                        var actual = verified.pages[i]?.cards[j];
                        if (card.controlRef && !card.bindingFingerprint && actual?.bindingFingerprint) card.bindingFingerprint = actual.bindingFingerprint;
                    }));
                    if (!helpers.configEqual(expected, verified)) throw new Error('设备未完整保存布局或配色，已保留草稿');
                    saved = verified;
                }
                var pending = helpers.mergeConfig(submittedConfig, sanitizeConfig(model.config, model.choices), saved);
                model.revision = finiteNumber(data.revision, expectedRevision + 1);
                model.config = normalizeConfig(pending.config);
                model.savedConfig = normalizeConfig(saved);
                model.configConflict = null;
                model.application = data.application || model.application;
                model.dirty = !helpers.configEqual(sanitizeConfig(model.config, model.choices), saved); model.persisted = true;
                model.undo = [];
                model.redo = [];
                if (model.dirty) this._spPersistDraftSoon(); else this._spClearDraft();
                this._spSetMessage(model.dirty ? '已保存，新修改仍在草稿' : data.application?.pendingRestart ? '已保存，重启后生效' : '已保存', 'success');
                this._spRenderAll();
                return true;
            } catch (error) {
                if (!active()) return false;
                if (error?.status === 409) {
                    this._spConflictMessage(error.data?.currentRevision || error.data?.data?.currentRevision);
                } else if (!error?._pageAborted) {
                    this._spSetMessage(error?.data?.error || error?.data?.message || error?.message || '保存失败', 'error');
                }
                return false;
            } finally {
                model.layoutSaving = false;
                if (button) { button.disabled = false; button.textContent = '保存并应用'; }
            }
        },

        loadScreenPanelPage(options) {
            options = options || {};
            var model = this._spEnsureModel();
            var loadId = model.loadId = (model.loadId || 0) + 1;
            this._spSetupEvents();
            this._spSetMessage('');
            var getter = options.noCache === true && typeof apiGetFresh === 'function' ? apiGetFresh : apiGet;
            var requests = [
                getter('/api/screen-panel/config'),
                this._spLoadAllChoices(getter),
                getter('/api/peripherals', { page: 1, pageSize: 50 }),
                getter('/api/screen-panel/state'),
                getter('/api/periph-exec/history/config'),
                getter('/api/screen-panel/weather'),
                (typeof apiGetFresh === 'function' ? apiGetFresh : apiGet)('/api/network/status', { _t: Date.now() })
            ];
            return Promise.allSettled(requests).then((results) => {
                if (loadId !== model.loadId) return null;
                var responses = results.map(result => result.status === 'fulfilled' ? result.value : null);
                var configResponse = responses[0];
                if (!configResponse || configResponse.success === false || !configResponse.data) {
                    throw results[0].reason || new Error('屏幕配置不可用');
                }
                var payload = configResponse.data;
                var serverConfig = normalizeConfig(payload.config || null);
                var identity = responses[6];
                var mac = identity && identity.success !== false && identity.data ? String(identity.data.macAddress || '').toUpperCase() : '';
                if (!/^(?:[0-9A-F]{2}:){5}[0-9A-F]{2}$/.test(mac) || /^(00:){5}00$|^(FF:){5}FF$/.test(mac)) mac = '';
                var sameDevice = !!mac && model.deviceMac === mac;
                if (!sameDevice) model.cardClipboard = null;
                var keepSelection = sameDevice && options.preserveDraft !== false && model.loaded;
                if (!sameDevice) {
                    model.histories = {};
                    if (model.draftTimer) clearTimeout(model.draftTimer);
                    model.draftTimer = null;
                    model.flushDraft = null;
                    model.historyDirty = model.weatherDirty = false;
                    model.recoverableDraft = null;
                }
                model.deviceMac = mac;
                var keepDraft = sameDevice && options.preserveDraft !== false && model.loaded && model.dirty;
                if (!keepDraft) model.revision = finiteNumber(payload.revision, 0);
                model.persisted = payload.persisted !== false && !!payload.config && model.revision > 0;
                model.capabilities = payload.capabilities || {};
                model.application = payload.application || {};
                if (!keepDraft) {
                    model.savedConfig = clone(serverConfig);
                    model.configConflict = null;
                } else {
                    var merged = helpers.mergeConfig(sanitizeConfig(model.savedConfig, model.choices), sanitizeConfig(model.config, model.choices), sanitizeConfig(serverConfig, model.choices));
                    if (!merged.conflicts.length) {
                        model.config = normalizeConfig(merged.config);
                        model.savedConfig = clone(serverConfig);
                        model.revision = finiteNumber(payload.revision, model.revision);
                        model.configConflict = null;
                    } else model.configConflict = { revision: payload.revision, config: clone(serverConfig), paths: merged.conflicts };
                }
                var restored = options.preserveDraft !== false ? this._spRestoreDraft(serverConfig, model.revision) : null;
                if (!keepDraft) model.config = serverConfig;
                model.recoverableDraft = restored;
                model.dirty = !helpers.configEqual(sanitizeConfig(model.config, model.choices), sanitizeConfig(serverConfig, model.choices));
                if (!keepDraft && !keepSelection) model.selectedPageId = restored && model.config.pages.some(page => page.id === restored.selectedPageId) ? restored.selectedPageId :
                    (model.config.settings.homePageId || model.config.pages[0].id);
                if (!keepDraft && !keepSelection) model.selectedCardId = restored ? restored.selectedCardId || '' : '';
                var choicePayload = responses[1] || {};
                model.choices = Array.isArray(choicePayload.items) ? choicePayload.items : [];
                model.choiceCapabilities = choicePayload.capabilities || {};
                var peripherals = unwrapList(responses[2]);
                var capabilityDisplays = Array.isArray(model.capabilities.displays) ? model.capabilities.displays : [];
                model.displays = peripherals.filter(isDisplayPeripheral).concat(capabilityDisplays.filter(function(candidate) {
                    return !peripherals.some(item => String(item.id) === String(candidate.id || candidate.ref));
                }));
                if (responses[3] && responses[3].success) {
                    model.state = responses[3].data || { items: {} };
                    this._spReadApplication(model.state);
                }
                if (responses[4] && responses[4].success && responses[4].data) {
                    if (!model.historyDirty || options.preserveDraft === false) { model.historyConfig = responses[4].data.config || null; model.historyDraft = clone(model.historyConfig); model.historyDirty = false; }
                    model.historyStatus = responses[4].data.status || null;
                } else {
                    model.historyConfig = null;
                    model.historyStatus = null;
                }
                if (!model.weatherDirty || options.preserveDraft === false) {
                    model.weather = responses[5]?.success ? responses[5].data : null;
                    model.weatherDirty = false;
                    this._spRenderWeather();
                }
                // Auto-select a display only for the original blank setup.
                if (!model.config.displayRef && model.displays.length === 1 && !model.config.pages.some(page => page.cards.length)) {
                    model.config.displayRef = String(model.displays[0].id || model.displays[0].ref); model.dirty = true;
                }
                model.loaded = true;
                model.undo = [];
                model.redo = [];
                this._spRenderAll();
                if (typeof location !== 'undefined' && new URLSearchParams(location.search).get('tab') === 'history') {
                    this._spOpenProperties('history');
                }
                this._spStartStatePolling();
                if (keepDraft) {
                    this._spPersistDraftSoon();
                    if (model.configConflict) this._spConflictMessage(payload.revision);
                }
                var recovery = screenElement('sp-draft-recovery'); if (recovery) recovery.classList.toggle('fb-hidden', !restored);
                return payload;
            }).catch((error) => {
                if (loadId !== model.loadId) return null;
                if (!(error && error._pageAborted)) {
                    this._spSetMessage('读取配置失败：' + (error && error.message || '设备暂不可用'), 'error');
                    model.config = model.config || defaultConfig();
                    this._spRenderAll();
                }
                return null;
            });
        }
    // @end-device
    };

    Object.assign(methods, AppState._screenPanelSettingsMethods);
    if (typeof AppState.registerModule === 'function') AppState.registerModule('screen-panel', methods);
    else Object.assign(AppState, methods);

    // @device-only
    function hidePanel(event) {
        if (AppState.currentPage === 'screen-panel') AppState._spStopStatePolling();
        else if (!event) return;
        AppState._spFlushDraft();
    }
    function showPanel(event) {
        if ((event && !event.persisted) || AppState.currentPage !== 'screen-panel') return;
        if (!AppState._spModel?.loaded) {
            if (event) AppState.loadScreenPanelPage();
            return;
        }
        AppState._spStartStatePolling();
        if (event) AppState._spRenderAll();
    }
    if (typeof window !== 'undefined' && typeof window.addEventListener === 'function') {
        window.addEventListener('pagehide', hidePanel);
        window.addEventListener('pageshow', showPanel);
    }
    AppState.onPageHide?.('screen-panel', hidePanel);
    AppState.onPageShow?.('screen-panel', showPanel);
    // @end-device
})();
