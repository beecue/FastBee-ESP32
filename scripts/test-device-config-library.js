'use strict';

const assert = require('node:assert/strict');
const fs = require('node:fs');
const path = require('node:path');
const { generate, validateCandidate } = require('./device-config-library');
const data = require('../test/fixtures/mcp/official-schemes-v1.json');

const sample = data.candidate;
assert(validateCandidate(sample));
assert(!validateCandidate({ ...sample, evidence: data.partial }));
for (const change of [
    data.forbidden, { schemeId: '../escape' }, { version: 0 }, { bindings: { password: 'blocked' } },
    { intents: [{ ...sample.intents[0], sourceInstanceId: 'missing' }] },
    { instances: [...sample.instances, ...sample.instances] },
    { instances: [{ ...sample.instances[0], overrides: { script: 'blocked' } }] }
]) assert.throws(() => validateCandidate({ ...sample, ...change }));

const tmp = path.join(__dirname, '..', 'tmp');
fs.mkdirSync(tmp, { recursive: true });
const base = fs.mkdtempSync(path.join(tmp, 'config-library-'));
const revision = path.join(base, 'boards', sample.profileId, sample.revision);
try {
    fs.mkdirSync(path.join(base, 'pending'));
    fs.mkdirSync(path.join(revision, 'schemes'), { recursive: true });
    const manifest = path.join(revision, 'manifest.json');
    const file = path.join(revision, 'schemes', sample.schemeId + '.json');
    fs.writeFileSync(file, JSON.stringify(sample));
    const meta = { profileId: sample.profileId, revision: sample.revision, chip: sample.chip };
    fs.writeFileSync(manifest, JSON.stringify(meta));
    assert.throws(() => generate(base));
    fs.writeFileSync(manifest, JSON.stringify({ ...meta, deploymentAllowed: true }));
    assert.throws(() => generate(base), /public reuse approval/);
    fs.writeFileSync(manifest, JSON.stringify({ ...meta, deploymentAllowed: true, publicReuseApproved: true }));
    assert.deepEqual(generate(base).candidates, [sample]);
    assert.equal(generate(base).catalog.schemes[0].sha256, 'ab974da0d08b393c650ea10576b571f07c4e8839253c709252834cd87daca537');
    assert.deepEqual(generate(base), generate(base));
    fs.writeFileSync(file, JSON.stringify({ ...sample, ...data.mismatch }));
    assert.throws(() => generate(base));
} finally {
    if (path.dirname(fs.realpathSync(base)) !== fs.realpathSync(tmp)) throw Error('unexpected test directory');
    fs.rmSync(base, { recursive: true });
}
require('./test-device-config-parts');
console.log('Device library checks passed');
