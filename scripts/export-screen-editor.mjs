// Assemble static ES modules at sync time. No eval or device bootstrap in a browser.
import { readFileSync } from 'node:fs';
import { fileURLToPath } from 'node:url';
import { resolve } from 'node:path';

export function screenSource(repo = fileURLToPath(new URL('../', import.meta.url))) {
    const read = name => readFileSync(resolve(repo, 'web-src', name), 'utf8').replaceAll('\r\n', '\n');
    const shared = ['screen-panel-model', 'screen-panel-geometry', 'screen-panel', 'screen-panel-style'].map(name => {
        const source = read('modules/runtime/' + name + '.js');
        const code = source.replace(/ *\/\/ @device-only\n[\s\S]*? *\/\/ @end-device\n/g, '');
        if (/@device-only|@end-device|\bapi(?:Get|Post)|localStorage|\/api\//.test(code)) {
            throw new Error('Device dependency in ' + name);
        }
        return code;
    });
    return ['// Generated from FastBee-Arduino. Do not edit.',
        'export function panelRuntime(document, window, escapeHtml, FBConfirm) {',
        'const AppState = {currentPage:"screen-panel"};', ...shared, 'return AppState;', '}'].join('\n');
}

export function screenPackage(repo = fileURLToPath(new URL('../', import.meta.url))) {
    const read = file => readFileSync(resolve(repo, 'web-src', file), 'utf8').replaceAll('\r\n', '\n');
    const html = read('pages/screen-panel.html').replace(/<link\b[^>]*>/g, '')
        .replace(/<button id="sp-monitor"[^>]*>.*?<\/button>/, '')
        .replace(/<section id="sp-weather-properties"[\s\S]*?(?=<section id="sp-history-properties")/, '')
        .replace(/<section id="sp-history-properties"[\s\S]*?<\/section>/, '');
    if (/<script|<link|type="password"/i.test(html)) throw new Error('Unexpected device markup');
    const css = read('css/screen-panel.css') + '\n' + read('modules/screen/embedded.css');
    return {
        'runtime.mjs': screenSource(repo) + '\nexport const template = ' + JSON.stringify(html)
            + ';\nexport const styles = ' + JSON.stringify(css) + ';\n',
        'embedded.mjs': read('modules/screen/embedded.mjs')
    };
}
