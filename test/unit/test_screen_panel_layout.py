"""Regression checks for template screen layout collision and footer bounds."""

import json
from pathlib import Path
import subprocess
import unittest


ROOT = Path(__file__).resolve().parents[2]


NODE_PROBE = r"""
const fs = require('fs');
const path = require('path');
const vm = require('vm');

const sandbox = { console, AppState: {} };
sandbox.window = sandbox;
const context = vm.createContext(sandbox);
vm.runInContext(fs.readFileSync(path.join('web-src/modules/runtime/screen-panel-model.js'), 'utf8'), context);
const helpers = sandbox.AppState._screenPanelModelHelpers;
const size = { width: 480, height: 480 };
const layoutContext = { _spReferenceSize: () => size };
const overlap = (a, b) => a.x < b.x + b.w && a.x + a.w > b.x && a.y < b.y + b.h && a.y + a.h > b.y;
const check = (page) => {
  const rects = page.cards.map(card => card.rect);
  return {
    withinContent: rects.every(rect => rect.x >= 0 && rect.y >= 0 && rect.w > 0 && rect.h > 0 &&
      rect.x + rect.w <= size.width && rect.y + rect.h <= size.height - 72),
    nonOverlapping: rects.every((rect, index) => rects.slice(index + 1).every(other => !overlap(rect, other))),
    rects
  };
};

const dense = helpers.normalizeConfig({ pages: [{ id: 'home', layoutMode: 'template', layoutId: 'mixed-grid',
  logicalWidth: 480, logicalHeight: 480,
  cards: Array.from({ length: 12 }, (_, index) => ({ id: 'card-' + index, kind: 'data' })) }] });
helpers.layoutTemplatePage(dense.pages[0], dense, layoutContext);

const stale = helpers.normalizeConfig({ pages: [{ id: 'home', layoutMode: 'template', layoutId: 'mixed-grid',
  logicalWidth: 480, logicalHeight: 480,
  cards: [
    { id: 'a', kind: 'data', rect: { x: 10, y: 10, w: 240, h: 160 } },
    { id: 'b', kind: 'data', rect: { x: 20, y: 20, w: 240, h: 160 } }
  ] }] });
const staleContext = {
  _spReferenceSize: () => size,
  _spLayoutTemplatePage: (page, config) => helpers.layoutTemplatePage(page, config, staleContext)
};
helpers.ensurePageRects(stale.pages[0], stale, staleContext);

const detail = helpers.normalizeConfig({ pages: [{ id: 'system', layoutMode: 'template', layoutId: 'data-detail',
  logicalWidth: 480, logicalHeight: 480,
  cards: ['brightness', 'sleep-time', 'touch-beep', 'confirm-idle', 'sleep'].map((kind, index) => ({ id: 'system-' + index, kind })) }] });
helpers.layoutTemplatePage(detail.pages[0], detail, layoutContext);

const assert = require('node:assert/strict');
const semantic = helpers.defaultConfig();
semantic.pages = ['clock','brightness','line','local-audio','motor'].map((kind,i) =>
  ({id: i ? 'p'+i : 'home', title:'同名', cards:[{kind}]}));
const picked = helpers.buildPageTemplate('desktop',semantic,[],{width:480,height:480},0,'desk');
assert.equal(picked.cards.map(c=>c.iconId).join(','),'app-home,app-settings,app-line,app-local-audio,app-control');
assert.equal(helpers.validateConfig({...semantic,pages:[]},{
  _spEnsureModel:()=>({}), _spLimits:()=>({})
}).errors[0], '至少保留一个页面');
let desktops = 0;
for (const [width, height] of [[320,240], [240,320], [480,480], [800,480], [1024,600]]) {
  for (let n = 1; n <= 7; ++n) {
    const config = helpers.defaultConfig();
    config.pages = Array.from({length:n}, (_,i) => ({...config.pages[0], id:i?'p'+i:'home', title:'同名'}));
    const before = JSON.stringify(config);
    const page = helpers.buildPageTemplate('desktop', config, [], {width,height}, 0, 'desk');
    helpers.layoutTemplatePage(page,config,{_spReferenceSize:()=>({width,height})});
    assert.equal(JSON.stringify(config), before);
    assert.equal(page.cards.length, n);
    assert.equal(page.layoutMode, 'canvas');
    assert.equal(check(page).nonOverlapping, true);
    config.pages.push(page);
    const wire = helpers.sanitizeConfig(config);
    const loaded = helpers.normalizeConfig(wire);
    const restored = loaded.pages[n];
    const limits = {maxPages:8, maxCardsPerPage:12, maxCards:24};
    const validation = {
      _spEnsureModel: () => ({config:loaded, choices:[], displays:[]}),
      _spLimits: () => limits, _spReferenceSize: p => p.canvas,
      _spEnsurePageRects: p => helpers.ensurePageRects(p, loaded, validation),
    };
    const errors = () => helpers.validateConfig(loaded, validation).errors;
    assert.equal(errors().join(), '');
    const valid = JSON.stringify(loaded);
    limits.maxCards = n - 1;
    assert.ok(errors().some(message => message.includes('组件总数超过')));
    limits.maxCards = 24;
    restored.cards[0].targetPageId = 'missing';
    assert.ok(errors().some(message => message.includes('有效目标页')));
    restored.cards[0].targetPageId = 'home';
    assert.equal(JSON.stringify(loaded), valid);
    assert.equal(wire.settings.homePageId, 'home');
    assert.equal(wire.pages[n].background.presetId, 'dusk');
    loaded.settings.background.presetId = 'lake';
    assert.equal(helpers.sanitizeConfig(loaded).settings.background.presetId, 'lake');
    for (const [index, card] of restored.cards.entries()) {
      const {x,y,w,h} = card.rect;
      assert.ok([x,y,w,h].every(v => v % 8 === 0));
      assert.ok(x >= 8 && y >= 8 && x+w <= width-8 && y+h <= height-8);
      assert.ok(w >= 72 && h >= 56 && h * (1 - Math.min(.3,72/height)) >= 44);
      assert.equal(card.kind, 'page-link');
      assert.equal(card.targetPageId, config.pages[index].id);
      assert.equal(card.iconId, page.cards[index].iconId);
      assert.ok(Object.hasOwn(helpers.appIcons, card.iconId));
      assert.ok(!card.controlRef && !card.sourceRef && !card.systemActionId);
    }
    ++desktops;
  }
}
// The JC canvas uses 600 logical rows. The navigation bar leaves 528 physical
// rows, including on the camera page where the bottom actions must remain usable.
const jc = JSON.parse(fs.readFileSync('docs/examples/pending/jc1060p470c/jt6-layout.json', 'utf8'));
const saved = helpers.sanitizeConfig(helpers.normalizeConfig(jc));
const home = saved.pages.find(p => p.id === saved.settings.homePageId);
const shortcuts = home.cards.filter(c => c.kind === 'page-link');
const footprint = {storageVersion:1, touchUiMigration:2, revision:4294967295, config:saved};
const tablet = {
  bytes: Buffer.byteLength(JSON.stringify(footprint)) + 19,
  photo: saved.pages.filter(p => p.photo).length === 1 &&
    home.photo === jc.pages.find(p => p.id === home.id).photo && helpers.validPhoto(home.photo, 144),
  targets: shortcuts.map(c => c.pageId),
  aligned: shortcuts.every((c, i) => {
    const {x, y, w, h} = c.rect, first = shortcuts[0].rect;
    return y === first.y && w === first.w && h === first.h && w >= 156 &&
      Math.floor(h * 528 / 600) >= 140 && x === first.x + i * (shortcuts[1].rect.x - first.x);
  }),
  pages: saved.pages.map((p, i) => {
    const rects = p.cards.map(c => c.rect);
    return p.layoutMode === 'canvas' && p.logicalWidth === 1024 && p.logicalHeight === 600 &&
      p.cards.length === jc.pages[i].cards.length && rects.every((a, j) => {
        const b = jc.pages[i].cards[j].rect;
        return ['x','y','w','h'].every(k => a[k] === b[k]) && a.x >= 24 && a.y >= 18 &&
          a.x + a.w <= 1000 && a.y + a.h <= 582 && a.w > 0 && Math.floor(a.h * 528 / 600) >= 118 &&
          rects.slice(j + 1).every(r => a.x + a.w + 16 <= r.x || r.x + r.w + 16 <= a.x ||
            a.y + a.h + 18 <= r.y || r.y + r.h + 18 <= a.y);
      });
  })
};
process.stdout.write(JSON.stringify({ desktops, tablet, dense: check(dense.pages[0]), stale: check(stale.pages[0]), detail: check(detail.pages[0]) }));
"""


class ScreenPanelLayoutTests(unittest.TestCase):
    @classmethod
    def setUpClass(cls):
        result = subprocess.run(
            ["node", "-e", NODE_PROBE], cwd=ROOT, check=True,
            capture_output=True, text=True, encoding="utf-8", timeout=15,
        )
        cls.results = json.loads(result.stdout)

    def test_dense_template_cards_fit_above_navigation_footer_without_overlap(self):
        self.assertTrue(self.results["dense"]["withinContent"])
        self.assertTrue(self.results["dense"]["nonOverlapping"])

    def test_desktop_roundtrip_and_touch_size(self):
        self.assertEqual(self.results["desktops"], 35)

    def test_jc_tablet_wallpaper_spacing_and_shortcuts_survive_designer(self):
        tablet = self.results["tablet"]
        self.assertLessEqual(tablet["bytes"], 20480)
        self.assertEqual(tablet["photo"], [144, 88, 8448])
        self.assertEqual(tablet["targets"], ["health", "display", "media", "voice"])
        self.assertTrue(tablet["aligned"])
        self.assertEqual(tablet["pages"], [True] * 5)

    def test_existing_overlapping_template_rects_are_rebuilt(self):
        self.assertTrue(self.results["stale"]["withinContent"])
        self.assertTrue(self.results["stale"]["nonOverlapping"])

    def test_data_detail_template_does_not_put_last_card_under_footer(self):
        self.assertTrue(self.results["detail"]["withinContent"])
        self.assertTrue(self.results["detail"]["nonOverlapping"])


if __name__ == "__main__":
    unittest.main()
