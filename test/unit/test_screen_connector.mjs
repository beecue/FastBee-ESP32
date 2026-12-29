import {test} from 'node:test';
import assert from 'node:assert/strict';
import {readFileSync} from 'node:fs';
import vm from 'node:vm';

const source = readFileSync(new URL('../../web-src/modules/ai/ai-mcp-connector.js',import.meta.url),'utf8');
test('screen context jobs are bounded, read-only and pinned to one revision',async () => {
    const window = {}, paths = [];
    vm.runInNewContext(source.replace('window.FastBeeAiMcpConnector = {','window.jobs = JOB_HANDLERS; window.FastBeeAiMcpConnector = {'), {window});
    const read = window.jobs['device.screen.read'];
    assert.equal(typeof read,'function');
    let revision = 'r1';
    window.apiGet = async path => {
        paths.push(path);
        if (path.includes('metadata=1')) return {success:true,revision};
        if (path.includes('state')) return {success:true,data:{items:{},capabilities:{palette:true}}};
        return {success:true,data:{page:2,items:[],total:25,hasMore:false}};
    };
    assert.equal((await read({page:2,kind:'choices'})).revision,'r1');
    assert.ok(paths[1].includes('page=2&pageSize=25'));
    await assert.rejects(read({kind:'choices',page:-1}),/INVALID_ARGUMENT/);
    await assert.rejects(read({kind:'url',page:1}),/INVALID_ARGUMENT/);
    const api = window.apiGet;
    window.apiGet = async path => { if(path.includes('choices')) revision='r2'; return api(path); };
    await assert.rejects(read({kind:'choices',page:2}),/CONFIG_REVISION_CONFLICT/);
});

for (const action of ['preflight', 'apply']) {
    test(action + ' measures the final device request in UTF-8 before dispatch', async () => {
        const posted = [];
        const window = { apiPostJson: async (path, payload) => {
            posted.push([path, Buffer.byteLength(JSON.stringify(payload))]);
            return {success:true, allowed:true, operationId:'screen-test', state:'SUCCEEDED'};
        }};
        vm.runInNewContext(source.replace('window.FastBeeAiMcpConnector = {',
            'window.jobs = JOB_HANDLERS; window.FastBeeAiMcpConnector = {'), {window, TextEncoder});
        const run = window.jobs['device.config.' + action];
        const patch = {title:'温度'};
        const operations = [{section:'screenPanel', patch}];
        const job = {draftId:'d1', baseRevision:'r1', approvalHash:'hash', deviceIdempotencyKey:'once', operations};
        const body = action === 'apply' ? {draftId:'d1', baseRevision:'r1', approvalHash:'hash',
            idempotencyKey:'once', operations} : {baseRevision:'r1', operations};
        patch.title += 'a'.repeat(32768 - Buffer.byteLength(JSON.stringify(body)));
        await run(job);
        patch.title += 'b';
        await assert.rejects(run(job), {message:'CAPACITY_EXCEEDED', known:true});
        assert.deepEqual(posted, [['/api/mcp/config/' + action, 32768]]);
    });
}
