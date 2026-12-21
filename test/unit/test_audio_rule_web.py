"""Offline Chromium coverage for the audio rule form, including trigger changes."""
from pathlib import Path
import subprocess
import unittest

ROOT = Path(__file__).resolve().parents[2]
PROBE = r'''
const assert = require('node:assert/strict');
const {chromium} = require('./test/browser/node_modules/playwright');
(async () => {
    const browser = await chromium.launch();
    try {
        const page = await browser.newPage({viewport: {width: 360, height: 740}});
        const errors = [];
        page.on('pageerror', error => errors.push(error.message));
        await page.setContent('<div id="periph-exec-actions"></div>');
        await page.evaluate(() => {
            window.escapeHtml = value => String(value ?? '');
            window.AppState = {registerModule(name, methods) { Object.assign(this, methods); }};
            window.apiGetSilent = async () => ({success:true, data:{remoteResources:false,
                audioRuleActions: window.hasAudio}});
        });
        for (const file of ['periph-exec','periph-exec-modbus','periph-exec-form','periph-exec-templates'])
            await page.addScriptTag({path:'web-src/modules/runtime/' + file + '.js'});
        const details = await page.evaluate(async () => {
            const app = Object.assign(AppState, {
                _isPollTriggerActive: () => false, _hasSetModeTrigger: () => true,
                _setSectionVisible(el, show) { if (el) el.classList.toggle('is-hidden', !show); },
                _getPeriphExecBlock: () => document.querySelector('.periph-exec-config-item'),
                _mountPeriphExecLazyActionPanel(){}, _syncRemoteActionValueState(){},
                _isNeoPixelTarget: () => false, _isSetPwmTarget: () => false, _isRfModuleTarget: () => false,
                _syncPca9685ActionFields(){}, _populatePeriphSelect(){}, _updatePeriphExecPanelOptions(){}
            });
            const root = document.getElementById('periph-exec-actions');
            const create = (type, value) => {
                root.innerHTML = '';
                app._createPeriphExecActionElement({actionType:type, actionValue:value}, 0);
            };
            await app._loadPeriphExecRemoteChoices();
            create(0, '');
            const hidden = !root.querySelector('.pe-action-type option[value="41"]');
            window.hasAudio = true;
            await app._loadPeriphExecRemoteChoices();
            const rows = [];
            for (const [type, value] of [[41,'tone'], [41,'alert'], [41,'notice'], [41,'warning'],
                    [41,'restored'], [41,'done'], [42,''], [43,'0'], [43,'100'], [44,'off'], [44,'on']]) {
                create(type, value);
                const target = root.querySelector('.pe-target-periph');
                target.add(new Option('relay','modbus:0',true,true));
                root.querySelector('.pe-use-received-value').checked = true;
                const item = app._collectPeriphExecActions()[0];
                app._rebuildActionBlocksForTriggerChange();
                const rebuilt = app._collectPeriphExecActions()[0];
                rows.push({item, rebuilt, expected:[type,value],
                    error:app._audioRuleActionError(item,false),
                    blocked:!!app._audioRuleActionError(item,true),
                    hiddenTarget:root.querySelector('.pe-target-group').classList.contains('is-hidden')});
            }
            const select = root.querySelector('.pe-action-type');
            select.value = '43';
            app.onPeriphExecActionTypeChangeInBlock('43', 0);
            const bad = ['', '1.5', '101', '-1'].map(value => {
                root.querySelector('.pe-audio-value').value = value;
                return !!app._audioRuleActionError(app._collectPeriphExecActions()[0],false);
            });
            for (const value of ['tts', 'toString', 'notice ', '']) {
                bad.push(!!app._audioRuleActionError({actionType:41, actionValue:value},false));
            }
            window.hasAudio = false;
            await app._loadPeriphExecRemoteChoices();
            create(41, 'restored');
            const saved = app._collectPeriphExecActions()[0];
            return {hidden, rows, bad, saved, missing: !!app._audioRuleActionError(saved,false)};
        });
        assert.deepEqual(errors, []);
        assert.ok(details.hidden && details.missing);
        assert.equal(details.saved.actionType, 41);
        assert.equal(details.saved.actionValue, 'restored');
        assert.ok(details.bad.every(Boolean));
        for (const row of details.rows) {
            assert.deepEqual(row.rebuilt, row.item);
            assert.deepEqual([row.item.actionType,row.item.actionValue], row.expected);
            assert.equal(row.item.targetPeriphId, '');
            assert.equal(row.item.useReceivedValue, false);
            assert.ok(!row.error && row.blocked && row.hiddenTarget);
        }
    } finally { await browser.close(); }
})().catch(error => { console.error(error); process.exitCode=1; });
'''


class AudioRuleWebTests(unittest.TestCase):
    def test_edited_audio_actions_round_trip_without_peripheral_or_received_value(self):
        result = subprocess.run(['node', '-e', PROBE], cwd=ROOT, capture_output=True, text=True,
                                encoding='utf-8', errors='replace', timeout=60)
        self.assertEqual(result.returncode, 0, result.stdout + result.stderr)
