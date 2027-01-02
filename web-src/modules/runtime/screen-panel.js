/**
 * Screen panel editor and read-only browser preview.
 * Physical controls are intentionally absent from this module.
 */
(function() {
    if (typeof AppState === 'undefined') return;

    var helpers = AppState._screenPanelModelHelpers;
    // @device-only
    function cancelDraftTimer(model) {
        if (model.draftTimer) clearTimeout(model.draftTimer);
        model.draftTimer = model.flushDraft = null;
    }
    function idle(editor, model) {
        return editor.currentPage === 'screen-panel' && document.visibilityState !== 'hidden' &&
            !model.pointer && !model.orderPointer;
    }
    function freshGetter() { return typeof apiGetFresh === 'function' ? apiGetFresh : apiGet; }
    // @end-device
    function screenElement(id) { return document.getElementById(id); }
    function create(tag, className) {
        const element = document.createElement(tag);
        element.className = className;
        return element;
    }
    function option(ref, label, selected, preserve) {
        return '<option value="' + escapeHtml(ref) + '"' + (selected ? ' selected' : '') +
            (preserve ? ' disabled' : '') + '>' + escapeHtml(label) + '</option>';
    }
    function setField(id, value, property = 'value') {
        const field = screenElement(id);
        if (field) field[property] = value;
    }
    function cardCount(config) {
        return config.pages.reduce((sum, page) => sum + page.cards.length, 0);
    }
    function renderValidation(editor, config, live) {
        const { errors, cardCount } = editor._spValidateConfig(config);
        setField('sp-validation-summary', errors.length ? errors.length + ' 项需要处理' :
            live ? '已加入草稿' : config.pages.length + ' 页 · ' + cardCount + ' 个组件', 'textContent');
    }
    function showLayoutMode(page) {
        document.querySelectorAll('[data-sp-layout-mode]').forEach(button =>
            button.classList.toggle('is-active', button.dataset.spLayoutMode === page.layoutMode));
    }
    helpers.layoutBytes = layoutBytes;
    function layoutEnvelope(config, revision) {
        return { storageVersion: 1, touchUiMigration: 2, revision, config };
    }
    function layoutBytes(config, revision) {
        var text = JSON.stringify(layoutEnvelope(config, (revision + 1) >>> 0 || 1));
        // The on-disk envelope adds an asset key and a 32-bit reference.
        return encodeURIComponent(text).replace(/%[0-9A-F]{2}/g, '_').length +
            (config.pages.some(page => page.photo) ? 19 : 0);
    }
    // @device-only
    var STORAGE_KEY = 'fastbee.screenPanel.draft.v2.' + (typeof location !== 'undefined' ? location.host : 'device');
    // @end-device
    var HISTORY_LIMIT = 20;
    const {SOURCE_KINDS, SYSTEM_ACTION_KINDS, CARD_LABELS, CARD_DEFAULTS, isSupportedCardInput,
        clone, finiteNumber, clamp, safeId, defaultConfig, normalizeConfig, sanitizeConfig, unwrapList,
        choiceRef, choiceLabel, isControlChoice, isWeatherChoice, displayStateMeta,
        rotationDegrees, rotatedSize, rotateRect} = helpers;
    function isDisplayPeripheral(item) {
        return Number(item?.type) === 56 || String(item?.type || '').toLowerCase() === 'display';
    }
    var capabilityKey = { motor: 'motorControls', 'sleep-time': 'sleep', 'touch-beep': 'buzzer', 'confirm-idle': 'controlConfirmIdle', brightness: 'brightnessContinuous', restart: 'systemRestart' };
    var motorFields = [['speed','motorSpeed'], ['pulse','motorPulse'], ['speed-step','motorSpeedStep'], ['pulse-step','motorPulseStep']];
    const seriesInputs = ['sp-card-source', 'sp-card-source-1', 'sp-card-source-2', 'sp-card-source-3'];
    const rendered = new WeakMap();
    const resizeHandles = '<button type="button" class="sp-resize-handle" data-sp-resize="true" aria-label="调整组件大小" title="调整大小"></button>' +
        ['n','s','w','e','nw','ne','sw'].map(direction => '<span class="sp-grip" data-sp-resize="' + direction + '"></span>').join('');
    const propertyTabs = { 'sp-properties-toggle': 'page', 'sp-component-properties': 'component', 'sp-global-settings': 'global' };
    var numbers = { precision: 1, min: 0, max: 100, step: 1 };
    var methods = {
        _spModel: null,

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
            var caps = this._spEnsureModel().capabilities;
            var raw = caps?.limits || caps || {};
            return {
                maxPages: finiteNumber(raw.maxPages || raw.pageLimit, 8),
                maxCards: finiteNumber(raw.maxCards || raw.cardLimit, 24),
                maxCardsPerPage: finiteNumber(raw.maxCardsPerPage || raw.pageCardLimit, 12)
            };
        },

    // @device-only
        _spPersistDraftSoon() {
            var model = this._spEnsureModel();
            cancelDraftTimer(model);
            if (!model.deviceMac) return;
            var deviceMac = model.deviceMac, storageKey = STORAGE_KEY + '.' + deviceMac;
            model.flushDraft = function() {
                cancelDraftTimer(model);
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
                        historyRevision: model.historyConfig?.revision,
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
            this._spModel?.flushDraft?.();
        },

        _spClearDraft() {
            var model = this._spEnsureModel();
            cancelDraftTimer(model);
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
                var draft = JSON.parse(localStorage.getItem(STORAGE_KEY + '.' + deviceMac));
                if (draft?.deviceMac !== deviceMac || !draft.config) return null;
                if (!draft.baseConfig && draft.baseRevision !== revision) return null;
                var remote = sanitizeConfig(serverConfig), base = draft.baseConfig || remote;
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
            if (options?.render === false) this._spRenderDirtyState();
            else this._spRenderAll();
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
                var pending = model.dirty || model.weatherDirty || model.historyDirty;
                dirty.textContent = pending ? '有未保存修改' :
                    model.persisted === false ? '默认布局' : '已保存';
                dirty.classList.toggle('is-dirty', pending);
            }
            setField('sp-undo', !model.undo.length, 'disabled');
            setField('sp-redo', !model.redo.length, 'disabled');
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
            surface.dataset.theme = page?.themeId || settings.themeId || 'dark';
            this._spPaint(surface, settings, page);
            surface.dataset.background = page?.background?.presetId ||
                settings.background?.presetId || 'solid';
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
            if (card.kind === 'bar' && card.sourceRefs?.length) {
                var match = (state.cards || []).find(function(item) {
                    return item.id === card.id && item.sourceRef === card.sourceRef &&
                        Array.isArray(item.series) && item.series.length === card.sourceRefs.length &&
                        item.series.every((series, i) => series.sourceRef === card.sourceRefs[i]);
                });
                if (match) return match;
                return { series: card.sourceRefs.map(sourceRef => ({ ...items[sourceRef], sourceRef })) };
            }
            return items[ref] || {};
        },

        _spFormatValue(value, precision) {
            if (value == null || value === '') return '--';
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

        _spRenderSurface(surface, page, editing, config, live) {
            if (!surface || !page) return;
            var model = this._spEnsureModel();
            config = config || model.config;
            const fill = (element, card) => {
                const html = this._spCardContent(card, config);
                // A raw sample can cross a threshold without changing its rounded text.
                if (!Number.isFinite(card.highAt) && rendered.get(element)?.html === html) return;
                rendered.set(element, { card, html });
                element.innerHTML = html;
                this._spPaint(element, config.settings, page, card);
                if (editing && page.layoutMode === 'canvas' && !card.editorLocked) element.insertAdjacentHTML('beforeend', resizeHandles);
            };
            // Live samples never change layout. A switch of page, mode or card falls back to a full paint.
            const nodes = live && surface.querySelectorAll('.sp-panel-card');
            if (nodes && nodes.length === page.cards.length && page.cards.every((card, i) =>
                rendered.get(nodes[i])?.card === card && nodes[i].hasAttribute('tabindex') === editing)) {
                page.cards.forEach((card, i) => fill(nodes[i], card));
                return;
            }
            this._spEnsurePageRects(page, config);
            this._spApplySurfaceTheme(surface, config, page);
            this._spApplySurfaceSize(surface, page, config);
            surface.classList.toggle('is-canvas-mode', editing && page.layoutMode === 'canvas');
            surface.innerHTML = '';
            var footerRatio = Math.min(0.3, 72 / rotatedSize(this._spReferenceSize(page, config), page.rotation).height);
            this._spDrawArt(surface, page, footerRatio);
            {
                const footer = create('nav', 'sp-device-footer');
                footer.style.height = (footerRatio * 100) + '%';
                const ids = helpers.navIds(config);
                const navPages = ids.map(id => config.pages.find(item => item.id === id));
                if (ids.length < config.pages.length) navPages.push({ id: '__more__', title: '更多' });
                const sortable = editing && this._spEnsureModel().capabilities?.compactNavigation === true;
                footer.innerHTML = navPages.map((item, i) => {
                    const more = i === ids.length;
                    const active = more ? config.settings.compactNavigation === true && !ids.includes(page.id) : item.id === page.id;
                    return '<button type="button"' + (active ? ' class="is-active" aria-current="page"' : '') +
                        (more ? ' data-sp-more' : sortable && i ? ' data-sp-pin="' + escapeHtml(item.id) + '"' : '') +
                        ' data-sp-editor-page="' + escapeHtml(item.id) + '">' + this._spPageIcon(item, config) +
                        '<span>' + escapeHtml(item.title) + '</span></button>';
                }).join('');
                surface.appendChild(footer);
            }
            if (page.cards.length === 0) {
                const empty = create('div', 'sp-empty-surface');
                empty.textContent = editing ? '从内容库添加组件' : '空页面';
                surface.appendChild(empty);
                return;
            }
            const selection = editing && this._spSelection();
            page.cards.forEach((card) => {
                const element = create('article', 'sp-panel-card' + (selection && selection.includes(card) ? ' is-selected' : ''));
                element.dataset.cardId = card.id;
                element.dataset.kind = card.kind;
                if (card.iconId) element.dataset.iconId = card.iconId;
                fill(element, card);
                this._spApplyCardRect(element, card, page, config, 1 - footerRatio);
                if (editing) {
                    element.setAttribute('tabindex', '0');
                    element.setAttribute('aria-label', (card.title || CARD_LABELS[card.kind]) + '，' + CARD_LABELS[card.kind]);
                    element.classList.toggle('is-locked', !!card.editorLocked);
                }
                surface.appendChild(element);
            });
        },

        _spRenderPageTabs() {
            var model = this._spEnsureModel();
            var container = screenElement('sp-page-tabs');
            if (!container || model.orderPointer) return;
            const currentIndex = model.config.pages.findIndex(page => page.id === model.selectedPageId);
            container.innerHTML = model.config.pages.map((page, i) => {
                var active = i === currentIndex;
                return '<button type="button" class="sp-page-tab' + (active ? ' is-active' : '') + '" data-page-id="' + escapeHtml(page.id) +
                    '" role="tab" aria-selected="' + active + '" title="拖动调整页面顺序"><span class="sp-sort-handle" aria-hidden="true">' +
                    this._spPageIcon(page, model.config) + '</span>' + escapeHtml(page.title) +
                    (page.id === model.config.settings.homePageId && page.title !== '首页' ? '<span class="sp-home-mark">首页</span>' : '') + '</button>';
            }).join('');
            setField('sp-page-up', currentIndex <= 0, 'disabled');
            setField('sp-page-down', currentIndex < 0 || currentIndex >= model.config.pages.length - 1, 'disabled');
        },

        _spRenderPreview(live) {
            var model = this._spEnsureModel();
            var page = this._spCurrentPage();
            if (!page || model.pointer || model.orderPointer) return;
            this._spRenderSurface(screenElement('sp-editor-canvas'), page, !model.preview, model.config, live);
            this._spLoadVisibleHistories(page);
        },

        _spEditNav(action, id, target) {
            const model = this._spEnsureModel(), { settings, pages } = model.config;
            if (model.preview || model.layoutSaving || model.pointer || model.orderPointer ||
                (action !== 'auto' && model.capabilities?.compactNavigation !== true)) return false;
            let ids = helpers.navIds(model.config);
            const from = ids.indexOf(id), to = ids.indexOf(target);
            if (!id) ids = [];
            else if (action === 'add' && from < 0) {
                if (!pages.some(p => p.id === id)) return false;
                if (ids.length >= helpers.navLimit(pages)) return this._spSetMessage('底栏已满，请先移除入口', 'error');
                ids.splice(to > 0 ? to : ids.length, 0, id);
            } else {
                if (from < 1 || (action !== 'remove' && (to < 1 || to === from))) return false;
                ids.splice(from, 1);
                if (action !== 'remove') ids.splice(to, 0, id);
            }
            // _spMarkDirty normalizes the home ID and reserves space for More.
            this._spMutate(() => {
                settings.compactNavigation = action !== 'auto';
                settings.bottomNavPageIds = ids;
            });
            return true;
        },

        _spRenderSettings() {
            var model = this._spEnsureModel();
            var settings = model.config.settings;
            setField('sp-theme-id', settings.themeId || 'dark');
            setField('sp-background-id', settings.background?.presetId || 'solid');
            setField('sp-brightness', finiteNumber(settings.brightnessPercent, 70));
            setField('sp-confirm-idle', finiteNumber(settings.controlConfirmIdleSeconds, 60));
            setField('sp-touch-beep', settings.touchBeepEnabled !== false, 'checked');
            const compact = settings.compactNavigation;
            setField('sp-nav-compact', !compact && model.capabilities?.compactNavigation !== true, 'hidden');
            setField('sp-nav-compact', compact ? '恢复自动' : '精简底栏', 'textContent');
            const ids = settings.bottomNavPageIds || [];
            setField('sp-bottom-nav', model.config.pages.map(p =>
                option(p.id, p.title, ids.includes(p.id), compact && (p.id === settings.homePageId ||
                    !ids.includes(p.id) && ids.length >= helpers.navLimit(model.config.pages)))).join(''), 'innerHTML');
            setField('sp-allow-restart', settings.allowSystemRestart === true, 'checked');
            this._spRenderSystemCapabilities();
            this._spChoiceOptions(screenElement('sp-display-ref'), model.displays.map(function(display) {
                var params = display.params || display.config || display;
                return { ref: String(display.id || display.ref || ''), label: choiceLabel(display) +
                    (params.width && params.height ? ' · ' + params.width + '×' + params.height : '') };
            }), model.config.displayRef, '未绑定屏幕');
            var page = this._spCurrentPage();
            setField('sp-page-limit', model.config.pages.length + '/' + this._spLimits().maxPages + ' 页', 'textContent');
            setField('sp-rotation', page.rotation || 0);
            setField('sp-layout-template', page.layoutId || 'mixed-grid');
            showLayoutMode(page);
            this._spRenderHistorySettings();
        },

        _spSystemActionSupport(kind) {
            var capabilities = this._spEnsureModel().capabilities || {};
            if (kind === 'voice-chat' && capabilities.voiceChatCompiled === true) return true;
            if (kind === 'motor') return capabilities.motorControls !== false;
            if (/* jc-still:start */kind === 'jc-snapshot' || /* jc-still:end */kind === 'local-audio' || kind === 'voice-chat' || kind === 'volume') return Array.isArray(capabilities.systemActions) && capabilities.systemActions.includes(kind);
            if (kind === 'touch-beep' && typeof capabilities.touchBeep === 'boolean') return capabilities.touchBeep;
            var direct = capabilities[capabilityKey[kind] || kind];
            if (direct !== undefined) return direct !== false;
            var actions = capabilities.systemActions || capabilities.displayActions || {};
            if (kind === 'sleep-time') kind = 'sleep';
            if (kind === 'touch-beep') kind = 'buzzer';
            if (Array.isArray(actions)) return actions.includes(kind);
            return Object.hasOwn(actions, kind) ? actions[kind] !== false : null;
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
                if (kind !== 'motor' && !SYSTEM_ACTION_KINDS.includes(kind)) return;
                var unavailable = this._spSystemActionSupport(kind) === false;
                button.disabled = unavailable;
                button.draggable = !unavailable;
/* jc-still:start */                if (kind === 'jc-snapshot') {
                    button.classList.toggle('fb-hidden', unavailable);
                    setField('sp-monitor', unavailable, 'hidden');
                    return;
                }/* jc-still:end */
                if (kind === 'volume') {
                    button.classList.toggle('fb-hidden', unavailable);
                    button.title = '触屏调节 1–100%，重启后恢复';
                    return;
                }
                button.title = unavailable ? this._spSystemActionReason(kind) : CARD_LABELS[kind];
                if (unavailable && !reasons.includes(button.title)) reasons.push(button.title);
                if (kind === 'voice-chat') {
                    setField('sp-voice-page', unavailable, 'hidden');
                    button.title = unavailable ? button.dataset.disabledHint :
                        model.capabilities?.systemActions?.includes(kind) ? button.dataset.readyHint :
                            '请启用并绑定 AI 语音';
                    setField('sp-voice-hint', button.title, 'textContent');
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
                if (kind === 'touch-beep') setField('sp-beep-capability', input.title, 'textContent');
            });
            this._spBrightness(model.config.settings.brightnessPercent);
            this._spRenderAutoSleep();
        },

        _spRenderHistorySettings() {
            var model = this._spEnsureModel();
            var enabledInput = screenElement('sp-history-enabled');
            var sourceSelect = screenElement('sp-history-sources');
            var status = screenElement('sp-history-status');
            if (!enabledInput || !sourceSelect || !status) return;
            const supported = model.choiceCapabilities?.history?.supported !== false && !!model.historyConfig;
            const config = model.historyDraft || model.historyConfig || {};
            const selected = new Set(config.sourceAllowlist || []);
            const options = [option('__all__', '已启用记录的数值来源', !selected.size)];
            for (const choice of model.choices) {
                const ref = choiceRef(choice);
                if (ref !== 'system.wifiRssi' && helpers.isNumericChoice(choice)) {
                    options.push(option(ref, choiceLabel(choice), selected.delete(ref)));
                }
            }
            for (const ref of selected) options.push(option(ref, ref + '（不可用，保留）', true, true));
            sourceSelect.innerHTML = options.join('');
            enabledInput.checked = config.enabled === true;
            enabledInput.disabled = sourceSelect.disabled = !supported || config.writesPaused === true;
            status.textContent = !supported ? '不支持最近记录' : config.writesPaused === true ? '历史写入已暂停' :
                (config.enabled ? (model.historyStatus?.persisted === false ? '已启用，配置待持久化' : '已启用，每项最多 10 条') : '已停用');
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
            // Multiple selection can clear a disabled row. Keep that binding until explicitly choosing all.
            const selected = Array.from(screenElement('sp-history-sources').options)
                .filter(item => item.selected || item.disabled).map(item => item.value);
            model.historyDraft = { ...model.historyConfig, enabled: screenElement('sp-history-enabled').checked,
                sourceAllowlist: selected.includes('__all__') ? [] : selected };
            model.historyDirty = !helpers.configEqual(model.historyDraft, model.historyConfig);
            this._spRenderDirtyState(); this._spPersistDraftSoon();
        },

        _spOpenProperties(mode) {
            var model = this._spEnsureModel();
            model.propertyMode = typeof mode === 'string' ? mode : mode === true ? 'global' : this._spCurrentCard() ? 'component' : 'page';
            this._spShowInspector(true);
            this._spRenderInspector();
        },

        _spRenderInspector() {
            var model = this._spEnsureModel();
            var card = this._spCurrentCard();
            var empty = screenElement('sp-inspector-empty');
            var form = screenElement('sp-inspector-form');
            if (!empty || !form) return;
            var mode = model.propertyMode || (card ? 'component' : 'page');
            this._spRenderColors(mode);
            var component = mode === 'component';
            const toggle = (id, show) => screenElement(id)?.classList.toggle('fb-hidden', !show);
            toggle('sp-global-properties', mode === 'global');
            toggle('sp-component-inspector', component);
            this._spRenderGeometry(component && card);
            toggle('sp-weather-properties', mode === 'weather' || component && card?.kind === 'weather');
            toggle('sp-history-properties', mode === 'history' || component && card?.kind === 'line');
            toggle('sp-page-properties', mode === 'page');
            for (const [id, tab] of Object.entries(propertyTabs)) {
                const button = screenElement(id);
                if (button) {
                    button.setAttribute('aria-pressed', String(mode === tab));
                    button.classList.toggle('is-active', mode === tab);
                }
            }
            var page = this._spCurrentPage();
            setField('sp-page-theme', page.themeId || '');
            setField('sp-page-background', page.photo ? 'photo' : page.background?.presetId || '');
            empty.classList.toggle('fb-hidden', !!card);
            form.classList.toggle('fb-hidden', !card);
            if (!card) return;
            setField('sp-inspector-kind', CARD_LABELS[card.kind] || card.kind, 'textContent');
            setField('sp-card-title', card.title || '');

            const { kind } = card;
            const control = kind === 'control', motor = kind === 'motor', link = kind === 'page-link';
            const numericControl = control && card.display === 'number';
            const bounded = kind === 'bar' || kind === 'gauge', numericSource = bounded || kind === 'line';
            toggle('sp-source-field', kind !== 'weather' && SOURCE_KINDS.includes(kind));
            toggle('sp-bar-sources-field', kind === 'bar');
            toggle('sp-control-field', control || motor);
            toggle('sp-page-link-field', link);
            toggle('sp-motor-fields', motor);
            toggle('sp-numeric-fields', kind === 'data' || numericSource || numericControl);
            toggle('sp-card-step-field', numericControl); toggle('sp-card-initial-field', numericControl);
            ['sp-card-min', 'sp-card-max'].forEach(id => screenElement(id).closest('label').classList.toggle('fb-hidden', !numericControl && !bounded));
            toggle('sp-confirm-field', /* jc-still:start */kind !== 'jc-snapshot' && /* jc-still:end */(control || motor || SYSTEM_ACTION_KINDS.includes(kind)));
            motorFields.forEach(([id, key]) => setField('sp-motor-' + id, card[key] ?? CARD_DEFAULTS.motor[key]));
            var dataChoices = model.choices.filter(numericSource ? helpers.isNumericChoice :
                item => !isControlChoice(item) && !isWeatherChoice(item) && String(item.kind || '').toLowerCase() !== 'system');
            for (let i = 0; i < (kind === 'bar' ? seriesInputs.length : 1); i++) {
                this._spChoiceOptions(screenElement(seriesInputs[i]), dataChoices,
                    i ? card.sourceRefs?.[i] || '' : card.sourceRef, i ? '不添加对比来源' : '请选择数据来源');
            }
            var controls = model.choices.filter(motor ? helpers.isMotorChoice : choice => isControlChoice(choice) && choice.type !== 'motor');
            this._spChoiceOptions(screenElement('sp-card-control'), controls, card.controlRef,
                motor ? (controls.length ? '选择电机' : '请先配置 Modbus 电机') : '请选择控制项');

            this._spChoiceOptions(screenElement('sp-card-target-page'), model.config.pages, card.targetPageId, '选择目标页');

            var display = screenElement('sp-card-display');
            if (display) {
                var displayOptions = link ? [['', '普通按钮'], ...Object.entries(helpers.appIcons).map(([id, [name]]) => [id, name])] :
                    [['switch', '开关'], ['action', '执行一次'], ['number', '数值调节']];
                display.replaceChildren(...displayOptions.map(([id, name]) => new Option(name, id)));
                display.value = link ? card.iconId || '' : card.display || '';
                display.disabled = control && model.choices.some(choice => choiceRef(choice) === card.controlRef);
            }
            this._spRenderCardSize(card);
            setField('sp-card-unit', card.unit || '');
            setField('sp-card-initial', finiteNumber(card.initialValue, card.min || 0));
            for (var key of Object.keys(numbers)) setField('sp-card-' + key, finiteNumber(card[key], numbers[key]));
            for (var axis of ['x', 'y', 'w', 'h']) setField('sp-card-' + axis, card.rect?.[axis]);
            setField('sp-card-confirm', card.confirm === true, 'checked');
            /* ext:chassis:start */
            const hold = control && card.controlRef === 'robot.hold';
            setField('sp-card-title', hold, 'readOnly');
            setField('sp-card-confirm', hold, 'disabled');
            /* ext:chassis:end */
            toggle('sp-display-field', control || link);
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
            setField('sp-editor-title', page.title, 'textContent');
            this._spRenderDirtyState();
            this._spApplyStatus();
            renderValidation(this, model.config);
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

            // @device-only
/* jc-still:start */
            const watch = screenElement('sp-monitor');
            if (watch) watch.onclick = () => {
                const model = this._spEnsureModel(), id = model.loadId;
                if (model.preview) return;
                watch.disabled = true;
                ModuleLoader.loadOptional('jc-monitor', () => {
                    watch.disabled = false;
                    if (!watch.isConnected || model.preview || id !== model.loadId || this.currentPage !== 'screen-panel') return;
                    if (this.openJcMonitor) this.openJcMonitor(root, model);
                    else this._spSetMessage('加载失败', 'error');
                });
            };
/* jc-still:end */
            // @end-device
            this._spMountTools(root);
            root.addEventListener('click', (event) => {
                const model = this._spEnsureModel();
                const closest = selector => event.target.closest(selector);
                if (event.detail && Date.now() < (model.suppressClickUntil || 0) && closest('.sp-page-tab, .sp-panel-card, [data-sp-add], [data-sp-editor-page]')) { event.preventDefault(); return; }
                if (!closest('.sp-more summary')) root.querySelector('.sp-more')?.removeAttribute('open');
                if (this._spCanvasClick(event)) return;
                if (closest('#sp-nav-compact')) return this._spEditNav(model.config.settings.compactNavigation ? 'auto' : 'compact');
                if (closest('[data-sp-nav="peripheral"]')) {
                    this._spPersistDraftSoon();
                    this.changePage('peripheral');
                    return;
                }
                var previewPage = closest('.sp-page-tab[data-page-id], [data-sp-editor-page]');
                if (previewPage) {
                    var id = previewPage.dataset.spEditorPage || previewPage.dataset.pageId;
                    if (previewPage.hasAttribute('data-sp-more')) {
                        var surface = previewPage.closest('.sp-render-surface'), existing = surface.querySelector('.sp-nav-more');
                        if (existing) existing.remove(); else {
                            const menu = create('div', 'sp-nav-more');
                            menu.innerHTML = model.config.pages.map(function(page) {
                                return '<button type="button" data-sp-editor-page="' + escapeHtml(page.id) + '">' + escapeHtml(page.title) + '</button>';
                            }).join(''); surface.appendChild(menu);
                        }
                    } else {
                        Object.assign(model, { selectedPageId: id, selectedCardId: '', propertyMode: 'page' });
                        this._spRenderAll();
                    }
                    return;
                }
                var add = closest('[data-sp-add]');
                if (add) { this._spAddCard(add.dataset.spAdd); return; }
                var mode = closest('[data-sp-layout-mode]');
                if (mode) { this._spChangeLayoutMode(mode.dataset.spLayoutMode); return; }
                var cardElement = closest('#sp-editor-canvas .sp-panel-card[data-card-id]');
                if (cardElement && !closest('[data-sp-resize]')) {
                    if (this._spMultiGesture(event)) {
                        var selected = this._spSelection().map(item => item.id);
                        var key = cardElement.dataset.cardId;
                        this._spSelect(selected.includes(key) ? selected.filter(id => id !== key) : selected.concat(key));
                        this._spRenderAll();
                        return;
                    }
                    model.groupPage = null;
                    model.selectedCardId = cardElement.dataset.cardId;
                    model.propertyMode = 'component';
                    this._spRenderAll(); this._spOpenProperties(false);
                    return;
                }
                const buttonId = closest('button')?.id || event.target.id;
                if (Object.hasOwn(propertyTabs, buttonId)) return this._spOpenProperties(propertyTabs[buttonId]);
                switch (buttonId) {
                    case 'sp-refresh-btn': this.loadScreenPanelPage({ noCache: true, preserveDraft: true }); break;
                    case 'sp-preview-refresh-btn': this._spRefreshState(true); break;
                    case 'sp-generate-three-screen': this._spGenerateThreeScreenTemplate(); break;
                    case 'sp-generate-four-screen': this._spGenerateThreeScreenTemplate(true); break;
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
                        model.multi = !model.multi;
                        if (!model.multi) model.groupPage = null;
                        this._spRenderAll(); break;
                    }
                    case 'sp-card-delete': this._spDeleteCard(); break;
                    case 'sp-import-config': screenElement('sp-import-file')?.click(); break;
                    case 'sp-export-page': this._spExportConfig(true); break;
                    case 'sp-export-config': this._spExportConfig(); break;
                    case 'sp-reset-draft': this._spResetDraft(); break;
                    case 'sp-draft-restore':
                    case 'sp-draft-discard':
                        if (buttonId === 'sp-draft-restore') this._spRecoverDraft();
                        else this._spClearDraft();
                        screenElement('sp-draft-recovery').classList.add('fb-hidden');
                        break;
                    case 'sp-history-settings': this._spOpenProperties('history'); break;
                    case 'sp-weather-settings': this._spOpenProperties('weather'); break;
                    case 'sp-properties-close': this._spShowInspector(false); screenElement('sp-properties-toggle').focus({ preventScroll: true }); break;
                    case 'sp-weather-save':
                    case 'sp-save-config': this._spSaveAll(); break;
                    case 'sp-weather-refresh': this._spRefreshWeather(); break;
                }
            });

            root.addEventListener('change', (event) => {
                const { target } = event;
                const { id, checked, value } = target;
                if (this._spEditCoordinate(event)) return;
                const model = this._spEnsureModel();
                if (id === 'sp-import-file') {
                    if (!model.preview) this._spImportConfig(target.files?.[0]);
                    return;
                }
                if (id === 'sp-brightness') {
                    const brightness = finiteNumber(value, 70);
                    if (!model.preview && model.config.settings.brightnessPercent !== brightness)
                        this._spMutate(config => { config.settings.brightnessPercent = brightness; });
                    return;
                }
                if (id === 'sp-auto-sleep-enabled') { this._spSetAutoSleepEnabled(checked); return; }
                if (id === 'sp-idle-sleep' && Number(value) > 0 && this._spSystemActionSupport('sleep-time') === false) { this._spRenderAutoSleep(); return; }
                if (id.startsWith('sp-history-')) { this._spChangeHistoryDraft(); return; }
                if (id === 'sp-bottom-nav') {
                    this._spMutate(({settings}) => {
                        const ids = Array.from(target.selectedOptions, option => option.value);
                        if (settings.compactNavigation) ids.unshift(...settings.bottomNavPageIds.filter(id => ids.includes(id)));
                        settings.bottomNavPageIds = ids;
                    });
                    return;
                }
                if (id === 'sp-page-theme' || id === 'sp-page-background') {
                    this._spMutate(() => {
                        var page = this._spCurrentPage();
                        var key = id === 'sp-page-theme' ? 'themeId' : 'background';
                        if (key === 'background') delete page.photo;
                        if (value) page[key] = key === 'themeId' ? value : { presetId: value };
                        else delete page[key];
                    });
                    return;
                }
                if (target.closest('#sp-inspector-form')) { this._spApplyInspector(true, target); if (target.tagName === 'SELECT') this._spRenderInspector(); return; }
                if (id.startsWith('sp-weather-')) {
                    if (id === 'sp-weather-provider') this._spWeatherProviderChanged();
                    if (checked && (id === 'sp-weather-clear-key' || id === 'sp-weather-enabled')) {
                        setField(id === 'sp-weather-clear-key' ? 'sp-weather-enabled' : 'sp-weather-clear-key', false, 'checked');
                    }
                    model.weatherDirty = true;
                    this._spWeatherStatus(model.weatherStatus);
                    this._spRenderDirtyState(); return;
                }
                if (id === 'sp-rotation') {
                    var angle = Number(value);
                    if (!model.preview && [0,90,180,270].includes(angle)) this._spMutate(() => { this._spCurrentPage().rotation = angle; });
                    return;
                }
                if (id === 'sp-layout-template') {
                    if (this._spPageLocked()) { this._spRenderSettings(); return; }
                    this._spMutate(() => { var page = this._spCurrentPage(); page.layoutId = value; this._spLayoutTemplatePage(page); });
                    return;
                }
                var settingMap = {
                    'sp-display-ref': 'displayRef', 'sp-theme-id': 'themeId',
                    'sp-idle-sleep': 'idleSleepSeconds', 'sp-allow-restart': 'allowSystemRestart',
                    'sp-touch-beep': 'touchBeepEnabled', 'sp-confirm-idle': 'controlConfirmIdleSeconds'
                };
                if (id === 'sp-background-id') {
                    this._spMutate(function(config) { config.settings.background.presetId = value; });
                } else if (settingMap[id]) {
                    var key = settingMap[id];
                    var setting = target.type === 'checkbox' ? checked : value;
                    if (key === 'idleSleepSeconds' || key === 'controlConfirmIdleSeconds') setting = Number(setting);
                    this._spMutate((config) => {
                        if (key !== 'displayRef') {
                            config.settings[key] = setting;
                            return;
                        }
                        config.displayRef = setting || null;
                        const params = helpers.displayParams(model, config.displayRef);
                        const width = Number(params?.width), height = Number(params?.height);
                        if (width > 0 && height > 0) {
                            for (const page of config.pages) {
                                page.canvas = { width, height };
                                page.rotation = rotationDegrees(params.rotation);
                            }
                        }
                        for (const page of config.pages) {
                            if (page.layoutMode === 'template') this._spLayoutTemplatePage(page);
                        }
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
            root.addEventListener('submit', (event) => {
                if (event.target.id === 'sp-inspector-form') {
                    event.preventDefault();
                    if (!this._spEnsureModel().preview) this._spApplyInspector();
                }
            });
            // Use one gesture for mouse, pen and touch. Native drag would
            // cancel the pointer stream and could also fire a second drop.
            root.addEventListener('dragstart', e => {
                if (e.target.closest('[data-sp-add]')) e.preventDefault();
            });
            root.addEventListener('pointerdown', event => {
                const model = this._spEnsureModel();
                // Ignore the click synthesized after a drag, never the user's next gesture.
                if (event.isPrimary) model.suppressClickUntil = 0;
                if (model.preview) return;
                const pin = event.target.closest('[data-sp-pin]');
                if (pin) return this._spOrderPointerDown(event, 'nav', pin);
                const tab = event.target.closest('.sp-page-tab[data-page-id]');
                if (tab) return this._spOrderPointerDown(event, 'page', tab);
                const tool = event.target.closest('[data-sp-add]:enabled');
                if (tool && (event.pointerType === 'mouse' || event.target.closest('.sp-icon')))
                    this._spOrderPointerDown(event, 'tool', tool);
            });
            var canvas = screenElement('sp-editor-canvas');
            if (canvas) {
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
                const model = this._spEnsureModel();
                if (model.preview || model.pointer) {
                    if (event.key === 'Escape') this._spCancelInteraction();
                    return;
                }
                if (event.key === 'Escape' && model.orderPointer) { event.preventDefault(); this._spOrderPointerUp({ type: 'pointercancel' }); return; }
                if (event.key === 'Escape') { this._spShowInspector(false); root.querySelector('.sp-more')?.removeAttribute('open'); }
                if (event.target.matches('input, textarea, select, [contenteditable]') || model.orderPointer || event.defaultPrevented) return;
                if (event.key === 'Delete') { event.preventDefault(); this._spDeleteCard(); return; }
                if (!event.ctrlKey && !event.metaKey) return;
                const key = event.key.toLowerCase();
                if (!['c','v','y','z'].includes(key)) return;
                event.preventDefault();
                if (key === 'c') this._spCopy();
                else if (key === 'v') this._spPaste();
                else if (key === 'z' && !event.shiftKey) this._spUndo();
                else this._spRedo();
            });
        },

        _spSupportedTemplate(page) {
            page.cards = page.cards.filter((card) => !SYSTEM_ACTION_KINDS.includes(card.kind) || this._spSystemActionSupport(card.kind) !== false);
            return page;
        },

        async _spGenerateThreeScreenTemplate(four = false) {
            var model = this._spEnsureModel(), baseline = model.config, loadId = model.loadId;
            var limits = this._spLimits(), current = this._spCurrentPage(), config;
            if (limits.maxPages < 4 || limits.maxCards < 5) return this._spSetMessage('资源不足，请单页添加', 'error');
    // @device-only
            if (four) {
                if (!model.capabilities.fourPageTemplate || model.saving) return;
                try {
                    var response = await apiGet('/api/screen-panel/config', { preset: 1 });
                    if (!response?.success || response.data?.config?.pages?.length !== 4) throw new Error();
                    config = normalizeConfig(response.data.config);
                } catch (_) {
                    if (loadId === model.loadId) this._spSetMessage('四页模板读取失败', 'error');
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
                message: config.pages.map(page => page.title).join(' · ') + '\n替换当前布局草稿，可撤销。电机需重新绑定，保存生效。',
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
            if (model.config.pages.length >= limits.maxPages) { this._spSetMessage('页面已达上限', 'error'); return; }
            var motor = template === 'motor';
            if ((motor || template === 'voice-chat') && !this._spSystemActionSupport(template)) return this._spSetMessage(this._spSystemActionReason(template), 'error');
            var id = safeId('page');
            var currentPage = this._spCurrentPage();
            var newPage = helpers.buildPageTemplate(template, model.config, model.choices,
                this._spReferenceSize(currentPage), currentPage.rotation || 0, id);
            this._spSupportedTemplate(newPage);
            if (newPage.cards.length > limits.maxCardsPerPage || cardCount(model.config) + newPage.cards.length > limits.maxCards) {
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
            if (cardCount(model.config) >= limits.maxCards || page.cards.length >= limits.maxCardsPerPage) {
                this._spSetMessage('组件超限，请添加空白页', 'error');
                return;
            }
            if (!Object.hasOwn(CARD_DEFAULTS, kind)) return;
            if (kind === 'restart' && model.config.settings.allowSystemRestart !== true) {
                this._spOpenProperties('global');
                this._spSetMessage('请先允许从屏幕重启设备', 'error');
                return;
            }
            var systemSupport = kind === 'motor' || SYSTEM_ACTION_KINDS.includes(kind) ? this._spSystemActionSupport(kind) : null;
            if (systemSupport === false) {
                this._spSetMessage(this._spSystemActionReason(kind), 'error');
                return;
            }
            var historyRequired = kind === 'line' && model.historyConfig?.enabled !== true;
            const card = {
                id: safeId('card'), kind: kind, sourceRef: '', controlRef: '', targetPageId: '',
                unit: '', ...numbers, initialValue: 0,
                confirm: false, ...clone(CARD_DEFAULTS[kind])
            };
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
                    this._spSetLayoutError('空间不足，请缩小组件');
                    return;
                }
            }
            this._spSetLayoutError('');
            this._spMutate(() => {
                if (voice || dropped) page.layoutMode = 'canvas';
                page.cards.push(card);
                if (page.layoutMode === 'template') this._spLayoutTemplatePage(page);
                model.selectedCardId = card.id; model.propertyMode = 'component';
            });
            this._spOpenProperties(false);
            this._spSetMessage(historyRequired ?
                '保存后启用记录，无线信号除外' : '已添加“' + card.title + '”', historyRequired ? 'error' : 'success');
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
            if (input?.type === 'number' && (input.value === '' || !input.validity.valid)) return;
            var model = this._spEnsureModel(), before = clone(model.config), oldSize = card.size;
            var get = screenElement;
            var barRefs = [];
            if (card.kind === 'bar') {
                barRefs = seriesInputs.map(id => get(id)?.value).filter(Boolean);
                if ((barRefs.length && !get('sp-card-source')?.value) || new Set(barRefs).size !== barRefs.length ||
                    !helpers._spValidSeries(model.choices, barRefs, true)) {
                    this._spSetMessage('请选择不重复的同单位数值来源', 'error');
                    return;
                }
            }
            {
                card.title = String(get('sp-card-title')?.value || CARD_LABELS[card.kind]).trim().slice(0, 64);
                if (card.kind !== 'weather') card.sourceRef = get('sp-card-source')?.value || '';
                if (card.kind === 'bar') card.sourceRefs = barRefs.length > 1 ? barRefs : [];
                /* ext:chassis:start */
                const driveLabel = model.choices.find(item => choiceRef(item) === 'robot.hold')?.label;
                if (card.controlRef === 'robot.hold' && get('sp-card-control')?.value !== card.controlRef &&
                    card.title === driveLabel) card.title = CARD_LABELS[card.kind];
                /* ext:chassis:end */
                card.controlRef = get('sp-card-control')?.value || '';
                card.targetPageId = get('sp-card-target-page')?.value || '';
                var display = get('sp-card-display');
                if (card.kind === 'page-link') {
                    if (display?.selectedIndex >= 0) card.iconId = display.value;
                } else if (card.kind === 'control') {
                    card.display = helpers._spControlDisplay(model.choices, card.controlRef) || display?.value || card.display;
                }
                if (card.kind === 'motor') motorFields.forEach(function(pair) { card[pair[1]] = Number(get('sp-motor-' + pair[0]).value); });
                card.unit = String(get('sp-card-unit')?.value || '').trim().slice(0, 16);
                for (var key of Object.keys(numbers)) card[key] = finiteNumber(get('sp-card-' + key)?.value, numbers[key]);
                card.precision = clamp(card.precision, 0, 6);
                card.initialValue = finiteNumber(get('sp-card-initial')?.value, card.min);
                card.size = get('sp-card-size')?.value || card.size || CARD_DEFAULTS[card.kind].size;
                if (card.kind === 'control' && card.display === 'number' && card.size === 'small') card.size = 'large';
                card.confirm = get('sp-card-confirm')?.checked === true;
                /* ext:chassis:start */
                if (card.kind === 'control' && card.controlRef === 'robot.hold' && driveLabel) {
                    // Persist the device's fixed identification label even in a translated editor.
                    card.title = driveLabel;
                    card.display = 'action';
                    card.confirm = true;
                }
                /* ext:chassis:end */
                if (card.size !== oldSize) {
                    var rect = this._spPresetRect(card, page);
                    if (card.editorLocked || !this._spCanPlace(page, card, rect)) {
                        model.config = before;
                        this._spSetLayoutError('检查位置锁和空间'); return;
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
                this._spRenderPreview();
                showLayoutMode(page);
                renderValidation(this, model.config, true);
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
            if (page.cards.length > 0 && !await FBConfirm({ message: '按模板排版并保留绑定？' })) return;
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
            this._spSetMessage('已恢复设备配置', 'success');
            this._spRenderAll();
        },

    // @device-only
        _spLoadVisibleHistories(page) {
            var model = this._spEnsureModel(), loadId = model.loadId, deviceMac = model.deviceMac;
            var active = () => model === this._spModel && model.loadId === loadId && model.deviceMac === deviceMac;
            if (document.visibilityState === 'hidden') return;
            for (const { kind, sourceRef: ref } of page.cards) {
                if (kind !== 'line' || !ref || ref === 'system.wifiRssi') continue;
                const previous = model.histories[ref];
                if (previous && (previous.loading ? previous.loadId === loadId : Date.now() - previous.loadedAt < 8000)) continue;
                const request = { ...previous || { points: [] }, loading: true, loadId };
                model.histories[ref] = request;
                freshGetter()('/api/periph-exec/history', { sourceRef: ref }).then(response => response?.success && response.data, () => null).then(data => {
                    if (!active() || model.histories[ref] !== request) return;
                    var entry = model.histories[ref] = { ...data || { ...request, loading: false, stale: true }, loadedAt: Date.now() };
                    if (!idle(this, model)) return;
                    // Only the paint is shared. A newer request replaces its entry before the frame.
                    var frame = model.historyFrame;
                    if (frame && frame.loadId === loadId) return frame.items.add(entry);
                    frame = model.historyFrame = { loadId, items: new Set([entry]) };
                    frame.id = requestAnimationFrame(() => {
                        if (model.historyFrame !== frame) return;
                        model.historyFrame = null;
                        if (!active() || !idle(this, model)) return;
                        var current = this._spCurrentPage();
                        if (current?.cards.some(item => item.kind === 'line' && frame.items.has(model.histories[item.sourceRef]))) {
                            this._spRenderSurface(screenElement('sp-editor-canvas'), current, !model.preview, model.config, true);
                        }
                    });
                });
            }
        },

        _spConflictMessage(revision) {
            var version = revision === undefined ? '' : '（版本 ' + revision + '）';
            this._spSetMessage('设备配置已更新' + version + '，草稿冲突，请导出后刷新核对', 'error');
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
            model.application = { ...state.application || state.panel };
            if (state.appliedRevision !== undefined) model.application.appliedRevision = state.appliedRevision;
            if (state.capabilities) model.capabilities = state.capabilities;
        },

        async _spRefreshState(notify) {
            const model = this._spEnsureModel();
            if (notify) Object.values(model.histories).forEach(item => { item.loadedAt = 0; });
            // A manual refresh can join a pending poll and still receive its result message.
            if (model.stateRequest) {
                if (notify) model.stateRequest.notify = true;
                return;
            }
            const request = model.stateRequest = { notify };
            const active = () => this._spModel === model && request === model.stateRequest;
            try {
                if (model.weatherStatus) {
                    this._spWeatherStatus(model.weatherStatus);
                    this._spRefreshWeather(true);
                }
                const response = await freshGetter()('/api/screen-panel/state');
                if (!active()) return null;
                if (!response?.success || !response.data) throw new Error('状态不可用');
                model.state = response.data;
                const compactSupport = model.capabilities?.compactNavigation;
                this._spReadApplication(response.data);
                if (this.currentPage === 'screen-panel' && document.visibilityState !== 'hidden') {
                    const unchanged = compactSupport === model.capabilities?.compactNavigation;
                    if (!unchanged) this._spRenderSettings();
                    this._spRenderPreview(unchanged);
                    this._spApplyStatus();
                    this._spRenderSystemCapabilities();
                }
                if (request.notify) this._spSetMessage('状态已刷新', 'success');
                return response;
            } catch (error) {
                if (!active()) return null;
                if (model.state.clock) model.state.clock.quality = 'offline';
                if (!error?._pageAborted) {
                    if (idle(this, model)) this._spRenderPreview(true);
                    if (request.notify) this._spSetMessage('刷新失败，保留旧数据', 'error');
                }
                return null;
            } finally {
                if (active()) model.stateRequest = null;
            }
        },

    // @end-device
        _spExportConfig(single) {
            var model = this._spEnsureModel();
            const config = sanitizeConfig(model.config, model.choices);
            const envelope = single ? { schemaVersion: 1, pageTemplate: config.pages.find(p => p.id === model.selectedPageId) } :
                layoutEnvelope(config, model.revision);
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
                if (!parsed || typeof parsed !== 'object') throw new Error('JSON 对象无效');
                if (parsed.storageVersion !== undefined && Number(parsed.storageVersion) !== 1) throw new Error('不支持的存储版本');
                var rawConfig = parsed.config && typeof parsed.config === 'object' ? parsed.config : parsed;
                if (Number(rawConfig.schemaVersion || 1) !== 1) throw new Error('布局版本不支持');
                var added = parsed.pageTemplate;
                if (added !== undefined) {
                    if (!added || parsed !== rawConfig || parsed.pages !== undefined || !Array.isArray(added.cards))
                        throw new Error('单页格式无效');
                    rawConfig = { pages: [added] };
                }
                if (!Array.isArray(rawConfig.pages) || rawConfig.pages.length === 0) throw new Error('至少保留一个页面');
                rawConfig.pages.forEach(function(page) {
                    if (!page || !Array.isArray(page.cards)) throw new Error('页面组件格式无效');
                    page.cards.forEach(function(card) {
                        if (!isSupportedCardInput(card)) throw new Error('组件类型不支持');
                    });
                });
                if (added) {
                    var limits = this._spLimits();
                    if (owner.config.pages.length >= limits.maxPages || added.cards.length > limits.maxCardsPerPage ||
                        cardCount(owner.config) + added.cards.length > limits.maxCards)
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
/* jc-still:start */                for (const kind of ['jc-snapshot','voice-chat']) {
                    if (!this._spSystemActionSupport(kind) &&
                        clean.pages.some(page => page.cards.some(card => card.kind === kind)))
                        throw new Error('当前设备不支持' + (kind === 'jc-snapshot' ? '本机拍照' : ' AI 语音'));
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
                if (active()) this._spSetMessage('导入失败：' + (error?.message || '文件格式无效'), 'error');
                return false;
            }).finally(function() {
                if (input) input.value = '';
            });
        },

    // @device-only
        _spStartStatePolling() {
            var model = this._spEnsureModel();
            if (model.stateTimer) clearInterval(model.stateTimer);
            const timer = model.stateTimer = setInterval(() => {
                if (model.stateTimer === timer && idle(this, model)) this._spRefreshState(false);
            }, 8000);
        },

        _spStopStatePolling() {
            var model = this._spEnsureModel();
            /* jc-still:start */model.stopJcMonitor?.();/* jc-still:end */
            model.loadId = (model.loadId || 0) + 1;
            if (model.historyFrame) cancelAnimationFrame(model.historyFrame.id);
            model.historyFrame = null;
            this._spCancelInteraction(true);
            this._spOrderPointerUp({ type: 'pointercancel' });
            model.weatherDirty = false;
            if (model.stateTimer) clearInterval(model.stateTimer);
            model.stateTimer = model.stateRequest = null;
        },

        async _spLoadAllChoices(getter) {
            const model = this._spEnsureModel(), loadId = model.loadId;
            const choices = new Map();
            let capabilities = {};
            for (let page = 1; page <= 8; page++) {
                const response = await getter('/api/screen-panel/choices', { kind: 'all', page, pageSize: 50, q: '' });
                const data = response?.data || {};
                if (page === 1 && data.capabilities && typeof data.capabilities === 'object') capabilities = data.capabilities;
                for (const item of unwrapList(response)) {
                    const ref = choiceRef(item);
                    if (ref && !choices.has(ref)) choices.set(ref, item);
                }
                if (data.hasMore !== true || loadId !== model.loadId || model !== this._spModel) break;
            }
            return { items: Array.from(choices.values()), capabilities };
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
                    var error = new Error(result?.error || result?.message || '保存失败');
                    error.status = result?.code; error.data = result; throw error;
                }
                return result;
            }
            const readConfig = async () => checked(await freshGetter()('/api/screen-panel/config', { photo: 1, _t: Date.now() }));
            const postConfig = async () => checked(await apiPostJson('/api/screen-panel/config', { expectedRevision, config: cleanConfig }));
            try {
                try {
                    response = await postConfig();
                } catch (error) {
                    if (!active() || !error || error.status !== 409) throw error;
                    var latest = await readConfig();
                    if (!active()) return false;
                    var current = latest.data;
                    if (!current?.config || !Number.isInteger(current.revision) || current.revision < 1) throw error;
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
                    response = helpers.configEqual(cleanConfig, remoteConfig) ? latest : await postConfig();
                }
                if (!active()) return false;
                var data = response.data || {};
                var saved = data.config && sanitizeConfig(data.config, model.choices);
                if (!saved || helpers.hasScreenStyle(baseConfig) || helpers.hasScreenStyle(cleanConfig) ||
                    baseConfig.settings.compactNavigation === true || cleanConfig.settings.compactNavigation === true) {
                    var result = (await readConfig()).data;
                    if (!active()) return false;
                    const mismatch = '布局回读不一致，已保留草稿';
                    if (!result?.config || result.persisted === false || !Number.isInteger(data.revision) ||
                        data.revision < 1 || result.revision !== data.revision) throw new Error(mismatch);
                    var verified = sanitizeConfig(result.config, model.choices);
                    if (saved && !helpers.configEqual(saved, verified)) throw new Error(mismatch);
                    // The firmware can add a binding fingerprint when a rule is first linked.
                    cleanConfig.pages.forEach((page, i) => page.cards.forEach((card, j) => {
                        var actual = verified.pages[i]?.cards[j];
                        if (card.controlRef && !card.bindingFingerprint && actual?.bindingFingerprint) card.bindingFingerprint = actual.bindingFingerprint;
                    }));
                    if (!helpers.configEqual(cleanConfig, verified)) throw new Error(mismatch);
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
                this._spSetMessage(model.dirty ? '已保存，另有新草稿' : data.application?.pendingRestart ? '已保存，重启后生效' : '已保存', 'success');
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
            // The initial batch already reads state. Invalidate old polls and hold new ones until it settles.
            model.stateRequest = {};
            this._spSetupEvents();
            this._spSetMessage('');
            var getter = options.noCache === true ? freshGetter() : apiGet;
            var requests = [
                getter('/api/screen-panel/config', { photo: 1 }),
                this._spLoadAllChoices(getter),
                getter('/api/peripherals', { page: 1, pageSize: 50 }),
                getter('/api/screen-panel/state'),
                getter('/api/periph-exec/history/config'),
                getter('/api/screen-panel/weather'),
                freshGetter()('/api/network/status', { _t: Date.now() })
            ];
            return Promise.allSettled(requests).then((results) => {
                if (loadId !== model.loadId) return null;
                model.stateRequest = null;
                // Only the layout is required. Rejected optional reads have no value.
                const [configResponse, choices, devices, state, history, weather, identity] =
                    results.map(result => result.status === 'fulfilled' ? result.value : null);
                if (!configResponse?.data || configResponse.success === false) {
                    throw results[0].reason || new Error('屏幕配置不可用');
                }
                var payload = configResponse.data;
                var serverConfig = normalizeConfig(payload.config || null);
                var mac = identity?.success !== false && identity?.data ? String(identity.data.macAddress || '').toUpperCase() : '';
                if (!/^(?:[0-9A-F]{2}:){5}[0-9A-F]{2}$/.test(mac) || /^(00:){5}00$|^(FF:){5}FF$/.test(mac)) mac = '';
                var sameDevice = !!mac && model.deviceMac === mac;
                const preserve = options.preserveDraft !== false;
                var keepSelection = sameDevice && preserve && model.loaded;
                if (!sameDevice) {
                    model.cardClipboard = null;
                    model.histories = {};
                    cancelDraftTimer(model);
                    model.historyDirty = model.weatherDirty = false;
                    model.recoverableDraft = null;
                }
                model.deviceMac = mac;
                var keepDraft = keepSelection && model.dirty;
                if (!keepDraft) model.revision = finiteNumber(payload.revision, 0);
                model.persisted = payload.persisted !== false && !!payload.config && model.revision > 0;
                model.capabilities = payload.capabilities || {};
                model.application = payload.application || {};
                // The server layout is already normalized. Only create a wire
                // projection for a pending merge, and reuse it for dirty tracking.
                const remote = keepDraft && sanitizeConfig(serverConfig, model.choices);
                model.configConflict = null;
                if (keepDraft) {
                    const merged = helpers.mergeConfig(sanitizeConfig(model.savedConfig, model.choices),
                        sanitizeConfig(model.config, model.choices), remote);
                    if (merged.conflicts.length) {
                        model.configConflict = { revision: payload.revision, config: clone(serverConfig), paths: merged.conflicts };
                    } else {
                        model.config = normalizeConfig(merged.config);
                        model.revision = finiteNumber(payload.revision, model.revision);
                    }
                } else model.config = serverConfig;
                if (!model.configConflict) model.savedConfig = clone(serverConfig);
                // An open draft already took part in the merge. Offering it again
                // would pair the new device layout with the old, conflicted revision.
                const restored = preserve && !keepDraft && !model.historyDirty
                    ? this._spRestoreDraft(serverConfig, model.revision) : null;
                model.recoverableDraft = restored;
                model.dirty = !!keepDraft && !helpers.configEqual(sanitizeConfig(model.config, model.choices), remote);
                if (!keepSelection) {
                    model.selectedPageId = restored && model.config.pages.some(page => page.id === restored.selectedPageId)
                        ? restored.selectedPageId : model.config.settings.homePageId || model.config.pages[0].id;
                    model.selectedCardId = restored?.selectedCardId || '';
                }
                model.choices = Array.isArray(choices?.items) ? choices.items : [];
                model.choiceCapabilities = choices?.capabilities || {};
                var peripherals = unwrapList(devices);
                var capabilityDisplays = Array.isArray(model.capabilities.displays) ? model.capabilities.displays : [];
                model.displays = peripherals.filter(isDisplayPeripheral).concat(capabilityDisplays.filter(function(candidate) {
                    return !peripherals.some(item => String(item.id) === String(candidate.id || candidate.ref));
                }));
                if (state?.success) {
                    model.state = state.data || { items: {} };
                    this._spReadApplication(model.state);
                }
                if (history?.success && history.data) {
                    if (!model.historyDirty || !preserve) {
                        model.historyConfig = history.data.config || null;
                        model.historyDraft = clone(model.historyConfig);
                        model.historyDirty = false;
                    }
                    model.historyStatus = history.data.status || null;
                } else {
                    model.historyConfig = null;
                    model.historyStatus = null;
                }
                if (!model.weatherDirty || !preserve) {
                    model.weather = weather?.success ? weather.data : null;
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
                screenElement('sp-draft-recovery')?.classList.toggle('fb-hidden', !restored);
                return payload;
            }).catch((error) => {
                if (loadId !== model.loadId) return null;
                if (!error?._pageAborted) {
                    this._spSetMessage('读取配置失败：' + (error?.message || '设备暂不可用'), 'error');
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
        /* jc-still:start */AppState._spModel?.stopJcMonitor?.();/* jc-still:end */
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
