'use strict';

const fs = require('fs');
const path = require('path');

const STAGE_NAMES = Object.freeze(['flash', 'boot', 'provision', 'pair', 'plan', 'preflight', 'apply', 'readback', 'observed']);
const STAGE_SET = new Set(STAGE_NAMES);
const RUN_FIELDS = new Set(['runId', 'profileId', 'revision', 'developerIntervention', 'stages']);
const STAGE_FIELDS = new Set(['name', 'status', 'at', 'errorCode', 'fallbackUsed', 'persisted', 'readback', 'observed', 'physicalConfirmed']);
const CANDIDATE_FIELDS = ['firmwareSha256', 'webSha256', 'backendSha256'];
const SAFE_ID = /^[A-Za-z0-9][A-Za-z0-9_.:-]{0,127}$/;
const SAFE_ERROR = /^[A-Z][A-Z0-9_:-]{0,63}$/;

function assertFields(value, allowed, label) {
    if (!value || typeof value !== 'object' || Array.isArray(value)) throw new Error(`${label} must be an object`);
    for (const key of Object.keys(value)) {
        if (!allowed.has(key)) throw new Error(`unknown ${label} field: ${key}`);
    }
}

function safeId(value, label) {
    if (typeof value !== 'string' || !SAFE_ID.test(value)) throw new Error(`${label} must be a bounded identifier`);
    return value;
}

function validateStage(stage, runId) {
    assertFields(stage, STAGE_FIELDS, 'stage');
    if (!STAGE_SET.has(stage.name)) throw new Error(`unknown stage: ${stage.name}`);
    if (!['SUCCESS', 'FAILED', 'NOT_RUN'].includes(stage.status)) throw new Error(`${runId}: invalid stage status`);
    if (typeof stage.at !== 'string' || !/^\d{4}-\d{2}-\d{2}T\d{2}:\d{2}:\d{2}(?:\.\d{3})?Z$/.test(stage.at)) {
        throw new Error(`${runId}: invalid stage time`);
    }
    if (stage.errorCode !== undefined && (typeof stage.errorCode !== 'string' || !SAFE_ERROR.test(stage.errorCode))) {
        throw new Error(`${runId}: invalid errorCode`);
    }
    for (const key of ['fallbackUsed', 'persisted', 'readback', 'observed', 'physicalConfirmed']) {
        if (stage[key] !== undefined && typeof stage[key] !== 'boolean') throw new Error(`${runId}: ${key} must be boolean`);
    }
    if (stage.physicalConfirmed === true && stage.observed !== true) {
        throw new Error(`${runId}: physicalConfirmed requires observed`);
    }
    return stage;
}

function endToEndSuccess(stages) {
    return STAGE_NAMES.every((name) => stages.get(name)?.status === 'SUCCESS') &&
        stages.get('apply').persisted === true && stages.get('readback').readback === true &&
        stages.get('observed').observed === true;
}

function summarizeOnboardingRuns(input) {
    const envelope = Array.isArray(input) ? { runs: input } : input;
    if (!envelope || typeof envelope !== 'object' || !Array.isArray(envelope.runs) || envelope.runs.length === 0) {
        throw new Error('runs denominator is empty');
    }
    assertFields(envelope, new Set(['schemaVersion', 'evidenceLevel', 'candidate', 'runs']), 'envelope');
    if (envelope.candidate !== undefined) assertFields(envelope.candidate, new Set(CANDIDATE_FIELDS), 'candidate');
    const candidate = {};
    for (const key of CANDIDATE_FIELDS) {
        const value = envelope.candidate?.[key];
        candidate[key] = value === undefined || value === 'NOT_RUN' ? 'NOT_RUN' : safeId(value, `candidate.${key}`);
    }
    const totals = {
        firstPass: { success: 0, attempted: envelope.runs.length },
        eventualPass: { success: 0, attempted: envelope.runs.length },
        fallbackUsed: { success: 0, attempted: envelope.runs.length, count: 0 },
        stages: Object.fromEntries(STAGE_NAMES.map((name) => [name, { success: 0, attempted: 0 }])),
        byProfile: {},
        errors: {}
    };
    const runIds = new Set();
    for (const run of envelope.runs) {
        assertFields(run, RUN_FIELDS, 'run');
        const runId = safeId(run.runId, 'runId');
        if (runIds.has(runId)) throw new Error(`duplicate runId stage owner: ${runId}`);
        runIds.add(runId);
        const profileId = safeId(run.profileId, 'profileId');
        const revision = safeId(run.revision, 'revision');
        if (typeof run.developerIntervention !== 'boolean') throw new Error(`${runId}: developerIntervention must be boolean`);
        if (!Array.isArray(run.stages)) throw new Error(`${runId}: stages must be an array`);
        const stages = new Map();
        for (const rawStage of run.stages) {
            const stage = validateStage(rawStage, runId);
            if (stages.has(stage.name)) throw new Error(`duplicate runId stage: ${runId}/${stage.name}`);
            stages.set(stage.name, stage);
        }
        const successful = endToEndSuccess(stages);
        const fallback = stages.get('provision')?.fallbackUsed === true;
        if (!run.developerIntervention && !fallback && successful) totals.firstPass.success += 1;
        if (successful) totals.eventualPass.success += 1;
        if (fallback) {
            totals.fallbackUsed.count += 1;
            if (successful) totals.fallbackUsed.success += 1;
        }
        const profileKey = `${profileId}/${revision}`;
        const profile = totals.byProfile[profileKey] || {
            attempted: 0, firstPassSuccess: 0, endToEndSuccess: 0, fallbackUsed: 0, physicalConfirmed: 0
        };
        profile.attempted += 1;
        if (!run.developerIntervention && !fallback && successful) profile.firstPassSuccess += 1;
        if (successful) profile.endToEndSuccess += 1;
        if (fallback) profile.fallbackUsed += 1;
        if (stages.get('observed')?.physicalConfirmed === true) profile.physicalConfirmed += 1;
        totals.byProfile[profileKey] = profile;
        for (const name of STAGE_NAMES) {
            const stage = stages.get(name);
            if (!stage || stage.status === 'NOT_RUN') continue;
            totals.stages[name].attempted += 1;
            if (stage.status === 'SUCCESS') totals.stages[name].success += 1;
            if (stage.status === 'FAILED' && stage.errorCode) {
                totals.errors[stage.errorCode] = (totals.errors[stage.errorCode] || 0) + 1;
            }
        }
    }
    totals.byProfile = Object.fromEntries(Object.entries(totals.byProfile).sort(([left], [right]) => left.localeCompare(right)));
    totals.errors = Object.fromEntries(Object.entries(totals.errors).sort(([left], [right]) => left.localeCompare(right)));
    return {
        schemaVersion: 1,
        evidenceLevel: typeof envelope.evidenceLevel === 'string' && SAFE_ID.test(envelope.evidenceLevel)
            ? envelope.evidenceLevel
            : 'UNVERIFIED_INPUT',
        candidate,
        ...totals
    };
}

function main(argv) {
    if (argv.length !== 2) throw new Error('Usage: --input=<runs.json> --output=<summary.json>');
    const inputArg = argv.find((arg) => arg.startsWith('--input='));
    const outputArg = argv.find((arg) => arg.startsWith('--output='));
    if (!inputArg || !outputArg) throw new Error('Both --input and --output are required');
    const input = path.resolve(inputArg.slice('--input='.length));
    const output = path.resolve(outputArg.slice('--output='.length));
    if (!input || !output || input === output) throw new Error('Input and output must be different files');
    const summary = summarizeOnboardingRuns(JSON.parse(fs.readFileSync(input, 'utf8')));
    fs.mkdirSync(path.dirname(output), { recursive: true });
    const temporary = `${output}.tmp`;
    fs.writeFileSync(temporary, `${JSON.stringify(summary, null, 2)}\n`, 'utf8');
    fs.renameSync(temporary, output);
    process.stdout.write(`Onboarding funnel: ${summary.firstPass.success}/${summary.firstPass.attempted} first-pass, ` +
        `${summary.eventualPass.success}/${summary.eventualPass.attempted} eventual\n`);
}

if (require.main === module) {
    try {
        main(process.argv.slice(2));
    } catch (error) {
        console.error(error.message);
        process.exitCode = 1;
    }
}

module.exports = { summarizeOnboardingRuns, STAGE_NAMES };
