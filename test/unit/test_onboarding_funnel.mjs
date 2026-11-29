import test from 'node:test';
import assert from 'node:assert/strict';
import { mkdtempSync, readFileSync, rmSync, writeFileSync } from 'node:fs';
import { join } from 'node:path';
import { spawnSync } from 'node:child_process';
import { summarizeOnboardingRuns } from '../../scripts/report-onboarding-funnel.js';

const stages = (overrides = {}) => [
  { name: 'flash', status: 'SUCCESS', at: '2026-11-24T00:00:00Z' },
  { name: 'boot', status: 'SUCCESS', at: '2026-11-24T00:00:03Z' },
  { name: 'provision', status: 'SUCCESS', at: '2026-11-24T00:00:10Z', fallbackUsed: false },
  { name: 'pair', status: 'SUCCESS', at: '2026-11-24T00:00:20Z' },
  { name: 'plan', status: 'SUCCESS', at: '2026-11-24T00:00:30Z' },
  { name: 'preflight', status: 'SUCCESS', at: '2026-11-24T00:00:35Z' },
  { name: 'apply', status: 'SUCCESS', at: '2026-11-24T00:00:40Z', persisted: true },
  { name: 'readback', status: 'SUCCESS', at: '2026-11-24T00:00:45Z', readback: true },
  { name: 'observed', status: 'SUCCESS', at: '2026-11-24T00:00:50Z', observed: true, physicalConfirmed: false },
  ...overrides.add || []
].map((stage) => ({ ...stage, ...(overrides[stage.name] || {}) }));

const run = (runId, options = {}) => ({
  runId,
  profileId: options.profileId || 'c3-dht11-oled',
  revision: options.revision || 'user-confirmed',
  developerIntervention: options.developerIntervention || false,
  stages: stages(options.stages)
});

test('automatic recovery stays first-pass while developer redeployment is eventual-only', () => {
  const summary = summarizeOnboardingRuns([
    run('run-normal'),
    run('run-redeploy', { developerIntervention: true, stages: { provision: { fallbackUsed: true } } })
  ]);
  assert.deepEqual(summary.firstPass, { success: 1, attempted: 2 });
  assert.deepEqual(summary.eventualPass, { success: 2, attempted: 2 });
  assert.deepEqual(summary.fallbackUsed, { success: 1, attempted: 2, count: 1 });
  assert.equal(summary.stages.observed.success, 2);
  assert.equal(summary.stages.observed.attempted, 2);
  assert.equal(summary.stages.plan.success, 2);
  assert.equal(summary.stages.preflight.success, 2);
  assert.equal(summary.stages.readback.success, 2);
});

test('AP fallback succeeds only as eventual and never inflates first pass', () => {
  const summary = summarizeOnboardingRuns([
    run('run-serial-direct'),
    run('run-ap-fallback', { stages: { provision: { fallbackUsed: true } } })
  ]);
  assert.deepEqual(summary.firstPass, { success: 1, attempted: 2 });
  assert.deepEqual(summary.eventualPass, { success: 2, attempted: 2 });
  assert.equal(summary.byProfile['c3-dht11-oled/user-confirmed'].firstPassSuccess, 1);
  assert.equal(summary.byProfile['c3-dht11-oled/user-confirmed'].endToEndSuccess, 2);
});

test('missing observed evidence and physical confirmation never imply end-to-end success', () => {
  const summary = summarizeOnboardingRuns([
    run('run-unverified', {
      profileId: 'custom', revision: 'user-confirmed',
      stages: { observed: { status: 'FAILED', observed: false, physicalConfirmed: false, errorCode: 'SENSOR_TIMEOUT' } }
    })
  ]);
  assert.equal(summary.firstPass.success, 0);
  assert.equal(summary.eventualPass.success, 0);
  assert.equal(summary.byProfile['custom/user-confirmed'].endToEndSuccess, 0);
  assert.equal(summary.byProfile['custom/user-confirmed'].physicalConfirmed, 0);
  assert.equal(summary.errors.SENSOR_TIMEOUT, 1);
});

test('physical confirmation without valid observed evidence fails closed', () => {
  assert.throws(() => summarizeOnboardingRuns([
    run('run-forged', { stages: { observed: { observed: false, physicalConfirmed: true } } })
  ]), /physicalConfirmed.*observed/);
});

test('unknown stages, duplicate run stages, empty denominators and secret fields are rejected', () => {
  assert.throws(() => summarizeOnboardingRuns([]), /denominator|empty|runs/i);
  assert.throws(() => summarizeOnboardingRuns([run('run-unknown', { stages: { add: [{ name: 'reboot', status: 'SUCCESS' }] } })]), /unknown stage/);
  const duplicate = run('run-duplicate');
  duplicate.stages.push(duplicate.stages[0]);
  assert.throws(() => summarizeOnboardingRuns([duplicate]), /duplicate runId.*stage/);
  const secret = run('run-secret');
  secret.password = 'never-accept-this';
  assert.throws(() => summarizeOnboardingRuns([secret]), /unknown run field/);
});

test('CLI emits deterministic JSON from the non-secret example fixture', (t) => {
  const directory = mkdtempSync(join('tmp', 'onboarding-funnel-'));
  t.after(() => rmSync(directory, { recursive: true, force: true }));
  const output = join(directory, 'summary.json');
  const result = spawnSync(process.execPath, [
    'scripts/report-onboarding-funnel.js',
    '--input=test/fixtures/onboarding-funnel/runs.example.json',
    `--output=${output}`
  ], { encoding: 'utf8' });
  assert.equal(result.status, 0, result.stdout + result.stderr);
  const first = readFileSync(output, 'utf8');
  const parsed = JSON.parse(first);
  assert.equal(parsed.evidenceLevel, 'SYNTHETIC_EXAMPLE');
  assert.equal(parsed.firstPass.attempted > 0, true);
  assert.equal(first.includes('correct-horse'), false);
});
