'use strict';

const assert = require('node:assert/strict');
const crypto = require('node:crypto');
const fs = require('node:fs');
const path = require('node:path');
const { loadParts, preview } = require('./device-config-parts');

const root = path.join(__dirname, '..');
const examples = path.join(root, 'docs', 'examples');
const id = /^[a-z][a-z0-9_-]{0,63}$/;
const slot = /^[A-Za-z][A-Za-z0-9_]{0,39}$/;
const keys = (obj, required, optional = []) => {
    assert(obj && typeof obj === 'object' && !Array.isArray(obj));
    for (const k of required) assert(Object.hasOwn(obj, k), 'missing field ' + k);
    assert(Object.keys(obj).every(k => required.includes(k) || optional.includes(k)), 'unrecognized field');
};
const valid = value => typeof value === 'string' && id.test(value);
const sha = bytes => crypto.createHash('sha256').update(bytes).digest('hex');

function canonical(value) {
    if (Array.isArray(value)) return value.map(canonical);
    if (value === null || typeof value !== 'object') return value;
    return Object.fromEntries(Object.keys(value).sort().map(k => [k, canonical(value[k])]));
}

function bindings(map) {
    assert(map && typeof map === 'object' && !Array.isArray(map) && Object.keys(map).length <= 32);
    for (const [k, v] of Object.entries(map)) {
        assert(slot.test(k) && !/wifi|password|token|secret|ssid|mqtt|credential|auth|key/i.test(k));
        assert(typeof v === 'string' && /^[A-Za-z0-9_-]{1,40}$/.test(v));
    }
}

function validateCandidate(c) {
    keys(c, ['schemaVersion', 'profileId', 'revision', 'schemeId', 'version', 'chip', 'title',
        'bindings', 'instances', 'intents', 'evidence']);
    assert.equal(c.schemaVersion, 1);
    assert([c.profileId, c.revision, c.schemeId].every(valid));
    assert(Number.isSafeInteger(c.version) && c.version > 0 && c.version <= 2147483647);
    assert(/^ESP32(?:-S3|-C[36]|-P4)?$/.test(c.chip));
    assert(typeof c.title === 'string' && c.title.trim() && /^[\p{L}\p{N} _()-]{1,64}$/u.test(c.title));
    assert(Buffer.byteLength(JSON.stringify(c)) <= 16384);
    bindings(c.bindings);
    const ids = new Set();
    assert(Array.isArray(c.instances) && c.instances.length >= 1 && c.instances.length <= 16);
    for (const row of c.instances) {
        keys(row, ['instanceId', 'driverId', 'driverVersion', 'bindings']);
        assert([row.instanceId, row.driverId, row.driverVersion].every(valid));
        assert(row.instanceId.length <= 40);
        assert(!ids.has(row.instanceId), 'duplicate instance');
        ids.add(row.instanceId);
        bindings(row.bindings);
    }
    assert(Array.isArray(c.intents) && c.intents.length <= 16);
    for (const row of c.intents) {
        const fields = ['kind', 'sourceInstanceId', 'periodSeconds'];
        assert(['sample', 'sample_and_display', 'threshold_alarm'].includes(row.kind));
        if (row.kind !== 'sample') {
            fields.push('displayInstanceId');
            assert(ids.has(row.displayInstanceId));
        }
        if (row.kind === 'threshold_alarm') {
            fields.push('thresholdC');
            assert(Number.isFinite(row.thresholdC) && Number.isInteger(row.thresholdC * 10) && row.thresholdC >= 0 && row.thresholdC <= 50);
        }
        keys(row, fields);
        assert(ids.has(row.sourceInstanceId), 'missing source');
        assert(Number.isInteger(row.periodSeconds) && row.periodSeconds >= 1 && row.periodSeconds <= 86400);
    }
    const checks = ['persisted', 'readback', 'observed', 'physicalConfirmed'];
    keys(c.evidence, ['reportSha256', ...checks]);
    assert(/^[a-f0-9]{64}$/.test(c.evidence.reportSha256));
    assert(checks.every(k => typeof c.evidence[k] === 'boolean'));
    return checks.every(k => c.evidence[k]);
}

function entries(dir) {
    return fs.readdirSync(dir).sort().map(name => {
        const file = path.join(dir, name);
        assert(!fs.lstatSync(file).isSymbolicLink(), 'links outside library are not allowed');
        return file;
    });
}

function generate(base = examples) {
    const safe = file => {
        assert(!fs.lstatSync(file).isSymbolicLink());
        assert(fs.realpathSync(file).startsWith(fs.realpathSync(base) + path.sep));
        return file;
    };
    const load = file => JSON.parse(fs.readFileSync(safe(file), 'utf8'));
    const resources = entries(path.join(base, 'pending')).map(dir => {
        const item = load(path.join(dir, 'verification.json'));
        keys(item, ['id', 'name', 'kind', 'environment', 'state', 'note'], ['image']);
        assert(valid(item.id) && path.basename(dir) === item.id);
        assert(['reference', 'testing'].includes(item.state));
        if (item.image) assert(item.image === 'images/case.png' && fs.existsSync(safe(path.join(dir, item.image))));
        const files = item.kind === 'layout' ? [path.join(dir, 'screen-layout.json')] : entries(path.join(dir, 'config'));
        const resource = { ...item, files: files.map(f => ({ name: path.basename(f), sha256: sha(fs.readFileSync(safe(f))) })) };
        if (item.kind === 'board') {
            const parts = loadParts(item.id, base);
            preview(parts);
            preview(parts, parts.extensions.map(e => e.id));
            resource.parts = {
                profileId: parts.base.profileId,
                deploymentAllowed: false,
                extensions: parts.extensions.map(e => e.id),
                files: ['base.json', 'extensions.json'].map(name => ({
                    name, sha256: sha(fs.readFileSync(safe(path.join(dir, name))))
                }))
            };
        }
        return resource;
    });
    const candidates = [];
    const boards = path.join(base, 'boards');
    if (fs.existsSync(boards)) for (const board of entries(boards)) {
        for (const revision of entries(board)) {
            const manifest = load(path.join(revision, 'manifest.json'));
            assert(manifest.profileId === path.basename(board) && manifest.revision === path.basename(revision));
            const schemes = path.join(revision, 'schemes');
            if (!fs.existsSync(schemes)) continue;
            for (const file of entries(schemes)) {
                const c = load(file);
                const complete = validateCandidate(c);
                assert(c.profileId === manifest.profileId && c.revision === manifest.revision);
                assert(c.chip === manifest.chip && path.basename(file) === c.schemeId + '.json');
                assert(manifest.deploymentAllowed === true && complete, 'incomplete or restricted source');
                assert(manifest.publicReuseApproved === true, 'public reuse approval required');
                candidates.push(c);
            }
        }
    }
    const summaries = candidates.map(c => ({
        profileId: c.profileId, revision: c.revision, schemeId: c.schemeId, version: c.version,
        sha256: sha(JSON.stringify(canonical(c)))
    }));
    return { catalog: { schemaVersion: 1, resources, schemes: summaries }, candidates };
}

function check(args) {
    const modes = ['--dry-run', '--write', '--check'];
    assert(args.length <= 1 && args.every(a => modes.includes(a)), 'use --dry-run, --check or --write');
    const { catalog, candidates } = generate();
    const file = path.join(examples, 'catalog.json');
    const text = JSON.stringify(catalog, null, 2) + '\n';
    if (args.includes('--write')) {
        fs.writeFileSync(file, text);
        const dir = path.join(root, 'artifacts', 'device-config-library', 'exports', sha(text));
        fs.mkdirSync(dir, { recursive: true });
        // Only public scheme data crosses this boundary. Never copy the baseline directory.
        fs.writeFileSync(path.join(dir, 'candidates.json'), JSON.stringify(candidates, null, 2) + '\n');
        for (const [i, c] of candidates.entries()) {
            fs.writeFileSync(path.join(dir, catalog.schemes[i].sha256 + '.json'), JSON.stringify(c));
        }
        console.log('Candidate packages: ' + dir);
    } else if (!args.includes('--dry-run')) {
        assert(fs.readFileSync(file, 'utf8') === text, 'stale device catalog, run --write');
    }
    console.log('Resources=' + catalog.resources.length + ', candidates=' + candidates.length + ', sha256=' + sha(text));
    if (args.includes('--dry-run')) {
        const previous = fs.existsSync(file) ? JSON.parse(fs.readFileSync(file, 'utf8')).schemes : [];
        const changed = (a, b) => a.filter(item => !b.some(other => other.sha256 === item.sha256));
        console.log(JSON.stringify({ add: changed(catalog.schemes, previous), remove: changed(previous, catalog.schemes) }));
    }
}

module.exports = { check, generate, validateCandidate };
