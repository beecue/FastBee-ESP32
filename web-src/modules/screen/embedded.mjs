// This adapter is bundled only for hosts outside the device management page.
import { panelRuntime, template, styles } from './runtime.mjs';

const escapeText = text => String(text ?? '').replace(/[&<>"']/g,
    c => ({'&':'&amp;', '<':'&lt;', '>':'&gt;', '"':'&quot;', "'":'&#39;'})[c]);

export function mountScreen(host, input) {
    const root = host.shadowRoot || host.attachShadow({ mode: 'open' });
    const life = new AbortController();
    const view = host.ownerDocument.defaultView;
    const events = target => ({
        addEventListener: (type, fn, opts) => target.addEventListener(type, fn, { ...opts, signal: life.signal }),
        removeEventListener: (type, fn) => target.removeEventListener(type, fn)
    });
    const dom = {
        ...events(host.ownerDocument),
        createElement: tag => host.ownerDocument.createElement(tag),
        getElementById: id => root.getElementById(id),
        querySelectorAll: sel => root.querySelectorAll(sel),
        elementFromPoint: (x,y) => root.elementFromPoint(x,y),
        body: root
    };
    const ask = async options => options.input
        ? view.prompt(options.input.label, options.input.value) : view.confirm(options.message);
    const panel = panelRuntime(dom, events(view), escapeText, ask);
    const h = panel._screenPanelModelHelpers;
    const model = panel._spEnsureModel();
    const editing = input.mode === 'edit';
    root.innerHTML = template;
    const style = dom.createElement('style');
    style.textContent = styles;
    root.prepend(style);
    const container = root.getElementById('screen-panel-page');
    container.classList.toggle('embedded-preview', !editing);
    Object.assign(model, {
        loaded: true, preview: !editing, persisted: true,
        capabilities: h.clone(input.capabilities || {}), choices: h.clone(input.choices || []),
        displays: h.clone(input.displays || []), state: h.clone(input.state || {items:{}}),
        histories: h.clone(input.histories || {}), config: h.normalizeConfig(h.clone(input.config))
    });
    // Refuse to edit a newer wire format that the current serializer would silently discard.
    const comparable = h.sanitizeConfig(h.clone(model.config), model.choices);
    function checkShape(before, after) {
        if (!before || typeof before !== 'object') return;
        for (const key of Object.keys(before)) {
            if (before === input.config.settings && key === 'compactNavigation' && before[key] === false) continue;
            if (!after || !Object.hasOwn(after,key)) throw Error('SCREEN_UNSUPPORTED_FIELD: ' + key);
            checkShape(before[key], after[key]);
        }
    }
    if (editing) checkShape(input.config, comparable);
    model.savedConfig = h.clone(model.config);
    model.selectedPageId = model.config.settings.homePageId;
    if (editing && input.initialCardId) {
        const page = model.config.pages.find(p => p.cards.some(c => c.id === input.initialCardId));
        if (page) {
            model.selectedPageId = page.id;
            model.selectedCardId = input.initialCardId;
            model.propertyMode = 'component';
        }
    }
    const noop = () => {};
    const snapshot = () => h.sanitizeConfig(h.clone(model.config),model.choices);
    Object.assign(panel, {
        _spLoadVisibleHistories: noop, _spRenderHistorySettings: noop, _spRenderWeather: noop,
        _spApplyStatus: noop, _spSaveAll: noop, _spRefreshState: noop, _spClearDraft: noop,
        _spNavigate: noop, loadScreenPanelPage: noop, _spRecoverDraft: noop,
        _spPersistDraftSoon() { if (editing && !life.signal.aborted) input.onChange?.(snapshot()); }
    });
    // A read-only host can navigate pages but must never switch to editing.
    if (!editing) {
        panel._spCancelInteraction = noop;
        panel._spCanvasClick = event => !event.target.closest('[data-sp-editor-page]');
    }
    panel._spSetupEvents();
    function decorate() {
        for (const link of root.querySelectorAll('[data-card-id][data-kind="page-link"]')) {
            if (!model.preview) continue;
            const card = panel._spCurrentPage().cards.find(c => c.id === link.dataset.cardId);
            if (card?.targetPageId) {
                link.dataset.spEditorPage = card.targetPageId;
                link.tabIndex = 0;
                link.setAttribute('role','button');
                link.onkeydown = event => {
                    if (['Enter',' '].includes(event.key)) { event.preventDefault(); link.click(); }
                };
            }
        }
    }
    const render = panel._spRenderAll.bind(panel);
    panel._spRenderAll = () => { render(); decorate(); };
    panel._spRenderAll();
    return {
        snapshot,
        selection: () => ({ page: model.selectedPageId, cards: panel._spSelection().map(c => c.id),
            locked: model.config.pages.flatMap(p => p.cards.filter(c => c.editorLocked).map(c => c.id)) }),
        validate: () => panel._spValidateConfig(h.clone(model.config)).errors,
        replace(config) {
            if (!editing || life.signal.aborted) throw Error('SCREEN_READ_ONLY');
            const next = h.normalizeConfig(h.clone(config));
            const locked = new Set(this.selection().locked);
            for (const page of next.pages) for (const card of page.cards) card.editorLocked = locked.has(card.id);
            const errors = panel._spValidateConfig(next).errors;
            if (errors.length) throw Error(errors[0]);
            panel._spMutate(() => { model.config = next; });
        },
        destroy() {
            life.abort();
            model.loadId = -1;
            panel.currentPage = '';
            model.pointer?.cleanup?.();
            model.orderPointer?.cleanup?.();
            root.replaceChildren();
        }
    };
}

// Convert a bounded proposal into a candidate. No transport, model or persistent state.
export function designScreen(context, original, selection, scope, proposal) {
    const panel = panelRuntime({}, {}, escapeText, () => false);
    const h = panel._screenPanelModelHelpers;
    const model = panel._spEnsureModel();
    const { choices, capabilities: caps, displays } = context;
    const config = h.clone(original);
    const locked = new Set(selection.locked);
    const require = (test, reason) => { if (!test) throw Error(reason); };
    const keys = (row, names) => require(row && typeof row === 'object' && !Array.isArray(row) &&
        Object.keys(row).every(k => names.includes(k)), 'SCREEN_INVALID_PROPOSAL');
    const text = value => {
        require(typeof value === 'string' && value.trim() && new TextEncoder().encode(value).length <= 64, 'SCREEN_TITLE');
        return value;
    };
    function style(target, spec) {
        if (spec.accent !== undefined) {
            require(caps.palette && h.validHex(spec.accent), 'SCREEN_COLOR');
            target.palette = {...target.palette,accent:spec.accent};
        }
        if ('highAt' in spec || 'highColor' in spec) {
            require(caps.palette && Number.isFinite(spec.highAt) && h.validHex(spec.highColor), 'SCREEN_THRESHOLD');
            target.highAt = spec.highAt;
            target.highColor = spec.highColor;
        }
    }
    require(!context.readOnly && ['screen','page','selection'].includes(scope), 'SCREEN_READ_ONLY');
    const enabled = displays.filter(d => d.type === 56 && d.enabled !== false);
    if (!config.displayRef && enabled.length === 1) config.displayRef = enabled[0].id;
    const display = enabled.find(d => d.id === config.displayRef);
    require(display, 'SCREEN_DISPLAY_REQUIRED');
    const touch = (caps.touchReady ?? caps.touch ?? caps.touchWake) === true;
    const source = (ref, control) => {
        const hits = choices.filter(c => (control ? c.controlRef : c.sourceRef) === ref && !!ref &&
            c.available !== false && (!control || c.allowPanelControl !== false));
        require(hits.length === 1, 'SCREEN_BINDING_REQUIRED ' + String(ref).slice(0,96));
        return hits[0];
    };
    function makeCard(spec,id) {
        keys(spec,['id','title','visual','ref','min','max','highAt','highColor','accent']);
        const type = spec.visual;
        const c = {id,title:text(spec.title),kind:'data',visualType:type};
        if (['switch','action','page-link','brightness','sleep'].includes(type)) require(touch, 'SCREEN_TOUCH_REQUIRED');
        if (type === 'switch' || type === 'action') {
            const item = source(spec.ref,true);
            require(item.type === type,'SCREEN_CONTROL_TYPE');
            Object.assign(c,{kind:'control',controlRef:item.controlRef,requireConfirmation:true});
        } else if (type === 'brightness' || type === 'sleep') {
            require(type === 'brightness' ? caps.brightnessContinuous : caps.sleep,'SCREEN_ACTION_UNAVAILABLE');
            Object.assign(c,{kind:'system',systemActionId:type,visualType:type==='brightness'?'slider':'action'});
        } else if(type === 'page-link') {
            Object.assign(c,{kind:'page-link',visualType:'navigation',pageId:text(spec.ref)});
        } else if(type === 'clock') c.kind = 'clock';
        else {
            require(['line','bar','gauge','value','status'].includes(type),'SCREEN_VISUAL_TYPE');
            const item = source(spec.ref,false);
            c.sourceRef = item.sourceRef;
            if (item.unit) c.unit = item.unit;
            if (['line','gauge','bar'].includes(type)) require(h.isNumericChoice(item),'SCREEN_NUMERIC_REQUIRED');
            if (type === 'line') { c.kind='chart'; c.historyMode='recent10'; }
            if (['bar','gauge'].includes(type)) {
                const min = spec.min ?? item.rangeMin, max = spec.max ?? item.rangeMax;
                require(Number.isFinite(min) && Number.isFinite(max) && min<max,'SCREEN_RANGE_REQUIRED '+c.title);
                Object.assign(c,{rangeMin:min,rangeMax:max});
            }
        }
        style(c,spec);
        return c;
    }
    const all = config.pages.flatMap(p=>p.cards);
    const current = config.pages.find(p=>p.id===selection.page);
    const action = proposal.action;
    const common = ['action','pending','theme','accent'];
    if (action === 'edit') {
        keys(proposal,[...common,'edits']);
        const allowed = scope === 'screen' ? all : current?.cards || [];
        require(Array.isArray(proposal.edits) && proposal.edits.length<=24,'SCREEN_EDITS_REQUIRED');
        for (const edit of proposal.edits) {
            keys(edit,['id','title','accent','highAt','highColor']);
            const card = allowed.find(c=>c.id===edit.id);
            require(card && !locked.has(card.id) && (scope!=='selection' || selection.cards.includes(card.id)), 'SCREEN_LOCKED');
            if (edit.title !== undefined) card.title=text(edit.title);
            style(card,edit);
        }
    } else if (action === 'reorder') {
        keys(proposal,['action','pending','order']);
        const order = proposal.order;
        require(scope==='screen' && Array.isArray(order) && order.length===config.pages.length &&
            new Set(order).size===order.length && order.every(id=>config.pages.some(p=>p.id===id)), 'SCREEN_PAGE_ORDER');
        config.pages=order.map(id=>config.pages.find(p=>p.id===id));
        if (!config.settings.compactNavigation) config.settings.bottomNavPageIds=order.slice(0,5);
    } else {
        keys(proposal,[...common,'pages']);
        const pages=proposal.pages;
        require(action==='design' && scope!=='selection' && Array.isArray(pages) && pages.length &&
            pages.length<=Math.min(8,caps.maxPages??8) && (scope==='screen' || pages.length===1), 'SCREEN_PAGE_LIMIT');
        require(!(scope==='screen'?all:current.cards).some(c=>locked.has(c.id)), 'SCREEN_LOCKED');
        if(pages.length>1) require(touch,'SCREEN_TOUCH_REQUIRED');

        const used = new Set(all.map(c=>c.id));
        const generated=pages.map((spec,index)=>{
            keys(spec,['id','title','columns','cards']);
            const old=scope==='page'?current:config.pages.find(p=>p.id===spec.id);
            const width=Number(old?.logicalWidth || display.params?.width);
            const height=Number(old?.logicalHeight || display.params?.height);
            require(Number.isInteger(width) && Number.isInteger(height) && width>0 && height>72,'SCREEN_SIZE_REQUIRED');
            const id=old?.id || spec.id || 'page'+(index+1);
            require(Array.isArray(spec.cards) && spec.cards.length>0 && spec.cards.length<=12,'SCREEN_CARD_LIMIT');
            const cards=spec.cards.map(item=>{
                let next='s'+(index+1)+'c'+(used.size+1);
                while(used.has(next)) next+='x';
                used.add(next);
                return makeCard(item,next);
            });
            const page={id,title:text(spec.title),layoutId:'mixed-grid',layoutMode:'canvas',
                logicalWidth:width,logicalHeight:height,rotation:old?.rotation||0,cards};
            const ui=h.normalizeConfig({pages:[page]}).pages[0];
            const gap=8;
            const candidates=spec.columns===undefined ? [Math.min(2,cards.length),1,3,4] : [spec.columns];
            const fits=candidates.some(cols=>{
                if(!Number.isInteger(cols)||cols<1||cols>4)return false;
                const rows=Math.ceil(cards.length/cols);
                const w=Math.floor((width-gap*(cols+1))/cols);
                const hgt=Math.floor((height-72-gap*(rows+1))/rows);
                return cards.every((card,i)=>{
                    const min=h.minimumCardSize(ui.cards[i]);
                    if(w<min.w || hgt<min.h)return false;
                    card.rect={x:gap+(i%cols)*(w+gap),y:gap+Math.floor(i/cols)*(hgt+gap),w,h:hgt};
                    return true;
                });
            });
            require(fits,'SCREEN_SPLIT_PAGE '+page.title);
            return page;
        });
        if(scope==='page')config.pages[config.pages.indexOf(current)]=generated[0];
        else {
            config.pages=generated;
            config.settings.homePageId=generated[0].id;
            // All page IDs have been replaced. A compact layout starts with
            // Home and More until the user pins the new destinations.
            config.settings.bottomNavPageIds=generated.slice(0,config.settings.compactNavigation?1:5).map(p=>p.id);
        }
    }
    if (proposal.theme || proposal.accent) {
        require(scope!=='selection' && !locked.size,'SCREEN_LOCKED');
        const target=scope==='page'?config.pages.find(p=>p.id===selection.page):config.settings;
        if (proposal.theme) {
            require(['dark','light','high-contrast'].includes(proposal.theme),'SCREEN_THEME');
            target.themeId=proposal.theme;
        }
        style(target,proposal);
    }
    const normalized=h.normalizeConfig(config);
    Object.assign(model,{config:normalized,displays,choices,capabilities:caps});
    const issues=panel._spValidateConfig(normalized).errors;
    require(!issues.length,issues[0]);
    require(new TextEncoder().encode(JSON.stringify(config)).length<=20480,'CAPACITY_EXCEEDED');
    return config;
}
