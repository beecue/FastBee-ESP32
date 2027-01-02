/**
 * On-demand peripheral save validation and resource preflight.
 */
(function() {
    /* screen-dsi:start */
    const jcNotice = 'UNVERIFIED · JC1060P470C 面板修订和复位脚待核验，仅供查阅，不能保存或启用。';
    /* screen-dsi:end */
    /* screen-rgb800:start */
    const directRgb = {
        rgbInitProfile: 'rgb_800x480', rgbFrequency: 18000000,
        hsyncPulseWidth: 1, hsyncBackPorch: 40, hsyncFrontPorch: 20,
        vsyncPulseWidth: 1, vsyncBackPorch: 10, vsyncFrontPorch: 5,
        hsyncIdleLow: false, vsyncIdleLow: false, pclkActiveNeg: true,
        controlBackend: 'none', controlSda: -1, controlScl: -1, controlAddress: 0,
        controlResetMask: 0, controlBacklightMask: 0, controlEnableMask: 0,
        controlBuzzerMask: 0, controlInactiveMask: 0, controlTouchIntMask: 0
    };
    /* screen-rgb800:end */
    function osptekSignals() {
        return { rgbDe: 47, rgbVsync: 21, rgbHsync: 14, rgbPclk: 48,
            rgbDataPins: [0,12,11,10,9,46,3,20,19,8,18,17,16,15,7,6] };
    }
    AppState.registerModule('peripheral-save', {
        /* screen-xpt:start */
        _displaySpiMin(driver, touch, limits) {
            return Math.max(limits.spiFrequencyMin || 1000000,
                touch && touch.backend !== 'none' ? driver?.touchSpiFrequencyMin || 0 : 0,
                touch?.touchSpiFrequencyMin || 0);
        },
        _xptCalibration(params, data) {
            const el = id => document.getElementById(id);
            if (el('display-touch-backend').value !== 'xpt2046') return;
            const fields = [
                ['Cs', '触摸 CS', 63], ['Miso', '触摸 MISO', 63],
                ['Int', 'IRQ（未接 -1）', 63, -1], ['SwapXY', '交换轴（0 否 / 1 是）', 1],
                ['XMin', '左端'], ['XMax', '右端'], ['YMin', '上端'], ['YMax', '下端']
            ];
            let box = el('display-xpt-fields');
            if (!data) {
                if (box && box._session === this._periphFormSession && !params) return;
                box?.remove();
                el('display-touch-fields').insertAdjacentHTML('afterend',
                    '<div id="display-xpt-fields" class="fb-grid-2"><p>共用 MOSI 和 SCLK。交换轴后填未旋转屏幕边缘实测 ADC 值（0 到 4095）。</p>' +
                    fields.map(([key, label, max = 4095, min = 0]) => '<label class="fb-form-group">' + label +
                        '<input id="display-xpt-touch' + key + '" type="number" min="' + min + '" max="' + max + '"></label>').join('') + '</div>');
                box = el('display-xpt-fields');
                box._session = this._periphFormSession;
            }
            if (!box) return '请确认触摸校准值';
            for (const input of box.querySelectorAll('input')) {
                const key = input.id.slice(12);
                if (!data) input.value = params?.[key] ?? params?.pins?.[key] ?? (input.min < 0 ? -1 : '');
                else if (input.value && input.validity.valid) data[key] = Number(input.value);
                else return '请检查 ' + key;
            }
            if (!data) return;
            const pins = [data.mosi, data.sclk, data.cs, data.dc, data.rst, data.backlight,
                data.touchCs, data.touchMiso, data.touchInt].filter(pin => pin >= 0);
            if (new Set(pins).size !== pins.length || Math.abs(data.touchXMin - data.touchXMax) < 512 ||
                Math.abs(data.touchYMin - data.touchYMax) < 512) return '触摸引脚不能重复，各轴跨度至少 512';
        },
        /* screen-xpt:end */
        /* screen-dsi:start */
        _jcDisplayCandidate() {
            const options = this._getPeripheralTypeDescriptor(56)?.driverOptions;
            return Array.isArray(options) && options.find(d => d?.backend === 'dsi' && d.driver === 'jd9165');
        },
        /* screen-dsi:end */
        _prepareDisplay(saved) {
            var params = saved && typeof saved === 'object' ? saved : null;
            var pins = params && params.pins && typeof params.pins === 'object' ? params.pins : {};
            var descriptor = this._getPeripheralTypeDescriptor(56) || {};
            /* screen-dsi:start */
            const candidate = this._jcDisplayCandidate();
            const original = document.getElementById('display-dsi-original');
            if (candidate || original) {
                const group = document.getElementById('display-params');
                const displaySelected = document.getElementById('peripheral-type-input')?.value === '56';
                if (candidate) {
                    // Keep ordinary controls and their existing listeners outside the active form.
                    if (displaySelected) document.getElementById('save-peripheral-btn').disabled = true;
                    const template = original || document.createElement('template');
                    template.id = 'display-dsi-original';
                    if (!original) template.content.append(...group.childNodes);
                    const notice = document.createElement('div');
                    notice.className = 'u-hint-bar u-hint-bar-warning';
                    notice.textContent = jcNotice;
                    group.replaceChildren(template, notice);
                    if (candidate.verificationStatus === 'UNVERIFIED' && candidate.requiresPsram === true &&
                        candidate.minWidth === 1024 && candidate.maxWidth === 1024 &&
                        candidate.minHeight === 600 && candidate.maxHeight === 600 &&
                        descriptor.driverOptions.length === 1) {
                        group.insertAdjacentHTML('beforeend',
                            '<h4>候选接线 · JD9165 / MIPI DSI · 1024 × 600</h4>' +
                            '<p>示例屏幕复位 GPIO5，图纸标 GPIO0，待核实。背光 GPIO23。SPI 的 MOSI、SCLK、CS、DC 均为 -1。</p>' +
                            '<p>GT911 轮询，SDA GPIO7，SCL GPIO8，100 kHz。触摸 INT、RST 均为 -1，不驱动 GPIO21/22。</p>');
                    } else {
                        notice.textContent += '档案不匹配，已隐藏接线。';
                    }
                    return;
                }
                group.replaceChildren(original.content);
                if (displaySelected) this._updatePeripheralTypeAvailability(56);
            }
            /* screen-dsi:end */
            if (!descriptor.driverOptions?.length) return;
            var limits = descriptor.configLimits || {};
            var osptek = descriptor.driverOptions?.some(function(d) { return d.rgbInitProfile === 'osptek_395_st7701s'; });
            var touchSelect = document.getElementById('display-touch-backend');
            document.getElementById('display-board-hint')?.classList.toggle('is-hidden', !osptek);
            if (osptek) {
                // Only the dedicated firmware advertises this fixed wiring.
                var initial = !touchSelect?.querySelector('option[value="ft6336u"]');
                params = {
                    backend: 'rgb', driver: 'st7701', rgbInitProfile: 'osptek_395_st7701s',
                    touchBackend: params?.touchBackend || (initial ? 'ft6336u' : touchSelect.value),
                    rotation: params?.rotation, bufferLines: params?.bufferLines, brightness: params?.brightness,
                    width: 480, height: 480, colorDepth: 16, i2cFrequency: 100000, backlightActiveHigh: true,
                    rgbFrequency: params?.rgbFrequency ?? (initial ? 12000000 : undefined),
                    hsyncFrontPorch: 20, hsyncPulseWidth: 10, hsyncBackPorch: 10,
                    vsyncFrontPorch: 10, vsyncPulseWidth: 10, vsyncBackPorch: 10,
                    hsyncIdleLow: false, vsyncIdleLow: false, pclkActiveNeg: false,
                    controlBackend: 'pca9557', controlAddress: 25, controlCsMask: 128,
                    controlBacklightMask: 64, controlResetMask: 0, controlEnableMask: 0,
                    controlBuzzerMask: 0, controlTouchIntMask: 0, controlInactiveMask: 0
                };
                pins = { mosi: 39, sclk: 38, cs: -1, dc: -1, rst: -1, backlight: -1,
                    touchSda: 5, touchScl: 4, touchInt: -1, touchRst: -1, controlSda: 5, controlScl: 4,
                    ...osptekSignals() };
            }
            var setBounds = function(id, min, max) {
                var input = document.getElementById(id);
                if (!input) return;
                if (min !== undefined) input.min = String(min);
                if (max !== undefined) input.max = String(max);
            };
            setBounds('display-width', limits.widthMin, limits.widthMax);
            setBounds('display-height', limits.heightMin, limits.heightMax);
            setBounds('display-buffer-lines', limits.bufferLinesMin, limits.bufferLinesMax);
            setBounds('display-brightness', limits.brightnessMin, limits.brightnessMax);
            setBounds('display-spi-frequency', limits.spiFrequencyMin, limits.spiFrequencyMax ?? 80000000);
            var fillSelect = function(id, options, current, labels) {
                var select = document.getElementById(id);
                if (!select || !Array.isArray(options)) return;
                current = current ?? select.value;
                select.innerHTML = options.map(function(option) {
                    var value = typeof option === 'object' ? (option.value || option.driver || option.backend || option.id || option.name) : option;
                    var label = typeof option === 'object' ? (option.label || option.displayName || value) : ((labels && labels[value]) || value);
                    if (option.verificationStatus === 'UNVERIFIED') label += '（待实物验证）';
                    return '<option value="' + escapeHtml(String(value)) + '">' + escapeHtml(String(label)) + '</option>';
                }).join('');
                if (current && Array.from(select.options).some(function(option) { return option.value === String(current); })) select.value = String(current);
            };
            var drivers = descriptor.driverOptions || [];
            var backends = Array.from(new Set(drivers.map(function(driver) { return driver.backend || 'spi_tft'; })));
            fillSelect('display-backend', backends, params?.backend, { spi_tft: 'SPI TFT', rgb: 'RGB565 (PSRAM)' });
            var backend = params?.backend || document.getElementById('display-backend')?.value || 'spi_tft';
            fillSelect('display-driver', drivers.filter(function(driver) { return !driver.backend || driver.backend === backend; }), params?.driver,
                { st7789: 'ST7789', ili9341: 'ILI9341', st7701: 'ST7701' });
            fillSelect('display-touch-backend', descriptor.touchOptions?.filter(t => !t.displayBackend || t.displayBackend === backend),
                params?.touchBackend, { none: '无触摸', gt911: 'GT911' });
            fillSelect('display-i2c-frequency', limits.i2cFrequencies, params?.i2cFrequency, { 100000: '100 kHz', 400000: '400 kHz' });
            if (params) {
                for (const key of ['backend', 'driver', 'touchBackend', 'width', 'height', 'rotation', 'colorDepth',
                    'bufferLines', 'brightness', 'spiFrequency', 'i2cFrequency', 'backlightChannel', 'mosi', 'sclk',
                    'cs', 'dc', 'rst', 'backlight', 'touchSda', 'touchScl', 'touchInt', 'touchRst']) {
                    const input = document.getElementById('display-' + key.replace(/[A-Z]/g, c => '-' + c.toLowerCase()));
                    const value = params[key] ?? pins[key];
                    if (input && value != null) input.value = String(value);
                }
            }
            const driverSelect = document.getElementById('display-driver');
            var selectedDriver = drivers.find(d => (d.driver || d.value) === driverSelect?.value && (!d.backend || d.backend === backend));
            if (saved && (!selectedDriver || !touchSelect?.value || (saved.driver && saved.driver !== driverSelect.value) ||
                (saved.backend && saved.backend !== backend) || (backend === 'rgb' && saved.rgbInitProfile &&
                    saved.rgbInitProfile !== (selectedDriver.rgbInitProfile || 'st7701_type1')))) {
                // Never turn an unsupported stored profile into the first advertised option.
                if (driverSelect) driverSelect.value = '';
                this.showInlineError('peripheral-error', '当前固件不支持所选显示或触摸组合');
                return;
            }
            for (const axis of ['Width', 'Height']) {
                const key = axis.toLowerCase(), id = 'display-' + key, input = document.getElementById(id);
                const min = selectedDriver?.['min' + axis] ?? limits[key + 'Min'];
                const max = selectedDriver?.['max' + axis] ?? limits[key + 'Max'];
                setBounds(id, min, max);
                if (!input) continue;
                input.readOnly = min != null && min === max;
                if (input.readOnly) input.value = String(min);
                else if (!params && Number(input.value) > max) input.value = input.defaultValue;
            }
            const spi = document.getElementById('display-spi-frequency');
            if (spi && selectedDriver?.spiFrequencyMax) {
                spi.max = String(selectedDriver.spiFrequencyMax);
                if (!params && Number(spi.value) > selectedDriver.spiFrequencyMax) spi.value = '10000000';
            }
            var rgbFields = document.getElementById('display-rgb-fields');
            var rgbInputs = document.getElementById('display-rgb-inputs');
            /* screen-rgb800:start */
            const direct = selectedDriver?.rgbInitProfile === directRgb.rgbInitProfile;
            for (const key of ['mosi', 'sclk', 'cs', 'dc', 'spi-frequency']) {
                const field = document.getElementById('display-' + key);
                if (!field) continue;
                field.disabled = direct;
                field.closest('.fb-form-group')?.classList.toggle('is-hidden', direct);
            }
            if (rgbInputs && rgbInputs.dataset.direct !== String(direct)) {
                // Recreate timing/control defaults on profile changes, never reuse ST7701 commands.
                rgbInputs.replaceChildren();
                rgbInputs.dataset.direct = String(direct);
            }
            /* screen-rgb800:end */
            if (rgbInputs && !rgbInputs.children.length) {
                var fields = [
                    ['rgbInitProfile', '初始化序列', 'st7701_type1'],
                    ['rgbFrequency', '像素时钟 Hz (1M-16M)', 12000000],
                    ['hsyncFrontPorch', '水平前沿', 10], ['hsyncPulseWidth', '水平脉宽', 8], ['hsyncBackPorch', '水平后沿', 50],
                    ['vsyncFrontPorch', '垂直前沿', 10], ['vsyncPulseWidth', '垂直脉宽', 8], ['vsyncBackPorch', '垂直后沿', 20],
                    ['hsyncIdleLow', 'HSYNC 空闲低', false], ['vsyncIdleLow', 'VSYNC 空闲低', false], ['pclkActiveNeg', 'PCLK 下降沿有效', false],
                    ['controlBackend', '辅助控制器', 'none'], ['controlAddress', '控制器地址 (十进制)', 0],
                    ['controlResetMask', '复位掩码', 0], ['controlBacklightMask', '背光掩码', 0], ['controlEnableMask', '使能掩码', 0],
                    ['controlBuzzerMask', '蜂鸣器掩码（仅 CH32V003）', 0],
                    ['touchBuzzerDurationMs', '触摸提示音时长', 30],
                    ['controlInactiveMask', '保持低电平掩码（与其他掩码不重叠）', 0],
                    ['controlTouchIntMask', 'GT911 INT 同步掩码（单一位）', 0],
                    ['controlSda', '控制 SDA', -1], ['controlScl', '控制 SCL', -1],
                    ['rgbDe', 'DE', -1], ['rgbVsync', 'VSYNC', -1], ['rgbHsync', 'HSYNC', -1], ['rgbPclk', 'PCLK', -1]
                ];
                if (osptek) fields.push(['controlCsMask', '屏幕片选掩码', 128]);
                for (var index = 0; index < 16; index++) fields.push(['rgbData' + index, 'D' + index, -1]);
                rgbInputs.innerHTML = fields.map(function(field) {
                    var name = field[0], label = field[1], value = field[2], id = 'display-' + name;
                    var input = name === 'controlBackend' ? '<select id="' + id + '"><option value="none">无</option><option value="tca9554">TCA9554</option><option value="ch32v003">CH32V003</option></select>' :
                        '<input id="' + id + '" type="' + (typeof value === 'boolean' ? 'checkbox' : (typeof value === 'number' ? 'number' : 'text')) +
                        '" value="' + value + '"' + (name === 'rgbInitProfile' ? ' readonly' : '') + '>';
                    if (osptek && name === 'controlBackend') input = '<select id="' + id + '"><option value="pca9557">PCA9557</option></select>';
                    if (osptek && name === 'rgbFrequency') {
                        label = '像素时钟（试验值）';
                        input = '<select id="' + id + '">' + [12, 16, 21].map(function(mhz) {
                            return '<option value="' + (mhz * 1000000) + '">' + mhz + ' MHz</option>';
                        }).join('') + '</select>';
                    }
                    if (name === 'touchBuzzerDurationMs') {
                        input = '<select id="' + id + '">' + [20, 30, 60, 100, 150].map(function(ms) {
                            return '<option value="' + ms + '"' + (ms === 30 ? ' selected' : '') + '>' + ms + ' ms</option>';
                        }).join('') + '</select><small class="fb-text-muted">板载蜂鸣器为固定音量；缩短提示音可减少打扰。仅用于触摸反馈。</small>';
                    }
                    var hidden = osptek && ['controlBuzzerMask', 'touchBuzzerDurationMs', 'controlTouchIntMask'].includes(name);
                    /* screen-rgb800:start */
                    if (direct && name === 'rgbFrequency') label = '像素时钟 Hz（固定）';
                    if (direct && (name.startsWith('control') || name === 'touchBuzzerDurationMs')) hidden = true;
                    /* screen-rgb800:end */
                    return '<div class="fb-form-group' + (hidden ? ' is-hidden' : '') + '"><label for="' + id + '">' + label + '</label>' + input + '</div>';
                }).join('');
            }
            if (rgbFields) {
                rgbFields.classList.toggle('is-hidden', backend !== 'rgb');
                rgbFields.querySelectorAll('input,select').forEach(function(input) {
                    input.disabled = backend !== 'rgb' || (osptek && input.id !== 'display-rgbFrequency');
                    var key = input.id.slice(8);
                    var dataIndex = key.match(/^rgbData(\d+)$/);
                    var value = dataIndex ? pins.rgbDataPins?.[Number(dataIndex[1])] : (params?.[key] ?? pins[key]);
                    /* screen-rgb800:start */
                    if (direct && Object.hasOwn(directRgb, key)) {
                        input.disabled = true;
                        value = directRgb[key];
                    }
                    /* screen-rgb800:end */
                    if (key === 'touchBuzzerDurationMs' && params) {
                        value = params?.[key] ?? 30;
                        if (Number.isInteger(value) && value >= 20 && value <= 150 &&
                            !Array.from(input.options).some(function(option) { return option.value === String(value); })) {
                            input.add(new Option(value + ' ms', String(value)));
                        }
                    }
                    if (value !== undefined) {
                        if (input.type === 'checkbox') input.checked = value === true;
                        else input.value = String(value);
                    }
                });
            }
            if (params && params.backlightActiveHigh !== undefined) {
                var activeHigh = document.getElementById('display-backlight-active-high');
                if (activeHigh) activeHigh.checked = !!params.backlightActiveHigh;
            }
            const toggleFields = (id, hide) => {
                const fields = document.getElementById(id);
                if (!fields) return;
                fields.classList.toggle('is-hidden', hide);
                fields.querySelectorAll('input, select').forEach(input => { input.disabled = hide; });
            };
            const updateTouch = values => {
                var touchBackend = touchSelect?.value || 'none';
                /* screen-xpt:start */
                if (spi) spi.min = String(this._displaySpiMin(selectedDriver,
                    descriptor.touchOptions?.find(t => t.backend === touchBackend), limits));
                if (touchBackend === 'xpt2046') {
                    this._xptCalibration(values);
                    touchBackend = 'none'; // Hide the I2C transport controls.
                } else document.getElementById('display-xpt-fields')?.remove();
                /* screen-xpt:end */
                toggleFields('display-touch-fields', osptek || touchBackend === 'none');
            };
            if (touchSelect) touchSelect.onchange = () => updateTouch();
            updateTouch(params);
            if (osptek) {
                ['backend', 'driver', 'width', 'height', 'i2c-frequency', 'mosi', 'sclk', 'cs', 'dc', 'rst',
                    'backlight', 'touch-sda', 'touch-scl', 'touch-int', 'touch-rst', 'spi-frequency'].forEach(function(key) {
                    var field = document.getElementById('display-' + key);
                    if (field) field.disabled = true;
                });
                document.getElementById('display-brightness')?.closest('.fb-form-group')?.classList.add('is-hidden');
            }
            const backlight = document.getElementById('display-backlight');
            if (backlight) {
                backlight.oninput = () => {
                    const pin = backlight.valueAsNumber;
                    toggleFields('display-backlight-fields', !Number.isInteger(pin) || pin < 0 || pin > 63);
                };
                backlight.oninput();
            }
        },

        _peripheralConfigFingerprint(data) {
            var normalized = {};
            Object.keys(data || {}).sort().forEach(function(key) { normalized[key] = data[key]; });
            return JSON.stringify(normalized);
        },

        _isUnsupportedPeripheralPreflight(err) {
            var status = Number(err && (err.status ?? err.statusCode ?? err.response?.status));
            return status === 404 || status === 405 || status === 501;
        },

        _normalizePeripheralPreflight(response) {
            var data = response && response.data !== undefined ? response.data : response;
            data = data && typeof data === 'object' ? data : {};
            var normalizeIssues = function(items, fallbackSeverity) {
                if (!Array.isArray(items)) return [];
                return items.map(function(issue) {
                    if (issue && typeof issue === 'object') {
                        return Object.assign({ severity: fallbackSeverity }, issue);
                    }
                    return { severity: fallbackSeverity, message: String(issue) };
                });
            };
            var issues = normalizeIssues(
                Array.isArray(data.issues) ? data.issues : response?.issues,
                'info'
            );
            var explicitErrors = normalizeIssues(
                Array.isArray(data.errors) ? data.errors : response?.errors,
                'error'
            );
            var explicitWarnings = normalizeIssues(
                Array.isArray(data.warnings) ? data.warnings : response?.warnings,
                'warning'
            );
            issues = issues.concat(explicitErrors, explicitWarnings);
            var severity = function(issue) { return String(issue?.severity || issue?.level || '').toLowerCase(); };
            var errors = issues.filter(function(issue) { return severity(issue) === 'error'; });
            var confirmationIssues = issues.filter(function(issue) {
                var level = severity(issue);
                return level.indexOf('confirm') >= 0 || issue?.requiresConfirmation === true || level === 'warning';
            });
            var allowed = data.valid !== false && response?.valid !== false &&
                data.allowed !== false && response?.allowed !== false && errors.length === 0;
            var requiresConfirmation = data.requiresConfirmation === true || response?.requiresConfirmation === true || confirmationIssues.length > 0;
            return {
                allowed: allowed,
                requiresConfirmation: requiresConfirmation,
                issues: issues,
                claims: Array.isArray(data.claims) ? data.claims : [],
                resourceDiff: data.resourceDiff || data.diff || null,
                acknowledgements: Number(data.requiredAcknowledgements ?? data.acknowledgements ?? response?.requiredAcknowledgements ?? 0) || 0
            };
        },

        _renderPeripheralPreflight(result, mode) {
            var element = document.getElementById('peripheral-preflight-result');
            if (!element) return;
            element.textContent = '';
            element.className = 'u-hint-bar ' + (mode === 'error' || mode === 'warning'
                ? 'u-hint-bar-warning' : (mode === 'success' ? 'u-hint-bar-success' : 'u-hint-bar-info'));
            var title = document.createElement('strong');
            title.textContent = mode === 'error' ? '保存前预检未通过'
                : (mode === 'legacy' ? '兼容模式' : (result.requiresConfirmation ? '预检需要确认' : '保存前预检通过'));
            element.appendChild(title);
            var details = [];
            (result.issues || []).forEach(function(issue) {
                details.push(issue.message || issue.code || String(issue));
            });
            if (result.resourceDiff) {
                var deltaCount = function(value) {
                    if (Array.isArray(value)) return value.length;
                    if (value && typeof value === 'object') return Object.keys(value).length;
                    return value;
                };
                var added = deltaCount(result.resourceDiff.added ?? result.resourceDiff.add ?? result.resourceDiff.addedCount);
                var removed = deltaCount(result.resourceDiff.removed ?? result.resourceDiff.remove ?? result.resourceDiff.removedCount);
                if (added !== undefined || removed !== undefined) details.push('资源变化: +' + (added || 0) + ' / -' + (removed || 0));
            } else if (result.claims && result.claims.length) {
                details.push('本次将占用 ' + result.claims.length + ' 项资源');
            }
            if (result.allowed && result.requiresConfirmation) {
                details.push('确认提示信息无误后，请再次点击“确认并保存”');
            }
            if (details.length) {
                var list = document.createElement('ul');
                details.forEach(function(detail) {
                    var item = document.createElement('li');
                    item.textContent = detail;
                    list.appendChild(item);
                });
                element.appendChild(list);
            }
        },

        async _runPeripheralPreflight(data) {
            const session = this._periphFormSession;
            const token = session.pendingSave;
            const stale = () => session !== this._periphFormSession || session.pendingSave !== token;
            var fingerprint = this._peripheralConfigFingerprint(data);
            if (this._periphPreflightFingerprint === fingerprint) {
                data.confirmWarnings = 1;
                if (this._periphPreflightAcknowledgements) data.acknowledgements = this._periphPreflightAcknowledgements;
                return true;
            }
            try {
                var post = (typeof apiPostSilent === 'function') ? apiPostSilent : apiPost;
                var response = await post('/api/peripherals/preflight', Object.assign({
                    operation: document.getElementById('peripheral-original-id')?.value ? 'update' : 'add'
                }, data));
                if (stale()) return false;
                if (!response || response.success === false) throw new Error(response?.message || response?.error || '预检失败');
                var result = this._normalizePeripheralPreflight(response);
                this._renderPeripheralPreflight(
                    result,
                    result.allowed ? (result.requiresConfirmation ? 'warning' : 'success') : 'error'
                );
                if (!result.allowed) {
                    return false;
                }
                if (result.requiresConfirmation) {
                    this._periphPreflightFingerprint = fingerprint;
                    this._periphPreflightAcknowledgements = result.acknowledgements;
                    return false;
                }
                this._periphPreflightFingerprint = '';
                this._periphPreflightAcknowledgements = 0;
                return true;
            } catch (err) {
                if (stale()) return false;
                if (!this._isUnsupportedPeripheralPreflight(err)) throw err;
                var status = Number(err && (err.status ?? err.statusCode ?? err.response?.status));
                this._renderPeripheralPreflight({
                    requiresConfirmation: false,
                    issues: [{ message: '设备固件未提供独立预检（HTTP ' + status + '），继续由保存接口执行最终校验。' }],
                    claims: []
                }, 'legacy');
                this._periphPreflightFingerprint = '';
                this._periphPreflightAcknowledgements = 0;
                return true;
            }
        },

        _h1FieldError(field, value) {
            if (!field) return '固件未提供参数描述，请刷新并使用配套固件';
            let valid = false;
            if (field.type === 'reference') valid = typeof value === 'string' &&
                (!field.required || value.length > 0) && !value.includes('\0') &&
                Number.isInteger(field.maxBytes) && new TextEncoder().encode(value).length <= field.maxBytes;
            else if (field.type === 'boolean') valid = typeof value === 'boolean';
            else if (field.type === 'integer' || field.type === 'number') valid =
                typeof value === 'number' && Number.isFinite(value) &&
                (field.type !== 'integer' || Number.isInteger(value)) &&
                (field.min === undefined || value >= field.min) &&
                (field.exclusiveMin === undefined || value > field.exclusiveMin) &&
                (field.max === undefined || value <= field.max);
            const labels = {address: 'I2C 地址', sampleInterval: '采样间隔', busPeripheralId: 'I2C 总线',
                resetPeripheralId: 'RESET 引用', oePeripheralId: 'OE 引用', channelMask: '通道掩码',
                pwmHz: '共享频率', clockHz: '振荡器频率', minAngle: '最小角度', maxAngle: '最大角度',
                minPulseUs: '最小脉宽', maxPulseUs: '最大脉宽', openDrain: '开漏模式'};
            return valid ? '' : (labels[field.key] || field.key) + ' 不在固件允许范围内' + (field.unit ? '（' + field.unit + '）' : '');
        },

        _collectPca9685Config(data) {
            const descriptor = this._getPeripheralTypeDescriptor(57);
            if (descriptor?.configSchemaVersion !== 1 || !Array.isArray(descriptor.configFields) ||
                descriptor.configFields.length !== 11) return '固件未提供完整 PCA9685 参数描述，请刷新并使用配套固件';
            const aliases = {busPeripheralId: 'bus-id', oePeripheralId: 'oe-id'};
            const params = {};
            for (const field of descriptor.configFields) {
                const input = document.getElementById('pca9685-' + (aliases[field.key] || field.key));
                const text = input?.value?.trim() || '';
                const value = field.type === 'boolean' ? (input ? input.checked === true : null) :
                    field.type === 'reference' ? text : text ? Number(text) : NaN;
                const error = this._h1FieldError(field, value);
                if (error) return error;
                params[field.key] = value;
            }
            if ((descriptor.excludedAddresses || []).includes(params.address) ||
                params.busPeripheralId === params.oePeripheralId ||
                params.minAngle >= params.maxAngle || params.minPulseUs >= params.maxPulseUs)
                return '请选择不同的 I2C 总线和专用 OE；地址不得为保留地址，角度与脉宽范围须递增';
            data.pins = '';
            data.pca9685 = JSON.stringify(params);
            return '';
        },

        _collectI2cDriverConfig(data, type) {
            const prefix = type === 55 ? 'io-expander' : 'generic-sensor';
            const select = document.getElementById(prefix + '-driver');
            const name = select?.value || '';
            const meta = this._getPeripheralDriverMeta(type, name);
            if (!meta || select?.selectedOptions[0]?.disabled) return '请选择当前固件支持的驱动';
            data.driverName = String(meta.name).toUpperCase();
            data.driver = data.driverName;
            data.busPeripheralId = document.getElementById(prefix + '-bus-id')?.value || '';
            if (type === 55) {
                if (meta.configSchemaVersion !== 1 || !Array.isArray(meta.configFields))
                    return '固件未提供 IO 扩展器参数描述，请刷新并使用配套固件';
                data.resetPeripheralId = meta.requiresResetReference ? document.getElementById('io-expander-reset-id')?.value || '' : '';
                if (meta.requiresResetReference && !data.resetPeripheralId) return '请选择专用原生 RESET 输出';
                for (const key of meta.requiresResetReference ? ['busPeripheralId', 'resetPeripheralId'] : ['busPeripheralId']) {
                    const error = this._h1FieldError(meta.configFields.find(field => field.key === key), data[key]);
                    if (error) return error;
                }
                if (meta.groupActivation && data.enabled && !this._periphFormConfig?.enabled) return 'MCP 父设备请先取消启用并保存，添加通道后从列表整组启用';
            }
            if (data.busPeripheralId) data.pins = '';
            else if (!/^\d+\s*,\s*\d+$/.test(data.pins || '')) return '请按 SDA、SCL 填写两个引脚，或选择已配置的 I2C 总线';
            if (type === 55 && meta.name === 'PCA9557' && !/^5\s*,\s*4$/.test(data.pins || ''))
                return '板载 PCA9557 固定使用 SDA 5、SCL 4';
            const text = document.getElementById(prefix + '-address')?.value.trim() || '';
            const address = /^(?:0x[0-9a-f]+|\d+)$/i.test(text) ? Number(text) : NaN;
            if (type === 55) {
                const error = this._h1FieldError(meta.configFields.find(field => field.key === 'address'), address);
                if (error) return error;
            }
            const min = meta.addressMin ?? 0x08;
            const max = meta.addressMax ?? 0x77;
            if (!Number.isInteger(address) || address < min || address > max) return 'I2C 地址必须在 ' + this._formatI2cAddress(min) + ' 至 ' + this._formatI2cAddress(max) + ' 之间';
            if (Array.isArray(meta.addresses) && meta.addresses.length && !meta.addresses.some((item) => Number(item) === address)) return '该驱动支持的 I2C 地址为 ' + meta.addresses.map((item) => this._formatI2cAddress(item)).join('、');
            data.address = address;
            data.i2cAddress = address;
            data.frequency = type === 38 ? Number(this._periphFormConfig?.params?.frequency || 100000) : 100000;
            const interval = Number(document.getElementById(prefix + '-interval')?.value);
            if (type === 55) {
                const error = this._h1FieldError(meta.configFields.find(field => field.key === 'sampleInterval'), interval);
                if (error) return error;
            } else {
                const minInterval = Math.max(100, Number(meta.minIntervalMs) || 0);
                if (!Number.isInteger(interval) || interval < minInterval || interval > 86400000) return '采样间隔不能小于 ' + minInterval + ' ms，且需在页面标注范围内';
            }
            data.sampleInterval = interval;
            if (type === 38) {
                const selectedChannel = document.getElementById('generic-sensor-channel')?.value || '';
                if (!(meta.channels || []).some((channel) => channel.name === selectedChannel)) return '请选择该驱动支持的测量通道';
                for (const param of meta.params || []) {
                    if (param.key === 'mode' && data.driver === 'MPU6050') continue;
                    const input = document.getElementById('generic-driver-' + param.key);
                    const value = input?.value.trim() === '' ? NaN : Number(input?.value);
                    const integer = ['integer', 'uint', 'int'].indexOf(param.type) >= 0;
                    const choices = param.choices || param.values;
                    if (!Number.isFinite(value) || (integer && !Number.isInteger(value)) ||
                        (param.min !== undefined && value < param.min) || (param.max !== undefined && value > param.max) ||
                        (Array.isArray(choices) && !choices.some((choice) => Number(typeof choice === 'object' ? choice.value : choice) === value))) {
                        return (input?.labels?.[0]?.textContent || param.label || param.key) + ' 不在驱动允许范围内';
                    }
                    data[param.key] = value;
                }
                if (data.driver === 'MPU6050') {
                    const channel = meta.channels.find((item) => item.name === selectedChannel);
                    data.mode = channel?.mode ? Number(channel.mode) - 1 : Number(this._periphFormConfig?.params?.mode || 0);
                }
                if (data.driver === 'INA226' && 2 * data.conversionTimeUs * data.averaging > 500000) {
                    return 'INA226 总转换时间不能超过 500 ms，请减少平均次数或转换时间';
                }
                // Match the float storage used by SensorConfigSupport.
                if (data.driver === 'INA226' && Math.fround(data.shuntResistance) * Math.fround(data.maxCurrent) > 0.0819175) {
                    return 'INA226 分流压降超过 81.9175 mV，请核对分流电阻和预期最大电流';
                }
                if (data.driver === 'ADS1115') {
                    const scanCount = Array.from({length:8}, (_, bit) => !!(data.scanMask & (1 << bit))).filter(Boolean).length;
                    if (scanCount > 4) return 'ADS1115 每轮最多选择 4 路输入组合';
                    const available = meta.channels.filter(channel => (!channel.singleMuxOnly || !data.scanMask) &&
                        (channel.scanMux === undefined || !!(data.scanMask & (1 << Number(channel.scanMux)))));
                    if (!available.some(channel => channel.name === selectedChannel)) return '请选择当前 ADS1115 轮询模式支持的测量通道';
                    const conversionBudget = Math.max(100, (scanCount || 1) * (2 * Math.ceil(1000 / data.dataRate) + 50));
                    if (interval < conversionBudget) return 'ADS1115 当前转换速率下采样间隔不能小于 ' + conversionBudget + ' ms';
                }
            }
            return '';
        },

        async savePeripheralConfig() {
            if (!this.guardDeveloperModeAction()) return;
            if (this._periphSaveBusy) return;
            const session = this._periphFormSession;
            const active = () => session && this._periphFormSession === session && this.currentPage === 'peripheral';
            if (!active() || session.loading) return;
            const originalId = document.getElementById('peripheral-original-id').value;
            const id = document.getElementById('peripheral-id-input').value.trim();
            const name = document.getElementById('peripheral-name-input').value.trim();
            const type = document.getElementById('peripheral-type-input').value;
            const enabled = document.getElementById('peripheral-enabled-input').checked ? 1 : 0;
            const pinsInput = document.getElementById('peripheral-pins-input');
            const pinsStr = pinsInput.disabled ? '' : pinsInput.value.trim();
            const errEl = document.getElementById('peripheral-error');
            const typeNum = parseInt(type, 10);
            /* screen-dsi:start */
            if (typeNum === 56 && (this._jcDisplayCandidate() || document.getElementById('display-dsi-original'))) {
                this.showInlineError(errEl, jcNotice);
                return;
            }
            /* screen-dsi:end */
            if (!this._isPeripheralTypeAvailable(typeNum)) {
                const message = Array.isArray(this._periphTypeCatalog)
                    ? '该外设类型当前不可用'
                    : '设备外设能力尚未加载，请稍后重试';
                this.showInlineError(errEl, message);
                if (!this._periphTypeCatalogLoading) this._loadPeripheralHardwareCapabilities();
                return;
            }
            if (!name || !type || (!pinsStr && !pinsInput.disabled && typeNum !== 60 && typeNum !== 51 && typeNum !== 38 && typeNum !== 55 && typeNum !== 56)) {
                this.showInlineError(errEl, !name ? '请填写外设名称' : '请填写外设引脚');
                return;
            }
            this.clearInlineError(errEl);
            const isEdit = originalId !== '';
            const finalId = isEdit ? originalId : (id || undefined);
            const data = { id: finalId, name: name, type: type, enabled: enabled, pins: pinsStr };
            // FASTBEE_CAMERA_SLOT_BEGIN
            if (typeNum === 39) {
                const slot = this._getPeripheralTypeDescriptor(typeNum)?.slotId;
                if (!slot || (isEdit && this._periphFormConfig?.params?.slotId !== slot)) {
                    this.showInlineError(errEl, '摄像头插槽不可用或已变更，请核对板级配置');
                    return;
                }
                data.slotId = slot;
                data.pins = '';
            }
            // FASTBEE_CAMERA_SLOT_END
            if (typeNum >= 11 && typeNum <= 21 && typeNum !== 15) {
                data.initialState = document.getElementById('gpio-initial-state')?.value || '0';
                if (typeNum === 17 || typeNum === 16) {
                    data.pwmFrequency = document.getElementById('gpio-pwm-freq')?.value || '1000';
                    data.pwmResolution = document.getElementById('gpio-pwm-resolution')?.value || '8';
                    data.defaultDuty = document.getElementById('gpio-default-duty')?.value || '0';
                    // AO 模拟量输出模式：勾选后 PWM 按 0-100% 百分比映射
                    if (document.getElementById('gpio-ao-mode')?.checked) {
                        data.aoMode = true;
                        data.aoMinPct = parseInt(document.getElementById('gpio-ao-min-pct')?.value || '0') || 0;
                        data.aoMaxPct = parseInt(document.getElementById('gpio-ao-max-pct')?.value || '100');
                        if (isNaN(data.aoMaxPct)) data.aoMaxPct = 100;
                    }
                }
                if (typeNum === 12 && (document.getElementById('gpio-action-mode')?.value === '2')) {
                    data.passive = true;
                    data.pwmFrequency = document.getElementById('gpio-pwm-freq')?.value || '2700';
                    data.pwmResolution = document.getElementById('gpio-pwm-resolution')?.value || '8';
                }
                if (typeNum === 11 || typeNum === 13 || typeNum === 14 || typeNum === 18 || typeNum === 19 || typeNum === 20) {
                    data.debounceMs = document.getElementById('gpio-debounce-ms')?.value || '50';
                    data.inputMode = document.getElementById('gpio-input-mode')?.value || '0';
                    data.invertLogic = !!document.getElementById('gpio-invert-logic')?.checked;
                    data.reportMode = document.getElementById('gpio-report-mode')?.value || '0';
                    data.pairedInputId = (document.getElementById('gpio-paired-input-id')?.value || '').trim();
                    data.pairDebounceMs = document.getElementById('gpio-pair-debounce-ms')?.value || '200';
                }
                if (typeNum === 11 || typeNum === 12) {
                    data.ioSource = document.getElementById('gpio-io-source')?.value || 'gpio';
                    data.providerId = data.ioSource === 'expander' ? document.getElementById('gpio-provider-id')?.value || '' : '';
                    data.channel = data.ioSource === 'expander' ? Number(document.getElementById('gpio-provider-channel')?.value) : 0;
                    if (data.ioSource === 'expander') {
                        if (!data.providerId || !Number.isInteger(data.channel) || data.channel < 0 || document.getElementById('gpio-provider-channel')?.selectedOptions[0]?.disabled || document.getElementById('gpio-io-source')?.selectedOptions[0]?.disabled) {
                            this.showInlineError(errEl, '请选择固件支持的父扩展器和逻辑通道');
                            return;
                        }
                        data.pins = '';
                        data.inputMode = 0;
                        data.invertLogic = !!document.getElementById('gpio-invert-logic')?.checked;
                        data.passive = false;
                    }
                }
            } else if (typeNum === 1) {
                data.baudRate = document.getElementById('uart-baudrate')?.value || '115200';
                data.dataBits = document.getElementById('uart-databits')?.value || '8';
                data.stopBits = document.getElementById('uart-stopbits')?.value || '1';
                data.parity = document.getElementById('uart-parity')?.value || '0';
                /* ext:uartFrames:start */
                const frameMode = document.getElementById('uart-frame-mode')?.value ?? '0';
                if (frameMode !== '0') {
                    if (!['1', '2'].includes(frameMode) || data.dataBits !== '8' ||
                        !(Number(data.baudRate) >= 9600 && Number(data.baudRate) <= 115200)) {
                        this.showInlineError(errEl, '请确认已编入该格式，使用 8 数据位和 9600 至 115200 波特率');
                        return;
                    }
                    data.frameMode = frameMode;
                    for (const field of document.querySelectorAll('#uart-params [data-frame-key]')) {
                        if (field.disabled) continue;
                        if (!/^\d+$/.test(field.value) || !field.checkValidity()) {
                            this.showInlineError(errEl, '请在允许范围内填写所有专用帧参数');
                            return;
                        }
                        data[field.dataset.frameKey] = field.value;
                    }
                    if (frameMode === '1' && Number(data.frameOffset) + 2 > (Number(data.frameLength) || 96)) {
                        this.showInlineError(errEl, '载荷必须能容纳偏移后的两个字节');
                        return;
                    }
                }
                /* ext:uartFrames:end */
            } else if (typeNum === 2) {
                data.frequency = document.getElementById('i2c-frequency')?.value || '100000';
                data.address = document.getElementById('i2c-address')?.value || '0';
            } else if (typeNum === 3) {
                data.frequency = document.getElementById('spi-frequency')?.value || '1000000';
                data.mode = document.getElementById('spi-mode')?.value || '0';
            } else if (typeNum === 26 || typeNum === 15) {
                data.resolution = document.getElementById('adc-resolution')?.value || '12';
                data.attenuation = document.getElementById('adc-attenuation')?.value || '3';
                // 工业滤波和 AI 转换字段始终提交，允许编辑时明确恢复为默认值。
                var readAdcNumber = function (id, fallback) {
                    var value = parseFloat(document.getElementById(id)?.value ?? '');
                    return isFinite(value) ? value : fallback;
                };
                var readAdcInteger = function (id, fallback, min, max) {
                    var value = parseInt(document.getElementById(id)?.value ?? '', 10);
                    if (isNaN(value)) value = fallback;
                    return Math.max(min, Math.min(max, value));
                };
                data.sampleRate = readAdcInteger('adc-sample-rate', 0, 0, 65535);
                data.sampleCount = readAdcInteger('adc-sample-count', 1, 1, 16);
                data.filterMode = readAdcInteger('adc-filter-mode', 0, 0, 1);
                data.signalMode = readAdcInteger('adc-signal-mode', 0, 0, 4);
                data.conversionEnabled = !!document.getElementById('adc-conversion-enabled')?.checked;
                data.calibratedVoltage = !!document.getElementById('adc-calibrated-voltage')?.checked;
                data.clampEnabled = !!document.getElementById('adc-clamp-enabled')?.checked;
                data.decimalPlaces = readAdcInteger('adc-decimal-places', 2, 0, 6);
                data.inputMin = readAdcNumber('adc-input-min', 0);
                data.inputMax = readAdcNumber('adc-input-max', 0);
                data.engineeringMin = readAdcNumber('adc-engineering-min', 0);
                data.engineeringMax = readAdcNumber('adc-engineering-max', 100);
                data.engineeringOffset = readAdcNumber('adc-engineering-offset', 0);
                data.vRef = readAdcNumber('adc-vref', 0);
                data.voltageRatio = readAdcNumber('adc-voltage-ratio', 0);
                data.shuntResistance = readAdcNumber('adc-shunt-resistance', 0);
                data.inputGain = readAdcNumber('adc-input-gain', 0);
                data.inputOffset = readAdcNumber('adc-input-offset', 0);
                data.rawMin = readAdcInteger('adc-raw-min', 0, 0, 65535);
                data.rawMax = readAdcInteger('adc-raw-max', 0, 0, 65535);
            } else if (typeNum === 38) {
                var genericType = parseInt(document.getElementById('generic-sensor-type')?.value || '0', 10);
                if (isNaN(genericType) || genericType < 0) genericType = 0;
                if (genericType > 255) genericType = 255;
                var genericInterval = parseInt(document.getElementById('generic-sensor-interval')?.value || '1000', 10);
                if (isNaN(genericInterval) || genericInterval < 100) genericInterval = 1000;
                if (genericInterval > 86400000) genericInterval = 86400000;
                data.sensorType = genericType;
                data.sampleInterval = genericInterval;
                var driverSelect = document.getElementById('generic-sensor-driver');
                var driverName = String(driverSelect?.value || '').trim().toUpperCase();
                if (driverName && driverSelect?.selectedOptions[0]?.disabled) {
                    this.showInlineError(errEl, '当前固件未提供所选传感器驱动，请重新选择');
                    return;
                }
                data.driverName = driverName;
                data.driver = driverName;
                data.busPeripheralId = document.getElementById('generic-sensor-bus-id')?.value.trim() || '';
                if (driverName) {
                    const error = this._collectI2cDriverConfig(data, 38);
                    if (error) {
                        this.showInlineError(errEl, error);
                        return;
                    }
                }
            } else if (typeNum === 55) {
                const error = this._collectI2cDriverConfig(data, 55);
                if (error) {
                    this.showInlineError(errEl, error);
                    return;
                }
            } else if (typeNum === 57) {
                const error = this._collectPca9685Config(data);
                if (error) { this.showInlineError(errEl, error); return; }
            } else if (typeNum === 56) {
                const displayDescriptor = this._getPeripheralTypeDescriptor(56) || {};
                const displayLimits = displayDescriptor.configLimits || {};
                const readDisplayInteger = function(id, fallback, min, max) {
                    const value = Number(document.getElementById(id)?.value || NaN);
                    if (!Number.isInteger(value)) return fallback;
                    return Math.min(max, Math.max(min, value));
                };
                data.pins = '';
                data.displayBackend = document.getElementById('display-backend')?.value;
                data.displayDriver = document.getElementById('display-driver')?.value;
                data.touchBackend = document.getElementById('display-touch-backend')?.value;
                const driver = displayDescriptor.driverOptions?.find(d => d.driver === data.displayDriver && d.backend === data.displayBackend);
                const touch = displayDescriptor.touchOptions?.find(t => t.backend === data.touchBackend &&
                    (!t.displayBackend || t.displayBackend === data.displayBackend));
                if (!driver || !touch) {
                    this.showInlineError(errEl, '当前固件不支持所选显示或触摸组合');
                    return;
                }
                const isRgb = data.displayBackend === 'rgb';
                const osptek = isRgb && driver.rgbInitProfile === 'osptek_395_st7701s';
                const hasTouch = data.touchBackend !== 'none' && !touch.requiresCalibration;
                data.width = Number(document.getElementById('display-width').value);
                data.height = Number(document.getElementById('display-height').value);
                if (!Number.isInteger(data.width) || !Number.isInteger(data.height) ||
                    data.width < driver.minWidth || data.width > driver.maxWidth ||
                    data.height < driver.minHeight || data.height > driver.maxHeight ||
                    (!isRgb && driver.maxHeight <= 320 && Math.min(data.width, data.height) > 240)) {
                    this.showInlineError(errEl, '分辨率与所选驱动不匹配');
                    return;
                }
                data.rotation = readDisplayInteger('display-rotation', 0, displayLimits.rotationMin ?? 0, displayLimits.rotationMax ?? 3);
                data.colorDepth = readDisplayInteger('display-color-depth', 16, 16, 16);
                data.bufferLines = readDisplayInteger('display-buffer-lines', 20, displayLimits.bufferLinesMin ?? 1, displayLimits.bufferLinesMax ?? 64);
                data.brightness = readDisplayInteger('display-brightness', 70, displayLimits.brightnessMin ?? 0, displayLimits.brightnessMax ?? 100);
                data.spiFrequency = Number(document.getElementById('display-spi-frequency').value);
                let spiMin = displayLimits.spiFrequencyMin ?? 1000000;
                data.i2cFrequency = readDisplayInteger('display-i2c-frequency', 400000, 10000, 1000000);
                for (const key of ['mosi','sclk','cs','dc','rst','backlight','touchSda','touchScl','touchInt','touchRst']) {
                    data[key] = !hasTouch && key.startsWith('touch') ? -1 :
                        readDisplayInteger('display-' + key.replace(/[A-Z]/g, c => '-' + c.toLowerCase()), -1, -1, 63);
                }
                /* screen-xpt:start */
                if (!isRgb) spiMin = this._displaySpiMin(driver, touch, displayLimits);
                if (data.touchBackend === 'xpt2046') {
                    const error = !isRgb && displayDescriptor.touchOptions?.some(t => t.backend === data.touchBackend)
                        ? this._xptCalibration(null, data) : '不支持该触摸组合';
                    if (error) { this.showInlineError(errEl, error); return; }
                }
                /* screen-xpt:end */
                const spiMax = driver.spiFrequencyMax ?? displayLimits.spiFrequencyMax ?? 80000000;
                const invalidSpi = !Number.isInteger(data.spiFrequency) || data.spiFrequency < spiMin || data.spiFrequency > spiMax;
                let preset;
                /* screen-rgb800:start */
                if (isRgb && driver.driver === 'rgb565' && driver.rgbInitProfile === directRgb.rgbInitProfile &&
                    driver.requiresCommandBus === false && driver.requiresPsram === true) {
                    preset = directRgb;
                    data.mosi = data.sclk = data.cs = data.dc = -1;
                    // Direct RGB has no SPI bus. Keep the firmware compatibility field valid.
                    if (invalidSpi) data.spiFrequency = 40000000;
                }
                /* screen-rgb800:end */
                if (!preset && invalidSpi) {
                    this.showInlineError(errEl, '请将 SPI 频率设为 ' + spiMin + ' 至 ' + spiMax + ' Hz');
                    return;
                }
                if (isRgb && !preset && driver.driver !== 'st7701') {
                    this.showInlineError(errEl, '请核对 RGB 驱动和固件版本');
                    return;
                }
                if (!preset && (data.mosi < 0 || data.sclk < 0 || (!osptek && data.cs < 0) || (!isRgb && data.dc < 0))) {
                    this.showInlineError(errEl, '请核对 MOSI、SCLK、CS 及 SPI TFT 的 DC 引脚');
                    return;
                }
                if (hasTouch && (data.touchSda < 0 || data.touchScl < 0 || ![100000, 400000].includes(data.i2cFrequency))) {
                    this.showInlineError(errEl, '请核对触摸 SDA、SCL 引脚和 I²C 频率');
                    return;
                }
                if (data.backlight >= 0) {
                    data.backlightChannel = readDisplayInteger('display-backlight-channel', 0, 0, 15);
                    data.backlightActiveHigh = document.getElementById('display-backlight-active-high')?.checked !== false;
                }
                if (isRgb) {
                    if (osptek) data.backlightActiveHigh = true;
                    if (preset) Object.assign(data, preset);
                    if (osptek) {
                        const { rgbDataPins, ...signals } = osptekSignals();
                        Object.assign(data, signals);
                        rgbDataPins.forEach((pin, i) => { data['rgbData' + i] = pin; });
                    }
                    const inputs = document.querySelectorAll('#display-rgb-inputs input, #display-rgb-inputs select');
                    for (const input of inputs) {
                        const key = input.id.slice(8);
                        if ((preset || osptek) && Object.hasOwn(data, key)) continue;
                        if (osptek && key === 'rgbFrequency') {
                            data.rgbFrequency = Number(input.value);
                            if (![12000000, 16000000, 21000000].includes(data.rgbFrequency)) {
                                this.showInlineError(errEl, '请选择板卡支持的像素时钟');
                                return;
                            }
                        } else if (key === 'touchBuzzerDurationMs') {
                            const value = Number(input.value);
                            if (!Number.isInteger(value) || value < 20 || value > 150) {
                                this.showInlineError(errEl, '触摸提示音时长必须为 20-150 ms');
                                return;
                            }
                            data[key] = value;
                        } else if (input.type === 'checkbox') data[key] = input.checked;
                        else if (input.type === 'number') {
                            const value = Number(input.value);
                            const isPin = /^(rgbData\d+|rgbDe|rgbVsync|rgbHsync|rgbPclk|controlSda|controlScl)$/.test(key);
                            const min = isPin ? -1 : (key === 'rgbFrequency' ? 1000000 : (/PulseWidth$/.test(key) ? 1 : 0));
                            const max = isPin ? 63 : (key === 'rgbFrequency' ? 16000000 : (key === 'controlAddress' ? 127 : (/Mask$/.test(key) ? 255 : 1023)));
                            if (!input.value.trim() || !Number.isInteger(value) || value < min || value > max) {
                                this.showInlineError(errEl, 'RGB 参数无效：' + key + ' (' + min + '-' + max + ')');
                                return;
                            }
                            data[key] = value;
                        } else data[key] = input.value;
                    }
                    const pins = Array.from({ length: 16 }, (_, i) => data['rgbData' + i]);
                    pins.push(data.rgbDe, data.rgbVsync, data.rgbHsync, data.rgbPclk);
                    if (pins.some(pin => !Number.isInteger(pin) || pin < 0 || pin > 63) || new Set(pins).size !== pins.length) {
                        this.showInlineError(errEl, 'RGB 必须配置 D0-D15、DE、VSYNC、HSYNC 和 PCLK，且引脚不能重复');
                        return;
                    }
                    const controlMasks = ['controlResetMask', 'controlEnableMask', 'controlBacklightMask',
                        'controlBuzzerMask', 'controlInactiveMask', 'controlTouchIntMask', 'controlCsMask'];
                    const masksOverlap = controlMasks.some((key, index) => controlMasks.slice(index + 1).some(other => data[key] & data[other]));
                    if (masksOverlap) {
                        this.showInlineError(errEl, '复位、使能、背光、蜂鸣器、低电平和触摸 INT 掩码必须互不重叠');
                        return;
                    }
                    if (data.controlBuzzerMask && data.controlBackend !== 'ch32v003') {
                        this.showInlineError(errEl, '蜂鸣器掩码仅支持 CH32V003 辅助控制器');
                        return;
                    }
                    if (data.controlTouchIntMask &&
                        (data.controlTouchIntMask & (data.controlTouchIntMask - 1))) {
                        this.showInlineError(errEl, 'GT911 INT 同步掩码必须为单一位');
                        return;
                    }
                }
            } else if (typeNum === 27) {
                data.defaultValue = document.getElementById('dac-default-value')?.value || '0';
            } else if (typeNum === 41) {
                const readServoInteger = function (id, fallback) {
                    const value = parseInt(document.getElementById(id)?.value ?? '', 10);
                    return Number.isFinite(value) ? value : fallback;
                };
                const servoFrequency = readServoInteger('servo-frequency', 50);
                const servoMinPulse = readServoInteger('servo-min-pulse', 500);
                const servoMaxPulse = readServoInteger('servo-max-pulse', 2500);
                const servoMinAngle = readServoInteger('servo-min-angle', 0);
                const servoMaxAngle = readServoInteger('servo-max-angle', 180);
                const servoInitialAngle = readServoInteger('servo-initial-angle', 90);
                if (servoFrequency < 40 || servoFrequency > 400) {
                    this.showInlineError(errEl, '舵机 PWM 频率必须在 40-400 Hz 之间');
                    return;
                }
                if (servoMinPulse < 100 || servoMaxPulse > 5000 || servoMinPulse >= servoMaxPulse ||
                    servoMaxPulse >= (1000000 / servoFrequency)) {
                    this.showInlineError(errEl, '舵机脉宽需在 100-5000 us 内，最小值小于最大值，且最大值小于 PWM 周期');
                    return;
                }
                if (servoMinAngle < 0 || servoMaxAngle > 360 || servoMinAngle >= servoMaxAngle ||
                    servoInitialAngle < servoMinAngle || servoInitialAngle > servoMaxAngle) {
                    this.showInlineError(errEl, '舵机角度需在 0-360 度内，启动角度必须位于配置范围');
                    return;
                }
                data.frequency = servoFrequency;
                data.minPulse = servoMinPulse;
                data.maxPulse = servoMaxPulse;
                data.minAngle = servoMinAngle;
                data.maxAngle = servoMaxAngle;
                data.initialAngle = servoInitialAngle;
                data.inverted = !!document.getElementById('servo-inverted')?.checked;
                data.releaseAfterMove = !!document.getElementById('servo-release-after-move')?.checked;
            } else if (typeNum === 47) {
                data.brightness = document.getElementById('segment-brightness')?.value || '3';
            } else if (typeNum === 42) {
                data.stepsPerRevolution = document.getElementById('stepper-steps-per-rev')?.value || '2048';
                data.speed = document.getElementById('stepper-speed')?.value || '8';
            } else if (typeNum === 45) {
                data.count = document.getElementById('neopixel-count')?.value || '1';
                data.brightness = document.getElementById('neopixel-brightness')?.value || '64';
            } else if (typeNum === 48) {
                data.mode = document.getElementById('rf-mode')?.value || '0';
                data.bitLength = document.getElementById('rf-bit-length')?.value || '24';
                data.pulseWidth = document.getElementById('rf-pulse-width')?.value || '350';
                data.repeat = document.getElementById('rf-repeat')?.value || '8';
                data.activeHigh = document.getElementById('rf-active-high')?.checked ? '1' : '0';
            } else if (typeNum === 49) {
                data.activeHigh = document.getElementById('radar-active-high')?.checked ? '1' : '0';
                data.debounceMs = document.getElementById('radar-debounce-ms')?.value || '50';
                data.holdMs = document.getElementById('radar-hold-ms')?.value || '2000';
            } else if (typeNum === 36) {
                data.width = document.getElementById('lcd-width')?.value || '128';
                data.height = document.getElementById('lcd-height')?.value || '64';
                data.interface = document.getElementById('lcd-interface')?.value || '2';
                data.contrast = document.getElementById('lcd-contrast')?.value || '255';
            } else if (typeNum === 43) {
                // 编码器参数
                data.resolution = document.getElementById('encoder-resolution')?.value || '20';
                data.useInterrupt = '1';
            } else if (typeNum === 37) {
                // SD卡参数
                data.interface = document.getElementById('sdcard-interface')?.value || '1';
                data.frequency = document.getElementById('sdcard-frequency')?.value || '20000000';
            } else if (typeNum === 50) {
                data.use24Hour = document.getElementById('ds1302-hour-mode')?.value === '1';
                data.trickleCharge = document.getElementById('ds1302-trickle-charge')?.value || '0';
                data.bootSeed = document.getElementById('ds1302-boot-seed')?.checked === true;
                const rtcOffset = document.getElementById('ds1302-utc-offset')?.value || '';
                if ((rtcOffset !== '' && (!/^-?\d{1,3}$/.test(rtcOffset) ||
                    Number(rtcOffset) < -840 || Number(rtcOffset) > 840)) ||
                    (data.bootSeed && rtcOffset === '')) {
                    this.showInlineError(errEl, '启用 RTC 启动时间须填写 -840 到 840 的整数 UTC 偏移');
                    return;
                }
                data.utcOffsetMinutes = rtcOffset;
            } else if (typeNum === 52) {
                var sizeParts = (document.getElementById('lcd1602-size')?.value || '16x2').split('x');
                data.cols = parseInt(sizeParts[0], 10) || 16;
                data.rows = parseInt(sizeParts[1], 10) || 2;
                var lcdAddressText = document.getElementById('lcd1602-address')?.value.trim() || '';
                var lcdAddress = /^(?:0x[0-9a-f]{2}|[0-9]{2})$/i.test(lcdAddressText) ? Number(lcdAddressText) : NaN;
                var validLcdAddress = (lcdAddress >= 0x20 && lcdAddress <= 0x27) ||
                    (lcdAddress >= 0x38 && lcdAddress <= 0x3F);
                if (!Number.isInteger(lcdAddress) || !validLcdAddress) {
                    this.showInlineError(errEl, '请确认 LCD1602 背包地址为 0x20-0x27 或 0x38-0x3F');
                    return;
                }
                data.address = lcdAddress;
                data.backlight = !!document.getElementById('lcd1602-backlight')?.checked;
            } else if (typeNum === 54) {
                data.frequency = 4000000;
            }
            const saveBtn = document.getElementById('save-peripheral-btn');
            const origText = saveBtn?.textContent;
            // Keep one save in flight across modal changes. Only its owner may update the label.
            this._periphSaveBusy = session;
            const release = () => {
                this._periphSaveBusy = false;
                if (!this._periphFormSession || this.currentPage !== 'peripheral') return;
                const currentType = document.getElementById('peripheral-type-input');
                if (currentType) this._updatePeripheralTypeAvailability(Number(currentType.value));
            };
            if (saveBtn) { saveBtn.disabled = true; saveBtn.textContent = '预检中...'; }
            try {
                const token = session.pendingSave = {};
                const allowed = await this._runPeripheralPreflight(data);
                if (!active()) return release();
                if (session.pendingSave !== token) {
                    release();
                    this._resetPeripheralPreflight();
                    return;
                }
                /* screen-dsi:start */
                if (typeNum === 56 && this._jcDisplayCandidate()) throw new Error(jcNotice);
                /* screen-dsi:end */
                if (!allowed) {
                    release();
                    if (saveBtn) {
                        saveBtn.textContent = this._periphPreflightFingerprint
                            ? '确认并保存' : origText;
                    }
                    return;
                }
            } catch (err) {
                release();
                if (!active()) return;
                if (saveBtn) saveBtn.textContent = origText;
                this.showInlineError(errEl, this._peripheralIoErrorMessage(err, '保存前资源预检失败'));
                return;
            }
            if (saveBtn) saveBtn.textContent = '保存中...';
            const url = isEdit ? '/api/peripherals/update' : '/api/peripherals';
            return apiPost(url, data)
                .then(res => {
                    if (res && res.success && typeof window.apiInvalidateCache === 'function') window.apiInvalidateCache('/api/peripherals');
                    if (!active()) return;
                    if (res && res.success) {
                        var newPeriphId = res.data && res.data.id ? res.data.id : (isEdit ? originalId : '');
                        this.closePeripheralModal();
                        if (typeof window.apiInvalidateCache === 'function') {
                            window.apiInvalidateCache('/api/peripherals');
                        }
                        this.loadPeripherals(document.getElementById('peripheral-filter-type')?.value || '', { noCache: true });
                        Notification.success(isEdit ? '外设更新成功' : '外设添加成功', '外设配置');
                    } else {
                        this.showInlineError(errEl, res?.error || '保存失败，请检查连接');
                    }
                })
                .catch(err => {
                    if (!active()) return;
                    console.error('Save peripheral failed:', err);
                    this.showInlineError(errEl, err?.data?.error || err?.data?.message || '保存失败，请检查连接');
                })
                .finally(() => {
                    release();
                    if (active() && saveBtn) {
                        saveBtn.textContent = this._periphPreflightFingerprint
                            ? '确认并保存' : '保存';
                    }
                });
        },

    });
})();
