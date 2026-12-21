/**
 * Browser-only screen layout tools. Rectangles are stored in logical device
 * coordinates. Rotate them before mapping pointer pixels into the area above
 * the footer, then undo that rotation before checking the proposed change.
 */
(function() {
    if (typeof AppState === 'undefined') return;
    var h = AppState._screenPanelModelHelpers;
    var edge = 8;
    // Share one set of line drawings across the library, page list and canvas.
    // Paths are local constants, never values supplied by a layout or sensor.
    var paths = {
        home: 'M4 10l8-7 8 7v10h-6v-7h-4v7H4z',
        more: 'M4 12h1m6 0h2m6 0h1',
        page: 'M4 4h16v16H4zM4 10h16M10 10v10',
        data: 'M9 14V5a3 3 0 1 1 6 0v9a5 5 0 1 1-6 0M12 11v7M18 5h2M18 9h2',
        clock: 'M21 12a9 9 0 1 1-18 0 9 9 0 1 1 18 0M12 7v5l4 2',
        line: 'M3 4v16h18M6 15l5-6 4 3 6-7',
        status: 'M3 8q9-8 18 0M6 12q6-6 12 0M9 16q3-3 6 0M12 19v.1',
        'voice-chat': 'M9 12V6a3 3 0 0 1 6 0v6a3 3 0 0 1-6 0M5 10v2a7 7 0 0 0 14 0v-2M12 19v3',
        motor: 'M3 7h14v10H3zM7 7V4h6v3M17 10h4v4h-4M6 17v2M14 17v2M7 11v2M11 11v2',
        'page-link': 'M4 12h15m-6-6 6 6-6 6',
        'local-audio': 'M4 10v4m4-8v12m4-15v18m4-15v12m4-8v4',
        control: 'M8 6h8a6 6 0 0 1 0 12H8A6 6 0 0 1 8 6M8 10a2 2 0 1 1 0 4 2 2 0 1 1 0-4',
        gauge: 'M3 17a10 10 0 1 1 18 0H3M12 15l5-6',
        bar: 'M4 19v-7h3v7zM11 19V5h3v14zM18 19V9h3v10z',
        weather: 'M7 18a4 4 0 0 1 0-8 6 6 0 0 1 12 1 4 4 0 0 1 0 7z',
        execute: 'M6 4l14 8-14 8z',
        brightness: 'M16 12a4 4 0 1 1-8 0 4 4 0 1 1 8 0M2 12h2m16 0h2M12 2v2m0 16v2M5 5l1 1m12 12 1 1M5 19l1-1M18 6l1-1',
        sleep: 'M10 3a9 9 0 1 0 11 11A9 9 0 0 1 10 3',
        buzzer: 'M3 9h4l6-5v16l-6-5H3zM16 9q3 3 0 6M19 6q6 6 0 12',
        'confirm-idle': 'M3 12l6 6L21 5',
        restart: 'M4 9a9 9 0 1 1 0 6M4 4v5h5',
        settings: 'M3 6h8m6 0h4M3 17h3m6 0h9M11 3h6v6h-6zM6 14h6v6H6z'
    };
    paths['sleep-time'] = paths.clock;
    paths['touch-beep'] = paths.buzzer;
    paths.volume = paths.buzzer;
    var recommended = {
        clock: [208, 144], data: [152, 144], line: [224, 152], status: [176, 72],
        'page-link': [176, 72], 'voice-chat': [344, 320], motor: [320, 384]
    };
    function screenElement(id) { return document.getElementById(id); }
    function scale(output) { return 1 - Math.min(.3, 72 / output.height); }
    function grid(model) { return model.freePixels ? 1 : edge; }
    function same(a, b) { return a.x === b.x && a.y === b.y && a.w === b.w && a.h === b.h; }
    function notice(message) {
        var el = screenElement('sp-canvas-notice');
        if (el) el.textContent = message;
    }
    function position(rect) {
        return '位置 ' + rect.x + '，' + rect.y + ' · 尺寸 ' + rect.w + ' × ' + rect.h;
    }
    function fit(rect, size) {
        rect.x = h.clamp(rect.x, edge, size.width - edge - rect.w);
        rect.y = h.clamp(rect.y, edge, size.height - edge - rect.h);
        return rect;
    }
    function minimum(card, size) {
        var min = h.minimumCardSize(card);
        // Keep small displays and existing compact voice buttons editable.
        var target = recommended[card.kind];
        if (target && size.width >= 480 && size.height >= 480 &&
            !(card.kind === 'voice-chat' && card.rect && card.rect.h < 148)) {
            return { w: target[0], h: target[1] };
        }
        return min;
    }
    function writeRect(rect) {
        ['x', 'y', 'w', 'h'].forEach(function(key) {
            var input = screenElement('sp-card-' + key);
            if (input) input.value = rect[key];
        });
    }

    var methods = {
        _spIcon(kind) {
            return '<svg class="sp-icon" viewBox="0 0 24 24" aria-hidden="true"><path d="' +
                (paths[kind] || paths.page) + '"/></svg>';
        },

        _spPageIcon(page, config) {
            if (page.id === '__more__') return this._spIcon('more');
            var kinds = page.cards.map(card => card.kind);
            var primary = ['voice-chat', 'motor', 'local-audio'].find(kind => kinds.includes(kind));
            if (primary) return this._spIcon(primary);
            if (page.id === config.settings.homePageId) return this._spIcon('home');
            if (kinds.includes('line')) return this._spIcon('line');
            return this._spIcon(kinds.some(kind => h.SYSTEM_ACTION_KINDS.includes(kind)) ? 'settings' : 'page');
        },

        _spMountInspector() {
            var host = screenElement('sp-component-inspector');
            if (host && !host.children.length) host.innerHTML = " <div id=\"sp-inspector-empty\" class=\"sp-inspector-empty\">选择画布组件设置属性</div> <form id=\"sp-inspector-form\" class=\"fb-hidden\" novalidate> <div class=\"sp-inspector-heading\"> <div><span id=\"sp-inspector-kind\" class=\"fb-tag fb-tag-primary\">组件</span></div> <button id=\"sp-card-delete\" type=\"button\" class=\"fb-btn fb-btn-sm fb-text-danger\">删除</button> </div> <label class=\"sp-field-stack\">名称 <input id=\"sp-card-title\" type=\"text\" maxlength=\"64\" autocomplete=\"off\"> </label> <label id=\"sp-source-field\" class=\"sp-field-stack\">数据来源 <select id=\"sp-card-source\"></select> </label> <div id=\"sp-bar-sources-field\" class=\"sp-field-stack fb-hidden\"> <label>对比来源 2<select id=\"sp-card-source-1\"></select></label> <label>对比来源 3<select id=\"sp-card-source-2\"></select></label> <label>对比来源 4<select id=\"sp-card-source-3\"></select></label> </div> <label id=\"sp-control-field\" class=\"sp-field-stack fb-hidden\">控制来源 <select id=\"sp-card-control\"></select> </label> <label id=\"sp-page-link-field\" class=\"sp-field-stack fb-hidden\">目标页面 <select id=\"sp-card-target-page\"></select> </label>  <label id=\"sp-display-field\" class=\"sp-field-stack\">显示形式 <select id=\"sp-card-display\"></select> </label> <div id=\"sp-motor-fields\" class=\"sp-inspector-grid fb-hidden\"> <label>初始速度<input id=\"sp-motor-speed\" type=\"number\" min=\"0\" max=\"65535\" value=\"50\"></label> <label>初始脉冲<input id=\"sp-motor-pulse\" type=\"number\" min=\"0\" max=\"65535\" value=\"1600\"></label> <label>速度步长<input id=\"sp-motor-speed-step\" type=\"number\" min=\"1\" max=\"65535\" value=\"1\"></label> <label>脉冲步长<input id=\"sp-motor-pulse-step\" type=\"number\" min=\"1\" max=\"65535\" value=\"100\"></label> </div> <div id=\"sp-numeric-fields\" class=\"sp-inspector-grid\"> <label>单位<input id=\"sp-card-unit\" type=\"text\" maxlength=\"16\"></label> <label>小数位<input id=\"sp-card-precision\" type=\"number\" min=\"0\" max=\"6\" value=\"1\"></label> <label>下限<input id=\"sp-card-min\" type=\"number\" step=\"any\" value=\"0\"></label> <label>上限<input id=\"sp-card-max\" type=\"number\" step=\"any\" value=\"100\"></label> <label id=\"sp-card-step-field\" class=\"fb-hidden\">步长<input id=\"sp-card-step\" type=\"number\" step=\"any\" value=\"1\"></label> <label id=\"sp-card-initial-field\" class=\"fb-hidden\">初始值<input id=\"sp-card-initial\" type=\"number\" step=\"any\" value=\"0\"></label> </div> <label id=\"sp-size-field\" class=\"sp-field-stack\">尺寸 <select id=\"sp-card-size\"><option value=\"small\">小</option><option value=\"wide\">宽</option><option value=\"large\">大</option></select> </label> <label id=\"sp-confirm-field\" class=\"sp-checkbox fb-hidden\"><input id=\"sp-card-confirm\" type=\"checkbox\">执行前确认</label> </form>";
            if (host && !screenElement('sp-card-x')) {
                host.querySelector('form').insertAdjacentHTML('beforeend', '<fieldset class="sp-geometry"><legend>位置与尺寸 · px</legend><div class="sp-inspector-grid">' + [['x', '横向位置'], ['y', '纵向位置'], ['w', '宽度'], ['h', '高度']].map(function(pair) {
                    return '<label>' + pair[1] + '<input id="sp-card-' + pair[0] + '" type="number" min="' + (pair[0] === 'x' || pair[0] === 'y' ? '0' : '1') + '" step="1"></label>';
                }).join('') + '</div></fieldset>');
            }
            this._spRenderInspector();
        },

        _spShowInspector(open, section) {
            var model = this._spEnsureModel();
            var inspector = screenElement('sp-inspector');
            if (!inspector) return;
            if (section) model.toolSection = section.dataset.spSection;
            inspector.classList.toggle('is-open', open);
            var mobile = screenElement('sp-mobile-properties');
            document.querySelectorAll('[data-sp-section]').forEach(function(button) {
                button.classList.toggle('active', !(open && mobile?.offsetWidth) &&
                    button.dataset.spSection === (model.toolSection || 'sp-page-tools'));
            });
        },

        _spRenderCanvasTools() {
            var model = this._spEnsureModel(), page = this._spCurrentPage();
            var canvas = screenElement('sp-editor-canvas');
            var output = h.rotatedSize(this._spReferenceSize(page), page.rotation);
            canvas.style.setProperty('--sp-grid-x', (800 / output.width) + '%');
            canvas.style.setProperty('--sp-grid-y', (800 * scale(output) / output.height) + '%');
            canvas.classList.toggle('is-grid-snapped', !model.preview && !model.freePixels && page.layoutMode === 'canvas');
            ['sp-grid-snap', 'sp-grid-switch'].forEach(function(id) {
                screenElement(id).setAttribute('aria-pressed', String(!model.freePixels));
            });
            var toggle = screenElement('sp-preview-toggle');
            toggle.setAttribute('aria-pressed', String(!!model.preview));
            toggle.textContent = model.preview ? '退出预览' : '屏幕预览';
            screenElement('sp-config').classList.toggle('is-preview', !!model.preview);
            var card = this._spCurrentCard();
            notice(model.preview ? '预览仅可切换页面，不会执行操作' : page.layoutMode === 'template' ?
                '模板排版 · 拖动调整顺序' : card && card.editorLocked ? '位置已锁定 · 仅本次编辑有效' :
                card && card.rect ? position(card.rect) : '拖动组件排版 · 边距 8 px');
        },

        _spRenderGeometry(card) {
            var tools = screenElement('sp-geometry');
            if (!tools) return;
            var page = this._spCurrentPage();
            tools.classList.toggle('fb-hidden', !card || page.layoutMode !== 'canvas');
            if (!card) return;
            var locked = !!card.editorLocked, min = minimum(card, this._spReferenceSize(page));
            var lock = screenElement('sp-lock-position');
            lock.setAttribute('aria-pressed', String(locked));
            lock.textContent = locked ? '解除锁定' : '锁定位置';
            lock.title = '仅本次编辑有效，保存或重载后解锁';
            screenElement('sp-minimum').textContent = '最小 ' + min.w + ' × ' + min.h;
            tools.querySelectorAll('[data-sp-align]').forEach(function(button) { button.disabled = locked; });
            ['x', 'y', 'w', 'h', 'size', 'delete'].forEach(function(key) {
                screenElement('sp-card-' + key).disabled = locked;
            });
        },

        _spPageLocked() {
            if (!this._spCurrentPage().cards.some(card => card.editorLocked)) return false;
            this._spSetLayoutError('请先解除组件位置锁定，再重新排版');
            return true;
        },

        _spCanvasClick(event) {
            var model = this._spEnsureModel(), button = event.target.closest('button');
            if (model.pointer || model.orderPointer) return true;
            if (button && button.id === 'sp-preview-toggle') {
                model.preview = !model.preview;
                this._spRenderAll();
                return true;
            }
            if (model.preview) return !event.target.closest('[data-sp-editor-page]');
            if (!button) return false;
            if (button.dataset.spSection) {
                this._spShowInspector(false, button);
                var content = screenElement('screen-panel-page').querySelector('.sp-toolbox-content');
                content.scrollTop = screenElement(button.dataset.spSection).offsetTop;
                if (screenElement('sp-mobile-properties').offsetWidth) button.scrollIntoView({ block: 'start' });
            } else if (button.id === 'sp-mobile-properties') {
                this._spOpenProperties(false);
                button.scrollIntoView({ block: 'start' });
            } else if (button.id === 'sp-grid-switch' || button.id === 'sp-grid-snap') {
                model.freePixels = !model.freePixels;
                this._spRenderCanvasTools();
                notice(model.freePixels ? '已关闭吸附 · 可逐像素移动' : '已开启 8 px 吸附');
            } else if (button.id === 'sp-lock-position' || button.hasAttribute('data-sp-align')) {
                var card = this._spCurrentCard(), page = this._spCurrentPage();
                if (!card || page.layoutMode !== 'canvas') return true;
                this._spSetLayoutError('');
                if (button.id === 'sp-lock-position') {
                    this._spMutate(function() { card.editorLocked = !card.editorLocked; });
                } else if (!card.editorLocked) this._spMoveTo(page, card, Number(button.dataset.spAlign));
            } else return false;
            return true;
        },

        _spCanPlace(page, card, rect) {
            var size = this._spReferenceSize(page), min = h.minimumCardSize(card);
            if (rect.w < min.w || rect.h < min.h || rect.x < edge || rect.y < edge ||
                rect.x + rect.w > size.width - edge || rect.y + rect.h > size.height - edge) return false;
            var padded = { x: rect.x - edge, y: rect.y - edge, w: rect.w + edge * 2, h: rect.h + edge * 2 };
            return !page.cards.some(other => other !== card && (!other.rect || h.rectsOverlap(padded, other.rect)));
        },

        _spPresetRect(card, page) {
            var size = this._spReferenceSize(page), min = minimum(card, size);
            var w = card.size === 'small' ? Math.floor((size.width - 32) / 2) : size.width - 24;
            var height = card.size === 'large' ? Math.floor(size.height * .55) : card.size === 'wide' ? 144 : 104;
            if (card.kind === 'motor' || card.kind === 'voice-chat' && card.size === 'large') {
                w = size.width - 16;
                height = size.height - 16;
            } else if (card.kind === 'voice-chat' && card.size === 'wide') {
                height = Math.max(184, Math.floor(size.height / 2) - 16);
            }
            return fit({
                x: card.rect ? card.rect.x : edge, y: card.rect ? card.rect.y : edge,
                w: h.clamp(w, min.w, size.width - 16), h: h.clamp(height, min.h, size.height - 16)
            }, size);
        },

        _spPlaceCard(page, card, point) {
            var size = this._spReferenceSize(page), min = minimum(card, size);
            var rect = this._spPresetRect(card, page);
            var full = !page.cards.length && (card.kind === 'voice-chat' || card.kind === 'motor');
            if (!full && recommended[card.kind] && size.width >= 480 && size.height >= 480) {
                rect.w = min.w; rect.h = min.h; card.size = 'custom';
            }
            if (point && typeof point === 'object') {
                var step = grid(this._spEnsureModel());
                var output = h.rotatedSize(size, page.rotation), display = h.rotateRect(rect, size, page.rotation);
                display.x = h.snap(point.x - display.w / 2, step);
                display.y = h.snap(point.y - display.h / 2, step);
                rect = h.unrotateRect(fit(display, output), size, page.rotation);
                if (!this._spCanPlace(page, card, rect)) return false;
                card.rect = rect;
                return true;
            }
            // The first available grid position must touch the canvas margin
            // or start just beyond a neighbor. Bound work by the card count.
            var starts = (key, span) => [edge].concat(page.cards.filter(item => item.rect)
                .map(item => edge + edge * Math.ceil((item.rect[key] + item.rect[span]) / edge))).sort((a, b) => a - b);
            var rows = starts('y', 'h'), columns = starts('x', 'w');
            var scan = () => {
                for (var y of rows) {
                    rect.y = y;
                    for (var x of columns) {
                        rect.x = x;
                        if (this._spCanPlace(page, card, rect)) { card.rect = rect; return true; }
                    }
                }
                return false;
            };
            if (scan()) return true;
            // Keep the existing compact voice launcher for click-to-add only.
            if (card.kind !== 'voice-chat') return false;
            card.size = 'small';
            rect = { w: Math.floor((size.width - 32) / 2), h: 104 };
            return scan();
        },

        _spDropComponent(kind, x, y) {
            var model = this._spEnsureModel(), page = this._spCurrentPage();
            if (model.preview || model.pointer || model.orderPointer) return;
            var bounds = screenElement('sp-editor-canvas').getBoundingClientRect();
            var output = h.rotatedSize(this._spReferenceSize(page), page.rotation);
            var contentHeight = bounds.height * scale(output);
            if (y >= bounds.top + contentHeight) {
                this._spSetLayoutError('底部为导航栏，请拖到上方画布'); return;
            }
            this._spAddCard(kind, {
                x: (x - bounds.left) * output.width / Math.max(1, bounds.width),
                y: (y - bounds.top) * output.height / Math.max(1, contentHeight)
            });
        },

        _spEditCoordinate(event) {
            var model = this._spEnsureModel(), input = event.target;
            if (model.preview || model.pointer || model.orderPointer) return true;
            if (!/^sp-card-[xywh]$/.test(input.id)) return false;
            var page = this._spCurrentPage(), card = this._spCurrentCard();
            if (!card || !card.rect || card.editorLocked) return true;
            var key = input.id.slice(-1), size = this._spReferenceSize(page), min = minimum(card, size);
            var rect = h.clone(card.rect), commit = event.type === 'change';
            var value = input.valueAsNumber;
            if (!Number.isFinite(value)) {
                if (commit) { input.value = rect[key]; notice('请输入有效的像素值'); }
                return true;
            }
            var limit = key === 'x' ? size.width - rect.w : key === 'y' ? size.height - rect.h :
                key === 'w' ? size.width : size.height;
            rect[key] = h.clamp(Math.round(value), min[key] || edge, limit - edge);
            // During typing e.g. 2 → 22 → 220, keep the input unchanged.
            if (!commit && rect[key] !== value) {
                notice('有效范围 ' + (min[key] || edge) + ' 至 ' + (limit - edge) + ' px');
                return true;
            }
            fit(rect, size);
            if (!this._spCanPlace(page, card, rect)) {
                if (commit) writeRect(card.rect);
                this._spSetLayoutError('请保留 8 px 间距，已保留上一个可用位置');
                return true;
            }
            this._spSetLayoutError('');
            if (commit) writeRect(rect);
            if (!same(rect, card.rect)) {
                var edit = model.inspectorEdit;
                if (!edit || edit.element !== input || !edit.saved) this._spPushUndo();
                if (edit && edit.element === input) edit.saved = true;
                card.rect = rect; card.size = 'custom'; page.layoutMode = 'canvas';
                writeRect(rect);
                this._spMarkDirty({ render: false });
                this._spRenderCardSize(card);
                this._spRenderGeometry(card);
                this._spRenderCanvasTools();
                this._spRenderPreview();
                document.querySelectorAll('[data-sp-layout-mode]').forEach(function(button) {
                    button.classList.toggle('is-active', button.dataset.spLayoutMode === 'canvas');
                });
            }
            if (commit && value !== rect[key]) notice('已调整到安全范围 · ' + position(rect));
            return true;
        },

        _spMoveTo(page, card, direction, delta) {
            var size = this._spReferenceSize(page), output = h.rotatedSize(size, page.rotation);
            var display = h.rotateRect(card.rect, size, page.rotation);
            var horizontal = direction < 3, key = horizontal ? 'x' : 'y';
            var span = horizontal ? output.width - display.w : output.height - display.h;
            display[key] = delta ? display[key] + delta : [edge, Math.round(span / 2), span - edge][direction % 3];
            var rect = h.unrotateRect(fit(display, output), size, page.rotation);
            if (!this._spCanPlace(page, card, rect)) {
                this._spSetLayoutError('空间不足，请与其他组件保持 8 px 间距'); return;
            }
            this._spSetLayoutError('');
            if (!same(card.rect, rect)) this._spMutate(function() { card.rect = rect; });
        },

        _spCanvasKeydown(event) {
            var model = this._spEnsureModel(), page = this._spCurrentPage();
            if (model.pointer || model.preview || page.layoutMode !== 'canvas') return;
            var el = event.target.closest('.sp-panel-card[data-card-id]');
            if (!el) return;
            var card = page.cards.find(item => item.id === el.dataset.cardId);
            if (!card) return;
            var direction = ['ArrowLeft', 'ArrowRight', 'ArrowUp', 'ArrowDown'].indexOf(event.key);
            if (direction < 0 && event.key !== 'Enter' && event.key !== ' ') return;
            event.preventDefault();
            model.selectedCardId = card.id; model.propertyMode = 'component';
            if (direction < 0 || card.editorLocked) {
                this._spRenderAll(); this._spOpenProperties(false); return;
            }
            var delta = (direction % 2 ? 1 : -1) * grid(model) * (event.shiftKey ? 2 : 1);
            this._spMoveTo(page, card, direction < 2 ? 0 : 3, delta);
            Array.from(screenElement('sp-editor-canvas').querySelectorAll('[data-card-id]'))
                .find(item => item.dataset.cardId === card.id)?.focus({ preventScroll: true });
        },

        _spCancelInteraction() {
            var model = this._spEnsureModel();
            if (model.pointer) this._spPointerUp({ type: 'pointercancel' });
            if (model.preview) {
                model.preview = false;
                if (screenElement('sp-preview-toggle')) this._spRenderAll();
            }
        },

        _spPointerDown(event) {
            var model = this._spEnsureModel(), page = this._spCurrentPage();
            if (model.pointer || model.orderPointer || model.preview || page.layoutMode !== 'canvas' ||
                event.button !== 0 || event.isPrimary === false) return;
            var element = event.target.closest('.sp-panel-card[data-card-id]');
            if (!element) return;
            var card = page.cards.find(item => item.id === element.dataset.cardId);
            if (!card || !card.rect || card.editorLocked) return;
            if (event.pointerType === 'mouse') event.preventDefault();
            var canvas = screenElement('sp-editor-canvas'), size = this._spReferenceSize(page);
            model.selectedCardId = card.id;
            model.propertyMode = 'component';
            this._spRenderInspector();
            this._spSetLayoutError('');
            canvas.querySelectorAll('.sp-panel-card').forEach(function(item) { item.classList.toggle('is-selected', item === element); });
            canvas.classList.add('is-dragging');
            var move = e => this._spPointerMove(e);
            var up = e => this._spPointerUp(e);
            var cancel = () => this._spCancelInteraction();
            var escape = e => { if (e.key === 'Escape') cancel(); };
            model.pointer = {
                pointerId: event.pointerId, page: page, card: card, element: element,
                resize: !!event.target.closest('[data-sp-resize]'),
                startX: event.clientX, startY: event.clientY, original: card.rect,
                size: size, display: h.rotateRect(card.rect, size, page.rotation),
                last: card.rect, moved: false,
                cleanup() {
                    document.removeEventListener('pointermove', move);
                    document.removeEventListener('pointerup', up);
                    document.removeEventListener('pointercancel', up);
                    document.removeEventListener('keydown', escape);
                    element.removeEventListener('lostpointercapture', up);
                    window.removeEventListener('blur', cancel);
                    window.removeEventListener('pagehide', cancel);
                    canvas.classList.remove('is-dragging');
                    if (element.hasPointerCapture?.(event.pointerId)) element.releasePointerCapture(event.pointerId);
                }
            };
            document.addEventListener('pointermove', move);
            document.addEventListener('pointerup', up);
            document.addEventListener('pointercancel', up);
            document.addEventListener('keydown', escape);
            element.addEventListener('lostpointercapture', up);
            window.addEventListener('blur', cancel);
            window.addEventListener('pagehide', cancel);
            try { element.setPointerCapture?.(event.pointerId); } catch (_) { cancel(); }
        },

        _spPointerMove(event) {
            var model = this._spEnsureModel(), p = model.pointer;
            if (!p || event.pointerId !== p.pointerId) return;
            var page = p.page, card = p.card, output = h.rotatedSize(p.size, page.rotation);
            var bounds = p.element.parentElement?.getBoundingClientRect();
            if (!bounds || !bounds.width || !bounds.height) return;
            var dx = event.clientX - p.startX, dy = event.clientY - p.startY;
            if (!p.moved && Math.abs(dx) + Math.abs(dy) < 3) return;
            p.moved = true;
            dx *= output.width / bounds.width;
            dy *= output.height / (bounds.height * scale(output));
            var display = h.clone(p.display), step = grid(model);
            if (p.resize) {
                var min = minimum(card, p.size), sideways = page.rotation === 90 || page.rotation === 270;
                var minWidth = sideways ? min.h : min.w, minHeight = sideways ? min.w : min.h;
                if (minWidth > output.width - display.x - edge || minHeight > output.height - display.y - edge) {
                    notice('请先移动组件，留出最小尺寸'); return;
                }
                display.w = h.clamp(h.snap(display.w + dx, step), minWidth, output.width - display.x - edge);
                display.h = h.clamp(h.snap(display.h + dy, step), minHeight, output.height - display.y - edge);
            } else {
                display.x = h.snap(display.x + dx, step);
                display.y = h.snap(display.y + dy, step);
            }
            var rect = h.unrotateRect(fit(display, output), p.size, page.rotation);
            p.blocked = !this._spCanPlace(page, card, rect);
            p.element.classList.toggle('is-invalid', p.blocked);
            if (p.blocked) { notice('请保留 8 px 间距，已停在上一个可用位置'); return; }
            p.last = rect;
            p.element.classList.toggle('is-aligning', page.cards.some(function(other) {
                var r = other.rect;
                return other !== card && (r.x === rect.x || r.y === rect.y ||
                    r.x + r.w === rect.x + rect.w || r.y + r.h === rect.y + rect.h);
            }));
            this._spApplyCardRect(p.element, { kind: card.kind, rect: rect }, page, undefined, scale(output));
            writeRect(rect);
            notice(position(rect));
        },

        _spPointerUp(event) {
            var model = this._spEnsureModel(), p = model.pointer;
            if (!p || event.pointerId !== undefined && event.pointerId !== p.pointerId) return;
            if (event.type === 'pointerup') this._spPointerMove(event);
            model.pointer = null;
            p.cleanup();
            var valid = event.type === 'pointerup' && p.page === this._spCurrentPage() &&
                p.card === this._spCurrentCard() && p.original === p.card.rect;
            if (p.moved) model.suppressClickUntil = Date.now() + 250;
            if (valid && !same(p.last, p.original) && this._spCanPlace(p.page, p.card, p.last)) {
                this._spMutate(function() {
                    p.card.rect = p.last;
                    if (p.resize) p.card.size = 'custom';
                });
            } else this._spRenderAll();
            if (valid && !p.moved) this._spOpenProperties(false);
            if (valid && p.blocked) notice('已停在上一个可用位置 · 保留 8 px 间距');
        }
    };
    if (typeof AppState.registerModule === 'function') AppState.registerModule('screen-panel-geometry', methods);
    else Object.assign(AppState, methods);
})();
