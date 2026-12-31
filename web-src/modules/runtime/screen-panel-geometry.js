/**
 * Browser-only screen layout tools. Rectangles are stored in logical device
 * coordinates. Rotate them before mapping pointer pixels into the area above
 * the footer, then undo that rotation before checking the proposed change.
 */
(function() {
    if (typeof AppState === 'undefined') return;
    var h = AppState._screenPanelModelHelpers;
    var edge = 8;
    const blockedNotice = '空间不足，间距需 8 px';
    // Share one set of line drawings across the library, page list and canvas.
    // Paths are local constants, never values supplied by a layout or sensor.
    var paths = {
        home: 'M4 10l8-7 8 7v10h-6v-7h-4v7H4z',
        more: 'M4 12h1m6 0h2m6 0h1',
        page: 'M4 4h16v16H4zM4 10h16M10 10v10',
        data: 'M9 14V5a3 3 0 0 1 6 0v9a5 5 0 1 1-6 0M12 9v9',
        clock: 'M21 12a9 9 0 1 1-18 0 9 9 0 1 1 18 0M12 7v5l4 2',
        line: 'M3 4v16h18M6 15l5-6 4 3 6-7',
        status: 'M3 8q9-8 18 0M6 12q6-6 12 0M9 16q3-3 6 0M12 19v1',
        'voice-chat': 'M9 12V6a3 3 0 0 1 6 0v6a3 3 0 0 1-6 0M5 10v2a7 7 0 0 0 14 0v-2M12 19v3',
        motor: 'M3 6h14v12H3zM17 12h4M7 10v4M11 10v4',
        'page-link': 'M4 12h15m-6-6 6 6-6 6',
/* jc-still:start */        'jc-snapshot': 'M3 7h4l2-3h6l2 3h4v13H3zM16 13a4 4 0 1 1-8 0 4 4 0 1 1 8 0',/* jc-still:end */
        'local-audio': 'M4 10v4M8 6v12M12 3v18M16 6v12M20 10v4',
        control: 'M8 6h8a6 6 0 0 1 0 12H8A6 6 0 0 1 8 6M8 10v4',
        gauge: 'M3 17a10 10 0 1 1 18 0H3M12 15l5-6',
        bar: 'M5 19v-7M12 19V5M19 19V9',
        weather: 'M7 18a4 4 0 0 1 0-8 6 6 0 0 1 12 1 4 4 0 0 1 0 7z',
        execute: 'M6 4l14 8-14 8z',
        brightness: 'M16 12a4 4 0 1 1-8 0 4 4 0 1 1 8 0M2 12h2M20 12h2M12 2v2M12 20v2M5 5l1 1M18 18l1 1M5 19l1-1M18 6l1-1',
        sleep: 'M10 3a9 9 0 1 0 11 11A9 9 0 0 1 10 3',
        buzzer: 'M3 9h4l6-5v16l-6-5H3zM16 9q3 3 0 6M19 6q6 6 0 12',
        'confirm-idle': 'M3 12l6 6L21 5',
        restart: 'M4 9a9 9 0 1 1 0 6M4 4v5h5',
        settings: 'M3 7h18M3 17h18M15 4v6M9 14v6'
    };
    paths['sleep-time'] = paths.clock;
    paths['touch-beep'] = paths.buzzer;
    paths.volume = paths.buzzer;
    var recommended = {
        clock: [208, 144], data: [152, 144], line: [224, 152], status: [176, 72],
        'page-link': [176, 72], 'voice-chat': [344, 320], /* jc-still:start */'jc-snapshot': [448, 256], /* jc-still:end */motor: [320, 384]
    };
    function screenElement(id) { return document.getElementById(id); }
    // Capture and release exactly the same callbacks, including when the
    // tab is hidden or the browser cancels a drag before pointerup.
    h._spTrackPointer = function(move, up, cancel, capture) {
        var events = [
            [document, 'pointermove', move], [document, 'pointerup', up],
            [document, 'pointercancel', up], [window, 'blur', cancel], [window, 'pagehide', cancel]
        ];
        if (capture) {
            events.push([capture, 'lostpointercapture', up],
                [document, 'keydown', e => { if (e.key === 'Escape') cancel(); }]);
        }
        events.forEach(([target, type, fn]) => target.addEventListener(type, fn));
        return () => events.forEach(([target, type, fn]) => target.removeEventListener(type, fn));
    };
    function create(tag) { return document.createElement(tag); }
    function makeButton(label, className = '') {
        var button = create('button');
        button.type = 'button';
        button.className = className;
        button.textContent = label;
        return button;
    }
    function pressed(id, active, label) {
        var button = screenElement(id);
        button.setAttribute('aria-pressed', String(!!active));
        if (label) button.textContent = label;
        return button;
    }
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
        var target = !h.isApp(card) && recommended[card.kind];
        if (target && Math.min(size.width, size.height) >= 480 &&
            !(card.kind === 'voice-chat' && card.rect?.h < 148)) {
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

    var { colorKeys, validHex, parseColor } = h;
    var cssKeys = ['stage', 'surface', 'text', 'accent'];
    var swatches = {
        ocean: ['深蓝科技', '#07182f', '#10305a', '#eff8ff', '#49ddff'],
        forest: ['自然绿色', '#deefe4', '#fafef8', '#103a29', '#08754f'],
        sunset: ['工业仪表', '#191b20', '#282d35', '#fff7ed', '#ffae56'],
        ice: ['简约浅色', '#e9eff6', '#ffffff', '#142a45', '#145caf'],
        home: ['智慧家居', '#efe6da', '#fffbf3', '#412c26', '#aa4528'],
        power: ['能源监测', '#071f20', '#103233', '#e1fcf8', '#77f2aa'],
        video: ['视频监控', '#08090a', '#17191d', '#f2f3f5', '#b5cafa']
    };
    function packArt(pixels, invert) {
        var bits = '', nibble = 0;
        for (var i = 0; i < 1024; i += 4) {
            var light = pixels[i] * 299 + pixels[i + 1] * 587 + pixels[i + 2] * 114 >= 128000;
            nibble = (nibble << 1) | Number(pixels[i + 3] >= 128 && light === invert);
            if (i % 16 === 12) { bits += nibble.toString(16); nibble = 0; }
        }
        return bits.toUpperCase();
    }
    function artCanvas([w, height] = [16,16]) {
        var canvas = create('canvas');
        canvas.width = w;
        canvas.height = height;
        return canvas;
    }

    // Fixed-size opaque blocks. Each row holds four two-bit color indices.
    // Match ScreenPhoto.h, including the RGB565 quantization before shading.
    function photoBlocks({data, width, height}, encoded) {
        const bytes = encoded ? Uint8Array.from(atob(encoded), c => c.charCodeAt(0)) : new Uint8Array(width * height / 2);
        const view = new DataView(bytes.buffer);
        let offset = 0;
        for (let y = 0; y < height; y += 4) for (let x = 0; x < width; x += 4) {
            const at = j => ((y + (j >> 2)) * width + x + j % 4) * 4;
            const rgb = i => (data[i] >> 3 << 11) | (data[i+1] >> 2 << 5) | (data[i+2] >> 3);
            if (!encoded) {
                // Two farthest-point passes preserve boundaries between colors of equal brightness.
                const distance = (a, b) => (data[a] - data[b]) ** 2 + 2 * (data[a+1] - data[b+1]) ** 2 +
                    (data[a+2] - data[b+2]) ** 2;
                const far = i => {
                    let p = at(0), best = distance(i, p);
                    for (let j = 1; j < 16; ++j) {
                        const d = distance(i, at(j));
                        if (d > best) { p = at(j); best = d; }
                    }
                    return p;
                };
                const lo = far(at(0)), hi = far(lo), span = distance(lo,hi);
                view.setUint16(offset, rgb(lo));
                view.setUint16(offset + 2, rgb(hi));
                for (let j = 0; j < 16; ++j) {
                    const i = at(j);
                    const k = span ? h.clamp(Math.round(1.5 * (1 + (distance(i,lo) - distance(i,hi)) / span)), 0, 3) : 0;
                    bytes[offset + 4 + (j >> 2)] |= k << (2 * (j % 4));
                }
            } else {
                const a = view.getUint16(offset), b = view.getUint16(offset + 2);
                const ch = (s, m, k) => Math.floor(((a >> s & m) * (3-k) + (b >> s & m) * k) / 5);
                for (let j = 0; j < 16; ++j) {
                    const i = at(j), k = bytes[offset + 4 + (j >> 2)] >> (2 * (j % 4)) & 3;
                    data[i] = ch(11,31,k) << 3;
                    data[i+1] = ch(5,63,k) << 2;
                    data[i+2] = ch(0,31,k) << 3;
                    data[i+3] = 255;
                }
            }
            offset += 8;
        }
        if (!encoded) return btoa(String.fromCharCode(...bytes));
    }
    function fitPhoto(limit, budget) {
        return h.photoSizes.find(([w,,length]) => w <= (limit || 48) && length <= budget);
    }
    async function convertArt(file, crop, invert, photo, output) {
        if (!file || file.size > 1024 * 1024) throw new Error();
        var header = new DataView(await file.slice(0, 24).arrayBuffer());
        if (header.getUint32(0) !== 0x89504e47 || header.getUint32(4) !== 0x0d0a1a0a ||
            header.getUint32(12) !== 0x49484452 || header.getUint32(16) > 2048 || header.getUint32(20) > 2048) throw new Error();
        var bitmap = await createImageBitmap(file);
        try {
            var canvas = artCanvas(photo || undefined), { width, height } = canvas;
            var ctx = canvas.getContext('2d', { alpha: !photo });
            // Sample a crop matching the rotated display, even for a square or portrait panel.
            const ratio = output ? output.width / output.height : width / height;
            const scale = (crop ? Math.max : Math.min)(ratio / bitmap.width, 1 / bitmap.height);
            const w = bitmap.width * scale * width / ratio, h = bitmap.height * scale * height;
            ctx.drawImage(bitmap, (width - w) / 2, (height - h) / 2, w, h);
            var image = ctx.getImageData(0, 0, width, height), pixels = image.data;
            if (photo && width > 48) return photoBlocks(image);
            return photo ? btoa(String.fromCharCode(...pixels.filter((_, i) => i % 4 !== 3))) : packArt(pixels, invert);
        } finally { bitmap.close(); }
    }
    h.packArt = packArt;
    var layouts = { ocean: '工业仪表盘', home: '智慧家居', forest: '环境监测' };
    h.designCatalog = { layouts, swatches };
    var baseTemplate = h.buildPageTemplate;
    h.buildPageTemplate = function(type, config, choices, size, rotation, id) {
        if (!Object.hasOwn(layouts, type)) return baseTemplate(type, config, choices, size, rotation, id);
        var page = baseTemplate('data', config, choices, size, rotation, id);
        page.title = layouts[type];
        if (type === 'ocean') page.cards.forEach(card => {
            if (card.kind === 'data') Object.assign(card, { kind:'gauge', display:'gauge', min:0, max:100 });
        });
        if (type === 'home') page.cards.push(...baseTemplate('control', config, choices, size, rotation, id + 'c').cards.slice(0, 2));
        if (type === 'forest') page.cards.push(...baseTemplate('trend', config, choices, size, rotation, id + 't').cards.slice(0, 1));
        page.palette = Object.fromEntries(colorKeys.map((key, i) => [key, swatches[type][i + 1]]));
        return page;
    };
    var methods = {
        _spSetHomePage() {
            var page = this._spCurrentPage();
            this._spMutate(function(config) { config.settings.homePageId = page.id; });
        },

        _spMovePage(direction) {
            var model = this._spEnsureModel();
            var index = model.config.pages.findIndex(function(page) { return page.id === model.selectedPageId; });
            var target = index + direction;
            if (index < 0 || target < 0 || target >= model.config.pages.length) return;
            this._spReorderItem('page', model.selectedPageId, model.config.pages[target].id);
        },

        _spReorderItem(kind, sourceId, targetId) {
            var model = this._spEnsureModel(), page = this._spCurrentPage();
            if (kind !== 'page' && (kind !== 'card' || !page || page.layoutMode !== 'template')) return false;
            var items = kind === 'page' ? model.config.pages : page.cards;
            const index = id => items.findIndex(item => item.id === id);
            const from = index(sourceId), to = index(targetId);
            if (from < 0 || to < 0 || from === to) return false;
            const reorder = list => list.splice(to, 0, list.splice(from, 1)[0]);
            // Validate the new template before committing one undoable edit.
            if (kind === 'card') {
                var candidate = h.clone(page);
                reorder(candidate.cards);
                this._spLayoutTemplatePage(candidate);
                if (h.templatePageNeedsLayout(candidate, model.config, this)) {
                    this._spSetLayoutError('空间不足，请缩小组件'); return false;
                }
            }
            this._spMutate((config) => {
                reorder(items);
                if (kind === 'page') {
                    var selected = config.settings.bottomNavPageIds || [];
                    config.settings.bottomNavPageIds = config.pages.map(item => item.id).filter(id => selected.includes(id));
                } else {
                    page.cards.forEach(function(card, index) { card.rect = candidate.cards[index].rect; });
                    model.selectedCardId = sourceId;
                }
            });
            this._spSetLayoutError('');
            return true;
        },

        _spRenderAutoSleep() {
            var model = this._spEnsureModel();
            var seconds = h.finiteNumber(model.config.settings.idleSleepSeconds, 120);
            var supported = this._spSystemActionSupport('sleep-time') !== false;
            const hint = supported ? '' : this._spSystemActionReason('sleep-time');
            if (seconds > 0) model.autoSleepDelaySeconds = seconds;
            var enabled = screenElement('sp-auto-sleep-enabled');
            if (enabled) {
                enabled.checked = seconds > 0;
                // Permit disabling a saved timeout even while touch recovery is pending.
                enabled.disabled = !supported && seconds === 0;
            }
            var idle = screenElement('sp-idle-sleep');
            if (idle) {
                if (!Array.from(idle.options).some(function(option) { return Number(option.value) === seconds; })) {
                    var custom = create('option'); custom.value = seconds; custom.textContent = seconds + ' 秒'; idle.appendChild(custom);
                }
                idle.value = seconds;
                idle.disabled = !supported || seconds === 0;
                idle.title = hint;
            }
            var reason = screenElement('sp-sleep-capability');
            if (reason) { reason.textContent = hint; reason.classList.toggle('fb-hidden', supported); }
        },

        _spSetAutoSleepEnabled(enabled) {
            var model = this._spEnsureModel(), settings = model.config.settings;
            if (enabled && this._spSystemActionSupport('sleep-time') === false) { this._spRenderAutoSleep(); return; }
            var seconds = h.finiteNumber(settings.idleSleepSeconds, 120);
            if (seconds > 0) model.autoSleepDelaySeconds = seconds;
            var next = enabled ? h.clamp(h.finiteNumber(model.autoSleepDelaySeconds, 120), 1, 86400) : 0;
            if (next === seconds) return;
            this._spMutate(function(config) { config.settings.idleSleepSeconds = next; });
        },

        _spDrawArt(element, item, footerRatio) {
            const size = footerRatio !== undefined && h.validPhoto(item?.photo);
            if (size) {
                const image = artCanvas(size), ctx = image.getContext('2d');
                const data = ctx.createImageData(image.width, image.height);
                if (image.width > 48) photoBlocks(data, item.photo);
                else {
                    const rgb = atob(item.photo);
                    for (let i = 0, j = 0; i < data.data.length; i++)
                        data.data[i] = i % 4 === 3 ? 255 : rgb.charCodeAt(j++) * .6;
                }
                ctx.putImageData(data, 0, 0);
                image.className = 'sp-photo';
                element.appendChild(image);
            }
            if (!item || !/^[0-9A-F]{64}$/.test(item.pixelArt || '')) return;
            var badge = footerRatio === undefined;
            if (badge && (item.rect?.w < 88 || item.rect?.h < 44)) return;
            var canvas = artCanvas();
            canvas.className = badge ? 'sp-pixel-badge' : 'sp-pixel-bg';
            if (!badge) canvas.style.height = (1 - footerRatio) * 100 + '%';
            var ctx = canvas.getContext('2d');
            for (var i = 0; i < 256; i++) {
                if (parseInt(item.pixelArt[i >> 2], 16) & (8 >> (i % 4))) ctx.fillRect(i % 16, i >> 4, 1, 1);
            }
            canvas.style.maskImage = 'url(' + canvas.toDataURL() + ')';
            ctx.clearRect(0, 0, 16, 16);
            element.appendChild(canvas);
        },

        _spPaint(element, settings, page, card) {
            var palette = Object.assign({}, settings.palette, page && page.palette, card && card.palette);
            if (card?.palette?.background && !card.palette.card) palette.card = card.palette.background;
            if (card?.pixelArt) this._spDrawArt(element, card);
            if (card && Number.isFinite(card.highAt) && validHex(card.highColor)) {
                var state = this._spCardState(card);
                var value = state.value;
                if (typeof value === 'string' && /^[+-]?(?:\d+\.?\d*|\.\d+)(?:e[+-]?\d+)?$/i.test(value)) value = Number(value);
                if (state.quality === 'good' && Number.isFinite(value) && Number.isFinite(Math.fround(value)) &&
                    Math.fround(value) >= Math.fround(card.highAt)) {
                    palette.accent = card.highColor;
                    element.querySelectorAll('.sp-card-value').forEach(node => { node.style.color = card.highColor; });
                }
            }
            colorKeys.forEach((key, i) => {
                element.style.setProperty('--sp-' + cssKeys[i], validHex(palette[key]) ? palette[key] : '');
            });
            element.style.setProperty('--sp-accent-soft', validHex(palette.accent) ? palette.accent + '29' : '');
            element.style.setProperty('--sp-muted', validHex(palette.text) ? palette.text + 'cc' : '');
        },

        _spRenderColors(mode) {
            var box = screenElement('sp-colors');
            if (!box) return;
            var model = this._spEnsureModel(), page = this._spCurrentPage();
            var item = mode === 'global' ? model.config.settings : mode === 'page' ? page :
                mode === 'component' ? this._spCurrentCard() : null;
            box.hidden = !item || !!model.preview;
            if (box.hidden) return;
            var theme = mode !== 'global' && page.themeId || model.config.settings.themeId;
            var defaults = theme === 'light' ? ['#f4f7f9','#ffffff','#1c2226','#007a74'] :
                theme === 'high-contrast' ? ['#000000','#080808','#ffffff','#00a8ff'] :
                ['#0b111b','#1a2636','#eef6fc','#45c9da'];
            var colors = Object.assign({}, model.config.settings.palette, mode !== 'global' && page.palette, item.palette);
            var keys = mode === 'component' ? colorKeys.slice(1) : colorKeys;
            box.innerHTML = '<summary>配色与图片</summary><select id="sp-palette-template" aria-label="配色模板"><option value="">选择配色模板</option>' +
                Object.keys(swatches).map(key => '<option value="' + key + '">' + swatches[key][0] + '</option>').join('') + '</select>';
            var change = callback => this._spMutate(() => callback(item));
            var paint = callback => this._spMutate(() => {
                var targets = mode === 'component' ? this._spSelection() : [item];
                targets.forEach(callback);
            });
            box.querySelector('select').onchange = event => {
                var preset = swatches[event.target.value];
                if (preset) paint(target => {
                    target.palette = {};
                    keys.forEach(key => { target.palette[key] = preset[colorKeys.indexOf(key) + 1]; });
                });
            };
            function row(key, label, value, apply) {
                var line = create('div');
                line.className = 'sp-color-row';
                line.innerHTML = '<span>' + label + '</span><input type="color" id="sp-color-' + key +
                    '" aria-label="' + label + '选色"><input id="sp-hex-' + key +
                    '" aria-label="' + label + ' HEX 或 RGB" title="#RRGGBB 或 0,128,255">';
                line.querySelectorAll('input').forEach(field => {
                    field.value = value.toLowerCase();
                    field.oninput = () => field.setCustomValidity('');
                    field.onchange = () => {
                        var next = parseColor(field.value.trim());
                        if (next) apply(next);
                        else {
                            field.setCustomValidity('请用 #RRGGBB 或 RGB（如 0,128,255）');
                            field.reportValidity();
                        }
                    };
                });
                box.appendChild(line);
            }
            keys.forEach(key => {
                var index = colorKeys.indexOf(key);
                row(key, ['背景','卡片','文字','强调'][index], validHex(colors[key]) ? colors[key] : defaults[index],
                    value => paint(target => { target.palette = Object.assign({}, target.palette, { [key]: value }); }));
            });
            if (mode === 'component' && ['data','bar','gauge'].includes(item.kind) && !item.sourceRefs?.length) {
                var limit = create('label');
                limit.className = 'sp-field-stack';
                limit.innerHTML = '数值 ≥<input type="number" step="any" placeholder="留空关闭变色" id="sp-high-at">';
                var input = limit.querySelector('input');
                if (Number.isFinite(item.highAt)) input.value = item.highAt;
                input.onchange = () => {
                    if (!input.checkValidity()) return input.reportValidity();
                    change(target => {
                        if (!input.value) { delete target.highAt; delete target.highColor; }
                        else { target.highAt = input.valueAsNumber; target.highColor = target.highColor || '#ff644e'; }
                    });
                };
                box.appendChild(limit);
                if (validHex(item.highColor)) row('highColor', '超限', item.highColor, value => change(target => { target.highColor = value; }));
            }
            var reset = makeButton('恢复继承配色', 'fb-btn fb-btn-sm');
            reset.onclick = () => change(target => { delete target.palette; delete target.highAt; delete target.highColor; });
            box.appendChild(reset);
            if (model.capabilities?.pixelArt && (mode === 'page' || ['data','status','bar','gauge','line','weather','clock'].includes(item.kind))) {
                var art = create('div');
                art.className = 'sp-field-stack';
                art.innerHTML = '<label>' + (mode === 'page' ? '点阵背景' : '点阵角标') +
                    ' · 16×16 PNG<input id="sp-art-file" type="file" accept="image/png"></label>' +
                    '<label><input type="checkbox"> 居中裁剪</label><label><input type="checkbox"> 提取亮色</label>';
                var fileInput = art.querySelector('input'), flags = art.querySelectorAll('[type=checkbox]');
                const load = (fileInput, photo) => async () => {
                    var file = fileInput.files[0], loadId = model.loadId;
                    if (!file) return;
                    var active = () => fileInput.isConnected && fileInput.files[0] === file && this.currentPage === 'screen-panel' &&
                        model === this._spModel && loadId === model.loadId && !model.preview && !model.saving && !model.layoutSaving;
                    try {
                        const output = photo && photo[0] > 48 && h.rotatedSize(this._spReferenceSize(item), item.rotation);
                        var bits = await convertArt(file, photo || flags[0].checked, flags[1].checked, photo, output);
                        if (active()) change(target => { target[photo ? 'photo' : 'pixelArt'] = bits; });
                    } catch (_) {
                        if (active()) this._spSetMessage('PNG 限 1 MiB、2048×2048', 'error');
                    }
                };
                fileInput.onchange = load(fileInput, false);
                if (mode === 'page' && model.capabilities.photo) {
                    const label = create('label');
                    // A new ,"photo":"" property and its maximum on-disk reference cost 11 + 19 bytes.
                    const budget = 20480 - h.layoutBytes(h.sanitizeConfig(model.config, model.choices), model.revision)
                        + (item.photo ? item.photo.length : -30);
                    const size = fitPhoto(model.capabilities.photoWidth, budget);
                    label.innerHTML = '彩色背景 · ' + (size ? 'PNG 转 ' + size[0] + '×' + size[1] : '空间不足') + '（限一页）<input id="sp-photo" type="file" accept="image/png">';
                    const input = label.lastChild;
                    input.disabled = !size || model.config.pages.some(p => p !== item && p.photo);
                    input.onchange = load(input, size);
                    art.prepend(label);
                    if (item.photo) {
                        const remove = makeButton('删除彩色背景');
                        remove.onclick = () => change(target => { delete target.photo; });
                        label.after(remove);
                    }
                }
                if (item.pixelArt) {
                    var remove = makeButton('删除点阵图');
                    remove.onclick = () => change(target => { delete target.pixelArt; });
                    art.appendChild(remove);
                }
                box.appendChild(art);
            }
        },


        _spIcon(kind) {
            return '<svg class="sp-icon" viewBox="0 0 24 24" aria-hidden="true"><path d="' +
                (paths[kind] || paths.page) + '"/></svg>';
        },

        _spPageIcon(page, config) {
            if (page.id === '__more__') return this._spIcon('more');
            return this._spIcon(h.pageIcon(page, config));
        },

        _spMountTools(root) {
            root.querySelectorAll('#sp-page-properties button[data-background]').forEach(button => {
                for (const id of ['sp-background-id', 'sp-page-background']) {
                    screenElement(id).add(new Option(button.textContent, button.dataset.background));
                }
            });
            var presets = screenElement('sp-page-preset');
            Object.keys(layouts).forEach(key => presets.add(new Option(layouts[key], key)));
            root.querySelector('.sp-canvas-stage').insertAdjacentHTML('beforebegin',
                '<div class="sp-edit-tools" role="group" aria-label="画布编辑">' +
                '<button id="sp-multi" type="button" class="fb-btn fb-btn-sm" aria-pressed="false" title="框选或 Ctrl / Shift 多选">多选</button>' +
                '<button id="sp-copy" type="button" class="fb-btn fb-btn-sm" disabled>复制</button>' +
                '<button id="sp-paste" type="button" class="fb-btn fb-btn-sm" disabled>粘贴</button><select id="sp-zoom" aria-label="画布缩放"><option value="0.75">75%</option><option value="1" selected>适合窗口</option><option value="1.25">125%</option><option value="1.5">150%</option><option value="2">200%</option></select>' +
                '<button id="sp-fullscreen" type="button" class="fb-btn fb-btn-sm">全屏预览</button></div>');
            screenElement('sp-page-properties').querySelector('h3').insertAdjacentHTML('afterend',
                '<label class="sp-field-stack">页面旋转<select id="sp-rotation"><option value="0">0°</option><option value="90">90°</option><option value="180">180°</option><option value="270">270°</option></select></label>');
            var geometry = screenElement('sp-geometry');
            geometry.insertAdjacentHTML('beforeend', '<label class="sp-checkbox"><input type="checkbox" id="sp-ratio">等比缩放</label>' +
                '<div class="sp-align" role="group" aria-label="对齐画布或选区"></div>');
            geometry.insertAdjacentHTML('afterend', '<section id="sp-group" class="sp-config-section fb-hidden"><h3>选区布局</h3><div class="sp-inspector-grid"></div></section>');
            ['左对齐','水平居中','右对齐','顶部对齐','垂直居中','底部对齐','水平等距','垂直等距','统一宽度','统一高度'].forEach(function(label, i) {
                var button = makeButton(label, 'fb-btn');
                button.dataset.spAlign = i;
                root.querySelector(i < 6 ? '.sp-align' : '#sp-group .sp-inspector-grid').appendChild(button);
            });
            root.querySelectorAll('.sp-component-library h3').forEach(function(heading) {
                var button = makeButton(heading.textContent);
                heading.textContent = '';
                heading.appendChild(button);
                button.setAttribute('aria-expanded', 'true');
                button.onclick = function() {
                    button.setAttribute('aria-expanded', String(!heading.parentElement.classList.toggle('is-folded')));
                };
            });
            screenElement('sp-search').oninput = function() {
                var query = this.value.trim().toLowerCase();
                root.querySelectorAll('.sp-component-library').forEach(function(group) {
                    if (query) {
                        group.classList.remove('is-folded');
                        group.querySelector('h3 button').setAttribute('aria-expanded', 'true');
                    }
                    group.querySelectorAll('[data-sp-add]').forEach(function(button) {
                        button.classList.toggle('fb-hidden', !(button.textContent + button.dataset.spAdd).toLowerCase().includes(query));
                    });
                });
            };
            screenElement('sp-zoom').onchange = function() {
                screenElement('sp-editor-frame').style.setProperty('--sp-zoom', this.value);
            };
        },

        _spMultiGesture(event) {
            return this._spCurrentPage().layoutMode === 'canvas' && (this._spEnsureModel().multi || event.ctrlKey || event.metaKey || event.shiftKey);
        },

        _spSelection() {
            var model = this._spEnsureModel(), page = this._spCurrentPage(), active = this._spCurrentCard();
            if (!active) return [];
            if (page.layoutMode !== 'canvas' || model.groupPage !== page || !model.groupIds.includes(active.id)) return [active];
            return page.cards.filter(card => model.groupIds.includes(card.id));
        },

        _spSelect(ids) {
            var model = this._spEnsureModel();
            model.groupPage = this._spCurrentPage();
            model.groupIds = ids;
            model.selectedCardId = ids[ids.length - 1] || '';
            model.propertyMode = ids.length ? 'component' : 'page';
        },

        _spCopy() {
            var cards = this._spSelection();
            if (!cards.length) return;
            this._spEnsureModel().cardClipboard = h.clone(cards);
            this._spRenderCanvasTools();
            this._spSetMessage('已复制 ' + cards.length + ' 个组件，可跨页粘贴', 'success');
        },

        _spPaste() {
            var model = this._spEnsureModel(), page = this._spCurrentPage(), limits = this._spLimits();
            if (!model.cardClipboard || !model.loaded || model.saving || model.preview) return;
            var copies = h.clone(model.cardClipboard), trial = Object.assign({}, page, { cards: page.cards.slice() });
            if (trial.cards.length + copies.length > limits.maxCardsPerPage ||
                model.config.pages.reduce((sum, p) => sum + p.cards.length, copies.length) > limits.maxCards) {
                this._spSetLayoutError('组件数量超限'); return;
            }
            for (var card of copies) {
                card.id = h.safeId('card');
                delete card.editorLocked;
                if (card.kind === 'restart' && !model.config.settings.allowSystemRestart ||
                    (card.kind === 'motor' || h.SYSTEM_ACTION_KINDS.includes(card.kind)) && this._spSystemActionSupport(card.kind) === false) {
                    this._spSetLayoutError('请检查权限和设备能力'); return;
                }
                if (page.layoutMode === 'canvas' && !this._spPlaceCard(trial, card, null, true)) {
                    this._spSetLayoutError('空间不足，请缩小组件'); return;
                }
                trial.cards.push(card);
            }
            this._spSetLayoutError('');
            this._spMutate(() => {
                page.cards = trial.cards;
                if (page.layoutMode === 'template') this._spLayoutTemplatePage(page);
                this._spSelect(copies.map(card => card.id));
                model.multi = copies.length > 1 && page.layoutMode === 'canvas';
            });
        },

        _spMountInspector() {
            var host = screenElement('sp-component-inspector');
            // The inspector is mounted once. Include the four geometry inputs
            // in the same parse so opening the drawer never replaces an active field.
            if (host && !host.children.length) host.innerHTML =
                '<div id="sp-inspector-empty" class="sp-inspector-empty">请选择组件</div>' +
                '<form id="sp-inspector-form" class="fb-hidden" novalidate><div class="sp-inspector-heading"><div><span id="sp-inspector-kind" class="fb-tag fb-tag-primary">组件</span></div>' +
                '<button id="sp-card-delete" type="button" class="fb-btn fb-btn-sm fb-text-danger">删除</button></div>' +
                '<label class="sp-field-stack">名称 <input id="sp-card-title" type="text" maxlength="64" autocomplete="off"></label>' +
                '<label id="sp-source-field" class="sp-field-stack">数据来源 <select id="sp-card-source"></select></label>' +
                '<div id="sp-bar-sources-field" class="sp-field-stack fb-hidden">' +
                '<label>对比来源 2<select id="sp-card-source-1"></select></label>' +
                '<label>对比来源 3<select id="sp-card-source-2"></select></label>' +
                '<label>对比来源 4<select id="sp-card-source-3"></select></label></div>' +
                '<label id="sp-control-field" class="sp-field-stack fb-hidden">控制来源 <select id="sp-card-control"></select></label>' +
                '<label id="sp-page-link-field" class="sp-field-stack fb-hidden">目标页面 <select id="sp-card-target-page"></select></label>' +
                '<label id="sp-display-field" class="sp-field-stack">显示形式 <select id="sp-card-display"></select></label>' +
                '<div id="sp-motor-fields" class="sp-inspector-grid fb-hidden">' +
                '<label>初始速度<input id="sp-motor-speed" type="number" min="0" max="65535" value="50"></label>' +
                '<label>初始脉冲<input id="sp-motor-pulse" type="number" min="0" max="65535" value="1600"></label>' +
                '<label>速度步长<input id="sp-motor-speed-step" type="number" min="1" max="65535" value="1"></label>' +
                '<label>脉冲步长<input id="sp-motor-pulse-step" type="number" min="1" max="65535" value="100"></label></div>' +
                '<div id="sp-numeric-fields" class="sp-inspector-grid">' +
                '<label>单位<input id="sp-card-unit" type="text" maxlength="16"></label>' +
                '<label>小数位<input id="sp-card-precision" type="number" min="0" max="6" value="1"></label>' +
                '<label>下限<input id="sp-card-min" type="number" step="any" value="0"></label>' +
                '<label>上限<input id="sp-card-max" type="number" step="any" value="100"></label>' +
                '<label id="sp-card-step-field" class="fb-hidden">步长<input id="sp-card-step" type="number" step="any" value="1"></label>' +
                '<label id="sp-card-initial-field" class="fb-hidden">初始值<input id="sp-card-initial" type="number" step="any" value="0"></label></div>' +
                '<label id="sp-size-field" class="sp-field-stack">尺寸 <select id="sp-card-size"></select></label>' +
                '<label id="sp-confirm-field" class="sp-checkbox fb-hidden"><input id="sp-card-confirm" type="checkbox">执行前确认</label>' +
                '<fieldset class="sp-geometry"><legend>位置与尺寸 · px</legend><div class="sp-inspector-grid">' +
                '<label>横向位置<input id="sp-card-x" type="number" min="0"></label>' +
                '<label>纵向位置<input id="sp-card-y" type="number" min="0"></label>' +
                '<label>宽度<input id="sp-card-w" type="number" min="1"></label>' +
                '<label>高度<input id="sp-card-h" type="number" min="1"></label></div></fieldset></form>';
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
            const free = page.layoutMode === 'canvas', classes = screenElement('sp-config').classList;
            var output = h.rotatedSize(this._spReferenceSize(page), page.rotation);
            canvas.style.setProperty('--sp-grid-x', (800 / output.width) + '%');
            canvas.style.setProperty('--sp-grid-y', (800 * scale(output) / output.height) + '%');
            canvas.classList.toggle('is-grid-snapped', !model.preview && !model.freePixels && free);
            pressed('sp-grid-snap', !model.freePixels);
            pressed('sp-grid-switch', !model.freePixels);
            var selection = this._spSelection();
            if (!model.selectedCardId || !free) model.groupPage = null;
            if (!free) model.multi = false;
            pressed('sp-multi', model.multi, selection.length > 1 ? '已选 ' + selection.length : '多选')
                .disabled = !free;
            screenElement('sp-copy').disabled = !selection.length;
            screenElement('sp-paste').disabled = !model.cardClipboard;
            screenElement('sp-group').classList.toggle('fb-hidden', selection.length < 2 || model.propertyMode !== 'component');
            canvas.classList.toggle('is-multi', !!model.multi);
            if (!model.preview) model.expanded = false;
            classes.toggle('is-expanded', !!model.expanded);
            screenElement('sp-fullscreen').textContent = model.expanded ? '退出全屏' : '全屏预览';
            pressed('sp-preview-toggle', model.preview, model.preview ? '退出预览' : '屏幕预览');
            classes.toggle('is-preview', !!model.preview);
            var card = this._spCurrentCard();
            notice(model.preview ? '预览仅可切页' : !free ?
                '模板 · 拖动排序' : card?.editorLocked ? '位置已锁定' :
                card?.rect ? position(card.rect) : '拖动排版 · 间距 8 px');
        },

        _spRenderGeometry(card) {
            var tools = screenElement('sp-geometry');
            if (!tools) return;
            var page = this._spCurrentPage();
            tools.classList.toggle('fb-hidden', !card || page.layoutMode !== 'canvas');
            if (!card) return;
            var locked = !!card.editorLocked, min = minimum(card, this._spReferenceSize(page));
            var lock = pressed('sp-lock-position', locked, locked ? '解除锁定' : '锁定位置');
            lock.title = '保存或重载解锁';
            screenElement('sp-minimum').textContent = '最小 ' + min.w + ' × ' + min.h;
            tools.querySelectorAll('[data-sp-align]').forEach(function(button) { button.disabled = locked; });
            ['x', 'y', 'w', 'h', 'size', 'delete'].forEach(function(key) {
                screenElement('sp-card-' + key).disabled = locked;
            });
        },

        _spPageLocked() {
            if (!this._spCurrentPage().cards.some(card => card.editorLocked)) return false;
            this._spSetLayoutError('请先解锁位置');
            return true;
        },

        _spCanvasClick(event) {
            var model = this._spEnsureModel(), button = event.target.closest('button');
            if (model.pointer || model.orderPointer) return true;
            if (button && button.id === 'sp-fullscreen') {
                model.expanded = !model.expanded;
                model.preview = model.expanded;
                this._spRenderAll();
                return true;
            }
            if (button && button.id === 'sp-preview-toggle') {
                model.preview = !model.preview;
                this._spRenderAll();
                return true;
            }
            if (model.preview) return !event.target.closest('[data-sp-editor-page]');
            if (!button) return false;
            if (button.dataset.background) {
                // One undo restores both page overrides, including inheritance.
                this._spMutate(() => {
                    const page = this._spCurrentPage();
                    delete page.photo;
                    page.themeId = 'dark';
                    page.background = { presetId: button.dataset.background };
                });
            } else if (button.dataset.spSection) {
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
                notice(model.freePixels ? '已关闭吸附' : '已开启 8 px 吸附');
            } else if (button.id === 'sp-lock-position' || button.hasAttribute('data-sp-align')) {
                var card = this._spCurrentCard(), page = this._spCurrentPage();
                if (!card || page.layoutMode !== 'canvas') return true;
                this._spSetLayoutError('');
                if (button.id === 'sp-lock-position') {
                    this._spMutate(function() { card.editorLocked = !card.editorLocked; });
                } else if (this._spSelection().length > 1) this._spArrange(Number(button.dataset.spAlign));
                else if (!card.editorLocked) this._spMoveTo(page, card, Number(button.dataset.spAlign));
            } else return false;
            return true;
        },

        _spMarquee(event, canvas) {
            if (event.button !== 0 || !event.isPrimary) return;
            var model = this._spEnsureModel(), page = this._spCurrentPage();
            if (model.pointer || model.orderPointer || model.preview) return;
            var box = create('div'), bounds = canvas.getBoundingClientRect();
            box.className = 'sp-marquee';
            canvas.appendChild(box);
            var move = e => {
                if (e.pointerId !== event.pointerId) return;
                box.style.left = Math.min(e.clientX, event.clientX) - bounds.left + 'px';
                box.style.top = Math.min(e.clientY, event.clientY) - bounds.top + 'px';
                box.style.width = Math.abs(e.clientX - event.clientX) + 'px';
                box.style.height = Math.abs(e.clientY - event.clientY) + 'px';
            };
            var up = e => {
                if (e.pointerId !== event.pointerId) return;
                if (e.type !== 'pointerup' || page !== this._spCurrentPage()) {
                    this._spCancelInteraction();
                    return;
                }
                move(e);
                var rect = box.getBoundingClientRect();
                var ids = Array.from(canvas.querySelectorAll('[data-card-id]')).filter(function(el) {
                    var b = el.getBoundingClientRect();
                    return b.left < rect.right && b.right > rect.left && b.top < rect.bottom && b.bottom > rect.top;
                }).map(el => el.dataset.cardId);
                this._spCancelInteraction();
                this._spSelect(ids);
                this._spRenderAll();
            };
            var cancel = () => this._spCancelInteraction();
            var release = h._spTrackPointer(move, up, cancel, canvas);
            model.pointer = { pointerId: event.pointerId, marquee: true, cleanup() {
                release();
                box.remove();
                if (canvas.hasPointerCapture(event.pointerId)) canvas.releasePointerCapture(event.pointerId);
            } };
            try { canvas.setPointerCapture(event.pointerId); } catch (_) { cancel(); }
        },

        // Test the final group together. Intermediate positions can intersect
        // another selected component even when the final layout is valid.
        _spBatchFits(page, changes) {
            var trial = Object.assign({}, page, { cards: page.cards.map(card => changes.has(card) ?
                Object.assign({}, card, { rect: changes.get(card) }) : card) });
            return trial.cards.every((card, i) => !changes.has(page.cards[i]) ||
                (!card.editorLocked && this._spCanPlace(trial, card, card.rect)));
        },

        _spArrange(direction) {
            var page = this._spCurrentPage(), size = this._spReferenceSize(page), active = this._spCurrentCard();
            var items = this._spSelection().map(card => ({ card, rect: h.rotateRect(card.rect, size, page.rotation) }));
            var horizontal = direction < 3 || direction === 6 || direction === 8;
            var key = horizontal ? 'x' : 'y', span = horizontal ? 'w' : 'h';
            items.sort((a, b) => a.rect[key] - b.rect[key]);
            var low = items[0].rect[key], high = Math.max(...items.map(item => item.rect[key] + item.rect[span]));
            var gap = (high - low - items.reduce((sum, item) => sum + item.rect[span], 0)) / (items.length - 1);
            var cursor = low, target = items.find(item => item.card === active).rect[span], changes = new Map();
            items.forEach(function(item) {
                var rect = item.rect;
                if (direction < 6) rect[key] = Math.round(low + (high - low - rect[span]) * (direction % 3) / 2);
                else if (direction < 8) { rect[key] = Math.round(cursor); cursor += gap + rect[span]; }
                else rect[span] = target;
                changes.set(item.card, h.unrotateRect(rect, size, page.rotation));
            });
            if (!this._spBatchFits(page, changes)) {
                this._spSetLayoutError('检查锁定、尺寸及 8 px 间距'); return;
            }
            if (items.some(item => !same(item.card.rect, changes.get(item.card)))) this._spMutate(() => {
                changes.forEach((rect, card) => { card.rect = rect; if (direction >= 8) card.size = 'custom'; });
            });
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
                x: card.rect?.x ?? edge, y: card.rect?.y ?? edge,
                w: h.clamp(w, min.w, size.width - 16), h: h.clamp(height, min.h, size.height - 16)
            }, size);
        },

        _spPlaceCard(page, card, point, preserve) {
            var size = this._spReferenceSize(page), min = minimum(card, size);
            var rect = this._spPresetRect(card, page);
            var full = !page.cards.length && (card.kind === 'voice-chat' || card.kind === 'motor');
            if (!preserve && !full && recommended[card.kind] && size.width >= 480 && size.height >= 480) {
                rect.w = min.w; rect.h = min.h; card.size = 'custom';
            }
            if (preserve && card.rect) {
                rect = { ...card.rect };
                if (this._spCanPlace(page, card, rect)) return true;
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
            if (preserve || card.kind !== 'voice-chat') return false;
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
                this._spSetLayoutError('请拖到导航栏上方'); return;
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
                if (commit) { input.value = rect[key]; notice('像素值无效'); }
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
                this._spSetLayoutError(blockedNotice);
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
            if (commit && value !== rect[key]) notice('已调整 · ' + position(rect));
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
                this._spSetLayoutError(blockedNotice); return;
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

        _spCancelInteraction(leaving) {
            var model = this._spEnsureModel();
            // Leaving discards the tentative rect. A redraw would start fresh history requests.
            if (model.pointer && (leaving || model.pointer.marquee)) { model.pointer.cleanup(); model.pointer = null; }
            if (model.pointer) this._spPointerUp({ type: 'pointercancel' });
            if (model.preview) {
                model.preview = false;
                if (!leaving && screenElement('sp-preview-toggle')) this._spRenderAll();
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
            var selected = this._spSelection();
            if (selected.length < 2 || !selected.includes(card)) {
                model.groupPage = null;
                selected = [card];
            }
            var resize = event.target.closest('[data-sp-resize]');
            model.selectedCardId = card.id;
            model.propertyMode = 'component';
            this._spRenderInspector();
            this._spSetLayoutError('');
            canvas.querySelectorAll('.sp-panel-card').forEach(function(item) { item.classList.toggle('is-selected', selected.some(c => c.id === item.dataset.cardId)); });
            canvas.classList.add('is-dragging');
            var cancel = () => this._spCancelInteraction();
            var release = h._spTrackPointer(e => this._spPointerMove(e), e => this._spPointerUp(e), cancel, element);
            model.pointer = {
                pointerId: event.pointerId, page: page, card: card, element: element,
                resize: !!resize,
                direction: resize?.dataset.spResize || '',
                ratio: screenElement('sp-ratio')?.checked,
                group: selected.length > 1 && !resize ? selected : null,
                startX: event.clientX, startY: event.clientY, original: card.rect,
                size: size, display: h.rotateRect(card.rect, size, page.rotation),
                last: card.rect, moved: false,
                cleanup() {
                    release();
                    canvas.classList.remove('is-dragging');
                    canvas.style.removeProperty('--sp-guide-x');
                    canvas.style.removeProperty('--sp-guide-y');
                    if (element.hasPointerCapture?.(event.pointerId)) element.releasePointerCapture(event.pointerId);
                }
            };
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
            var display = { ...p.display }, step = grid(model);
            if (p.resize) {
                var min = minimum(card, p.size), sideways = page.rotation === 90 || page.rotation === 270;
                var minWidth = sideways ? min.h : min.w, minHeight = sideways ? min.w : min.h;
                if (minWidth > output.width - display.x - edge || minHeight > output.height - display.y - edge) {
                    notice(blockedNotice); return;
                }
                var dir = p.direction === 'true' ? 'se' : p.direction;
                var west = dir.includes('w'), north = dir.includes('n');
                var maxWidth = west ? display.x + display.w - edge : output.width - display.x - edge;
                var maxHeight = north ? display.y + display.h - edge : output.height - display.y - edge;
                if (west || dir.includes('e')) display.w = h.clamp(h.snap(display.w + (west ? -dx : dx), step), minWidth, maxWidth);
                if (north || dir.includes('s')) display.h = h.clamp(h.snap(display.h + (north ? -dy : dy), step), minHeight, maxHeight);
                if (p.ratio) {
                    var factor = Math.abs(display.w - p.display.w) > Math.abs(display.h - p.display.h) ?
                        display.w / p.display.w : display.h / p.display.h;
                    factor = h.clamp(factor, Math.max(minWidth / p.display.w, minHeight / p.display.h),
                        Math.min(maxWidth / p.display.w, maxHeight / p.display.h));
                    display.w = Math.round(p.display.w * factor);
                    display.h = Math.round(p.display.h * factor);
                }
                if (west) display.x += p.display.w - display.w;
                if (north) display.y += p.display.h - display.h;
            } else {
                display.x = h.snap(display.x + dx, step);
                display.y = h.snap(display.y + dy, step);
                if (!model.freePixels) {
                    var canvas = p.element.parentElement;
                    ['x','y'].forEach(function(key) {
                        var span = key === 'x' ? 'w' : 'h', total = key === 'x' ? output.width : output.height;
                        var targets = [total / 2];
                        page.cards.forEach(function(other) {
                            if (other === card || p.group?.includes(other)) return;
                            var r = h.rotateRect(other.rect, p.size, page.rotation);
                            targets.push(r[key], r[key] + r[span] / 2, r[key] + r[span]);
                        });
                        var offset = 5, guide;
                        targets.forEach(function(target) {
                            [0,display[span] / 2,display[span]].forEach(function(anchor) {
                                var delta = Math.round(target - anchor - display[key]);
                                if (Math.abs(delta) < Math.abs(offset) && display[key] + delta >= edge &&
                                    display[key] + display[span] + delta <= total - edge) {
                                    offset = delta; guide = target;
                                }
                            });
                        });
                        if (guide !== undefined) display[key] += offset;
                        canvas.style.setProperty('--sp-guide-' + key, guide === undefined ? '-10px' :
                            (100 * guide / total * (key === 'x' ? 1 : scale(output))) + '%');
                    });
                }
            }
            var rect = h.unrotateRect(fit(display, output), p.size, page.rotation);
            if (p.group) {
                var changes = new Map(p.group.map(item => [item, Object.assign({}, item.rect, {
                    x: item.rect.x + rect.x - p.original.x, y: item.rect.y + rect.y - p.original.y
                })]));
                p.blocked = !this._spBatchFits(page, changes);
                if (!p.blocked) {
                    p.changes = changes;
                    p.element.parentElement.querySelectorAll('[data-card-id]').forEach(el => {
                        if (el === p.element) return;
                        var item = p.group.find(candidate => candidate.id === el.dataset.cardId);
                        if (item) this._spApplyCardRect(el, { kind: item.kind, rect: changes.get(item) }, page, undefined, scale(output));
                    });
                }
            } else p.blocked = !this._spCanPlace(page, card, rect);
            p.element.classList.toggle('is-invalid', p.blocked);
            if (p.blocked) { notice(blockedNotice); return; }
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
            if (valid && model.multi && !p.resize && !p.moved) {
                this._spSelect(this._spSelection().filter(item => item !== p.card).map(item => item.id));
                this._spRenderAll();
                return;
            }
            if (valid && !same(p.last, p.original) && (p.changes ? this._spBatchFits(p.page, p.changes) : this._spCanPlace(p.page, p.card, p.last))) {
                this._spMutate(function() {
                    if (p.changes) p.changes.forEach((rect, item) => { item.rect = rect; });
                    else p.card.rect = p.last;
                    if (p.resize) p.card.size = 'custom';
                });
            } else this._spRenderAll();
            if (valid && !p.moved) this._spOpenProperties(false);
            if (valid && p.blocked) notice(blockedNotice);
        }
    };
    if (typeof AppState.registerModule === 'function') AppState.registerModule('screen-panel-geometry', methods);
    else Object.assign(AppState, methods);
})();
