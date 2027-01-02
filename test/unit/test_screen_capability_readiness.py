"""Run real editor methods against changing physical-touch capabilities."""
import subprocess
import unittest
from pathlib import Path

ROOT = Path(__file__).resolve().parents[2]
PROBE = r'''
const assert=require('node:assert/strict'),fs=require('fs'),vm=require('vm');
const {minifyJS}=require('./scripts/minify-js');
async function run(minified) {
 const fields={};
 const get=id=>fields[id]||(fields[id]={textContent:'',value:'',disabled:false,classList:{toggle(name,on){this[name]=on;}}});
 get('sp-idle-sleep').options=[{value:'120'}];
 const kinds=['brightness','sleep','sleep-time','buzzer','touch-beep','restart','confirm-idle'];
 const buttons=kinds.map(kind=>({dataset:{spAdd:kind}}));
 const sandbox={AppState:{},console,setTimeout,clearTimeout,document:{getElementById:get,querySelectorAll:()=>buttons}};
 sandbox.window=sandbox;const context=vm.createContext(sandbox);
 for(const name of ['screen-panel-model','screen-panel-geometry','screen-panel']) {
  const source=fs.readFileSync('web-src/modules/runtime/'+name+'.js','utf8');
  vm.runInContext(minified?minifyJS(source):source,context);
 }
 const app=sandbox.AppState,m=app._spEnsureModel();
 m.config.settings.brightnessPercent=52;app.currentPage='screen-panel';app._spRenderPreview=()=>{};
 const draft=JSON.stringify(m.config);
 const reason='touch controller unavailable; retrying';
 const unavailable={touchConfigured:true,touchReady:false,brightnessContinuous:false,buzzer:false,sleep:false,systemRestart:false,controlConfirmIdle:true,disabledReasons:{brightnessContinuous:reason,buzzer:reason,sleep:reason,systemRestart:reason}};
 let caps=unavailable;
 sandbox.apiGet=async()=>({success:true,data:{application:{applied:true,revision:28,status:'applied',runtime:{running:true}},capabilities:caps}});
 await app._spRefreshState(false);
 for(const button of buttons.filter(x=>x.dataset.spAdd!=='confirm-idle')) {assert.equal(button.disabled,true);assert.equal(button.draggable,false);assert.equal(button.title,reason);}
 assert.equal(buttons.at(-1).disabled,false);
 assert.equal(get('sp-system-capabilities').textContent,reason);
 assert.equal(get('sp-apply-summary').textContent,'');
 assert.equal(get('sp-brightness').disabled,true);
 assert.equal(get('sp-allow-restart').disabled,false); // Revocation remains editable.
 caps={touchConfigured:true,touchReady:true,brightnessContinuous:true,buzzer:true,sleep:true,systemRestart:true,controlConfirmIdle:true,disabledReasons:{}};
 await app._spRefreshState(false);
 for(const button of buttons) {assert.equal(button.disabled,false);assert.equal(button.draggable,true);}
 assert.equal(get('sp-system-capabilities').textContent,'');
 assert.equal(get('sp-system-capabilities').classList['fb-hidden'],true);
 assert.equal(get('sp-brightness-output').textContent,'52%');
 assert.equal(get('sp-touch-beep').disabled,false);
 assert.equal(get('sp-idle-sleep').disabled,false);
 assert.equal(get('sp-allow-restart').disabled,false);
 assert.equal(JSON.stringify(m.config),draft);
 let opened='',message='';app._spOpenProperties=mode=>opened=mode;app._spSetMessage=text=>message=text;
 app._spAddCard('restart');
 assert.equal(opened,'global');assert(message);assert.equal(JSON.stringify(m.config),draft);
 m.capabilities={brightnessContinuous:false,buzzer:false,touchWake:false};
 assert(!app._spSystemActionReason('buzzer').includes('hardware'));
 const volume={dataset:{spAdd:'volume'},classList:{toggle(name,on){this[name]=on;}}};
 buttons.push(volume);
 for(const legacy of [{},{brightnessContinuous:true,volume:true,displayActions:['volume']},
     {systemActions:{volume:true}},{systemActions:['brightness','local-audio']}]){
  m.capabilities=legacy;app._spRenderSystemCapabilities();
  assert.equal(volume.disabled,true);assert.equal(volume.draggable,false);assert.equal(volume.classList['fb-hidden'],true);
  app._spAddCard('volume',{x:240,y:208});assert.equal(JSON.stringify(m.config),draft);
 }
 const h=app._screenPanelModelHelpers;
 m.capabilities={brightnessContinuous:false,systemActions:['volume']};app._spRenderSystemCapabilities();
 assert.equal(volume.disabled,false);assert.equal(volume.draggable,true);assert.equal(volume.classList['fb-hidden'],false);
 assert.equal(get('sp-brightness').disabled,true);
 app._spMutate=fn=>fn(m.config);app._spSetLayoutError=text=>assert.equal(text,'');
 app._spAddCard('volume',{x:240,y:208});
 const page=m.config.pages[0],card=page.cards[0];
 assert.equal(page.layoutMode,'canvas');assert.equal(card.kind,'volume');
 assert.equal(app._spCanPlace(page,card,{x:8,y:8,w:179,h:80}),false);
 assert.equal(app._spCanPlace(page,card,{x:8,y:8,w:180,h:80}),true);
 // A group can cross a member's original position. Check the final rectangles
 // together, including the exact 8 px clearance and a stationary obstacle.
 const at=x=>({x,y:8,w:180,h:80});
 const left={...card,id:'left',rect:at(8)},right={...card,id:'right',rect:at(196)};
 const group={...page,cards:[left,right]};
 const snapshot=JSON.stringify(group);
 const swap=new Map([[left,at(196)],[right,at(8)]]);
 assert.equal(app._spBatchFits(group,swap),true);
 assert.equal(app._spBatchFits(group,new Map([[left,at(196)]])),false);
 assert.equal(app._spBatchFits(group,new Map([[left,at(195)],[right,at(8)]])),false);
 assert.equal(app._spBatchFits(group,new Map([[left,at(7)]])),false);
 assert.equal(app._spBatchFits(group,new Map([[{...right},at(196)]])),false);
 assert.equal(JSON.stringify(group),snapshot);
 right.editorLocked=true;
 assert.equal(app._spBatchFits(group,swap),false);
 const preview=app._spSystemPreview(card,m.config.settings);
 assert.match(preview,/1–100%/);assert.match(preview,/min="1" max="100"/);
 assert.doesNotMatch(preview,/52%| value=|亮度/);
 const wire=h.sanitizeConfig(m.config,[]),slider=wire.pages[0].cards[0];
 assert.equal(slider.kind,'system');assert.equal(slider.systemActionId,'volume');assert.equal(slider.visualType,'slider');
 assert.equal(wire.settings.brightnessPercent,52);assert(!JSON.stringify(wire.settings).includes('volume'));
 assert.equal(slider.actionValue,undefined);assert.equal(slider.initialValue,undefined);
 const loaded=h.normalizeConfig(wire);assert.equal(loaded.pages[0].cards[0].actionValue,undefined);
 assert.equal(JSON.stringify(h.sanitizeConfig(loaded,[])),JSON.stringify(wire));
 m.capabilities={};app._spRenderSystemCapabilities();
 assert.equal(volume.disabled,true);assert.match(app._spSystemPreview(card,loaded.settings),/不可用/);
 assert.equal(JSON.stringify(h.sanitizeConfig(m.config,[])),JSON.stringify(wire));
}
(async()=>{await run(false);await run(true);console.log('PASS: raw/minified readiness recovery and restart permission');})().catch(e=>{console.error(e);process.exitCode=1;});
'''

class ScreenCapabilityReadinessTests(unittest.TestCase):
    def test_status_refresh_reenables_controls_without_editing_draft(self):
        result = subprocess.run(['node', '-e', PROBE], cwd=ROOT, capture_output=True,
                                text=True, encoding='utf-8', timeout=40)
        self.assertEqual(result.returncode, 0, result.stdout + result.stderr)

    def test_removed_redundant_action_link(self):
        html = (ROOT / 'web-src/pages/screen-panel.html').read_text(encoding='utf-8')
        self.assertNotIn('data-sp-nav="features"', html)
        self.assertIn('id="sp-allow-restart"', html)
        self.assertIn('disabled class="fb-hidden" data-sp-add="volume"', html)

if __name__ == '__main__':
    unittest.main()
