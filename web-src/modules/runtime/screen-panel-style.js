// Loaded only when the palette opens. Reading saved backgrounds stays in the canvas module.
(function() {
    if (typeof AppState === 'undefined') return;
    const h = AppState._screenPanelModelHelpers;
    const { colorKeys, validHex, parseColor, designCatalog: { swatches } } = h;
    const create = tag => document.createElement(tag);
    function packArt(pixels, invert) {
        var bits = '', nibble = 0;
        for (var i = 0; i < 1024; i += 4) {
            var light = pixels[i] * 299 + pixels[i + 1] * 587 + pixels[i + 2] * 114 >= 128000;
            nibble = (nibble << 1) | Number(pixels[i + 3] >= 128 && light === invert);
            if (i % 16 === 12) { bits += nibble.toString(16); nibble = 0; }
        }
        return bits.toUpperCase();
    }

    // 4 x 4 RGB565 blocks with four two-bit indices per row. See ScreenPhoto.h.
    function encodePhoto(image) {
        const data = image.data;
        const bytes = new Uint8Array(data.length / 8);
        const rgb = i => (data[i] >> 3 << 11) | (data[i+1] >> 2 << 5) | (data[i+2] >> 3);
        // Two farthest-point passes preserve boundaries between colors of equal brightness.
        const distance = (a, b) => (data[a] - data[b]) ** 2 + 2 * (data[a+1] - data[b+1]) ** 2 +
            (data[a+2] - data[b+2]) ** 2;
        const far = (at, i) => {
            let p = at(0), best = distance(i, p);
            for (let j = 1; j < 16; ++j) {
                const d = distance(i, at(j));
                if (d > best) { p = at(j); best = d; }
            }
            return p;
        };
        h._spPhotoGrid(image, bytes, (view, offset, at) => {
            const lo = far(at, at(0)), hi = far(at, lo), span = distance(lo,hi);
            view.setUint16(offset, rgb(lo));
            view.setUint16(offset + 2, rgb(hi));
            for (let j = 0; j < 16; ++j) {
                const i = at(j);
                const k = span ? h.clamp(Math.round(1.5 * (1 + (distance(i,lo) - distance(i,hi)) / span)), 0, 3) : 0;
                bytes[offset + 4 + (j >> 2)] |= k << (2 * (j % 4));
            }
        });
        return btoa(String.fromCharCode(...bytes));
    }
    async function convertArt(file, crop, invert, photo, output, artCanvas) {
        if (file.size > 1024 * 1024) throw new Error();
        var header = new DataView(await file.slice(0, 24).arrayBuffer());
        if (header.getUint32(0) !== 0x89504e47 || header.getUint32(4) !== 0x0d0a1a0a ||
            header.getUint32(12) !== 0x49484452 || header.getUint32(16) > 2048 || header.getUint32(20) > 2048) throw new Error();
        var bitmap = await createImageBitmap(file);
        try {
            var canvas = artCanvas(photo), { width, height } = canvas;
            var ctx = canvas.getContext('2d', { alpha: !photo });
            // Sample a crop matching the rotated display, even for a square or portrait panel.
            const ratio = output ? output.width / output.height : width / height;
            const scale = (crop ? Math.max : Math.min)(ratio / bitmap.width, 1 / bitmap.height);
            const w = bitmap.width * scale * width / ratio, drawHeight = bitmap.height * scale * height;
            ctx.drawImage(bitmap, (width - w) / 2, (height - drawHeight) / 2, w, drawHeight);
            var image = ctx.getImageData(0, 0, width, height), pixels = image.data;
            if (photo && width > 48) return encodePhoto(image);
            return photo ? btoa(String.fromCharCode(...pixels.filter((_, i) => i % 4 !== 3))) : packArt(pixels, invert);
        } finally { bitmap.close(); }
    }

    const methods = {
        _spStyle(box, mode, item, page, makeButton, artCanvas) {
            const model = this._spEnsureModel(), { capabilities, config } = model;
            const component = mode === 'component', settings = config.settings;
            const theme = mode !== 'global' && page.themeId || settings.themeId;
            var defaults = theme === 'light' ? ['#f4f7f9','#ffffff','#1c2226','#007a74'] :
                theme === 'high-contrast' ? ['#000000','#080808','#ffffff','#00a8ff'] :
                ['#0b111b','#1a2636','#eef6fc','#45c9da'];
            const colors = { ...settings.palette, ...(component && page.palette), ...item.palette };
            const keys = component ? colorKeys.slice(1) : colorKeys;
            const templates = create('select');
            templates.id = 'sp-palette-template';
            templates.setAttribute('aria-label', '配色模板');
            templates.add(new Option('选择配色模板', ''));
            for (const [key, [name]] of Object.entries(swatches)) templates.add(new Option(name, key));
            box.appendChild(templates);
            var change = callback => this._spMutate(() => callback(item));
            const paint = callback => this._spMutate(() => (component ? this._spSelection() : [item]).forEach(callback));
            templates.onchange = event => {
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
                    value => paint(target => { target.palette = { ...target.palette, [key]: value }; }));
            });
            if (component && ['data','bar','gauge'].includes(item.kind) && !item.sourceRefs?.length) {
                var limit = create('label');
                limit.className = 'sp-field-stack';
                limit.innerHTML = '数值 ≥<input type="number" step="any" placeholder="留空关闭变色" id="sp-high-at">';
                var input = limit.querySelector('input');
                if (Number.isFinite(item.highAt)) input.value = item.highAt;
                input.onchange = () => {
                    if (!input.reportValidity()) return;
                    change(target => {
                        if (!input.value) { delete target.highAt; delete target.highColor; }
                        else { target.highAt = input.valueAsNumber; target.highColor ||= '#ff644e'; }
                    });
                };
                box.appendChild(limit);
                if (validHex(item.highColor)) row('highColor', '超限', item.highColor, value => change(target => { target.highColor = value; }));
            }
            const action = label => makeButton(label, 'fb-btn fb-btn-sm');
            const reset = action('恢复继承配色');
            reset.onclick = () => change(target => { delete target.palette; delete target.highAt; delete target.highColor; });
            box.appendChild(reset);
            if (capabilities?.pixelArt && (mode === 'page' || ['data','status','bar','gauge','line','weather','clock'].includes(item.kind))) {
                var art = create('div');
                art.className = 'sp-field-stack';
                art.innerHTML = '<label>' + (mode === 'page' ? '点阵背景' : '点阵角标') +
                    ' · 16×16 PNG<input id="sp-art-file" type="file" accept="image/png"></label>' +
                    '<label><input type="checkbox"> 居中裁剪</label><label><input type="checkbox"> 提取亮色</label>';
                var fileInput = art.querySelector('input'), flags = art.querySelectorAll('[type=checkbox]');
                const load = (fileInput, photo) => async () => {
                    var file = fileInput.files[0], loadId = model.loadId;
                    // Keep pending work on its own picker. Switching pages or
                    // starting a new selection must not leave a stale save lock.
                    fileInput.setCustomValidity(file ? '图片处理中' : '');
                    if (!file) return;
                    var active = () => fileInput.isConnected && fileInput.files[0] === file && this.currentPage === 'screen-panel' &&
                        model === this._spModel && loadId === model.loadId && !model.preview && !model.saving && !model.layoutSaving;
                    try {
                        const output = photo && photo[0] > 48 && h.rotatedSize(this._spReferenceSize(item), item.rotation);
                        var bits = await convertArt(file, photo || flags[0].checked, flags[1].checked, photo, output, artCanvas);
                        if (active()) change(target => { target[photo ? 'photo' : 'pixelArt'] = bits; });
                    } catch (_) {
                        if (active()) this._spSetMessage('PNG 限 1 MiB、2048×2048', 'error');
                    } finally {
                        if (fileInput.files[0] === file) fileInput.setCustomValidity('');
                    }
                };
                const addRemove = (key, title, field) => {
                    if (!item[key]) return;
                    const button = action(title);
                    button.onclick = () => change(target => { delete target[key]; });
                    field.after(button);
                };
                fileInput.onchange = load(fileInput);
                if (mode === 'page' && capabilities.photo) {
                    const label = create('label');
                    // A new ,"photo":"" property and its maximum on-disk reference cost 11 + 19 bytes.
                    const budget = 20480 - h.layoutBytes(h.sanitizeConfig(config, model.choices), model.revision)
                        + (item.photo ? item.photo.length : -30);
                    const limit = capabilities.photoWidth || 48;
                    const size = h.photoSizes.find(([w,,length]) => w <= limit && length <= budget);
                    label.innerHTML = '彩色背景 · ' + (size ? 'PNG 转 ' + size[0] + '×' + size[1] : '空间不足') + '（限一页）<input id="sp-photo" type="file" accept="image/png">';
                    const input = label.lastChild;
                    input.disabled = !size || config.pages.some(p => p !== item && p.photo);
                    input.onchange = load(input, size);
                    art.prepend(label);
                    addRemove('photo', '删除彩色背景', label);
                }
                addRemove('pixelArt', '删除点阵图', art.lastElementChild);
                box.appendChild(art);
            }
        }
    };
    if (typeof AppState.registerModule === 'function') AppState.registerModule('screen-panel-style', methods);
    else Object.assign(AppState, methods);
})();
