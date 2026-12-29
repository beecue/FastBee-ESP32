/**
 * Test: Validate device startup health and peripheral functionality
 * Purpose: Ensure devices boot correctly and peripherals initialize properly
 */

const { execFile, spawn } = require('child_process');
const fs = require('fs');
const path = require('path');

const BOOT_FAILURE_PATTERNS = Object.freeze([
    /invalid header/i,
    /invalid segment length/i,
    /boot: No bootable app/i,
    /ESP-ROM.*rst:.*xt_watchdog/i,
    /Guru Meditation Error/i,
    /panic'ed/i,
    /stack canary watchpoint triggered/i,
    /CORRUPT HEAP|heap corruption detected/i,
    /Brownout detector was triggered/i,
    /\babort\(\)\s+was\s+called\b/i
]);

function findBootFailurePatterns(output) {
    return BOOT_FAILURE_PATTERNS.filter((pattern) => pattern.test(output));
}

// Mirror TaskStackSnapshot.cpp. Never copy arbitrary log text, pointers or MQTT payloads.
const STACK_SKIP_REASONS = new Set([
    'CAPTURE_BUSY', 'CAPTURE_COOLDOWN', 'INTERNAL_MEMORY_BUDGET', 'TASK_CAPACITY_EXCEEDED',
    'SNAPSHOT_ALLOCATION_FAILED', 'SDK_SNAPSHOT_UNCONFIRMED', 'CAPTURE_CLOCK_UNAVAILABLE', 'SDK_TRACE_UNAVAILABLE'
]);

const D6_WINDOW_MS = 24 * 60 * 60 * 1000;
const STA_MAX_GAP_MS = 600000;
const STACK_MARKER = /full stack sample|task stack low:/;
const BOOT_MARKER = /^\s*(?:rst:0x[0-9a-f]+\b|\[BOOT\]\s+Chip:)/i;
const protocolLine = /\[MQTT|\[PROTO-ALIVE\]/i;

function parseStackRecord(line) {
    if (line.length > 192) return null;
    const text = line.replace(/^\[\d{4}-\d\d-\d\d \d\d:\d\d:\d\d\] \[(?:ERROR|WARN |INFO |DEBUG)\] /, '');
    const skip = /^Health: full stack sample skipped: ([A-Z_]+)$/.exec(text);
    if (skip && STACK_SKIP_REASONS.has(skip[1])) return { skip: skip[1] };
    const detail = /^Health: task stack low: num=(\d+) prio=(\d+) state=(\d+) hwm=(\d+)B(?: owner=(idle-core[01]|timer-daemon|ipc-core[01]|unknown))?$/.exec(text);
    if (detail) {
        const [task, priority, state, hwmBytes] = detail.slice(1, 5).map(Number);
        if (task > 0xffffffff || priority > 0xffffffff || state > 0xffffffff || hwmBytes >= 1024) return null;
        const entry = { task, priority, state, hwmBytes };
        if (detail[5]) entry.owner = detail[5];
        return entry;
    }
    const lowRow = /^Health: full stack sample: (\d+)\/(\d+) tasks <1KB, minHwm=(\d+)B took=(\d+)us$/.exec(text);
    const okRow = /^Health: full stack sample ok: tasks=(\d+) minHwm=(\d+)B took=(\d+)us$/.exec(text);
    if (!lowRow && !okRow) return null;
    const low = lowRow ? Number(lowRow[1]) : 0;
    const [tasks, minHwmBytes, durationUs] = (lowRow || okRow).slice(-3).map(Number);
    if (!tasks || tasks > 48 || low > tasks || (lowRow && !low) || (minHwmBytes < 1024) !== Boolean(low) ||
        minHwmBytes > 0xffffffff || durationUs > 0xffffffff) return null;
    return { tasks, low, minHwmBytes, durationUs };
}

// Keep both host receipt clocks local to one serial handle. Never use the
// device's timestamp prefix for elapsed time or join distinct captures.
function createStackTracker(start = null) {
    const timed = start !== null;
    const stack = {
        summaries: 0, minHwmBytes: null, last: null, skips: {}, lowTasks: [], omitted: 0,
        validGroups: 0, incompleteGroups: 0, badFrames: 0, unknownOwnerRows: 0,
        bootMarkers: 0, ipcMinHwmBytes: { 'ipc-core0': null, 'ipc-core1': null },
        firstBadFrameMs: null, lastBadFrameMs: null, firstBadFrameWallMs: null, lastBadFrameWallMs: null,
        badFrameMissingPrefix: 0, badFrameMultiplePrefixes: 0, badFrameMissingEnd: 0,
        badFrameUnterminated: 0, lastBadFrame: null,
        gateSamples: 0, gateChanges: 0, lastGateMs: null, lastGateFlags: null,
        gateOutputFailures: 0, gateFlagErrors: 0, gateFlagMask: 0, initialGateFlags: null,
        observedMinimumBytes: null,
        timingAvailable: timed, firstValidMs: null, lastValidMs: null, validSpanMs: null,
        firstValidWallMs: null, lastValidWallMs: null, wallSpanMs: null,
        wallMinGapMs: null, wallMaxGapMs: null, wallGapsOver600s: 0, wallGapsUnder300s: 0,
        minGapMs: null, maxGapMs: null, gapsOver600s: 0, gapsUnder300s: 0, continuous24h: false
    };
    if (timed) Object.assign(stack, { events: [], eventsOmitted: 0, gateEvents: [], gateEventsOmitted: 0 });
    const tasks = new Set();
    const owners = new Map();
    let firstDetailMs = null, firstDetailWallMs = null, minimum = null, duplicate = false;
    function endGroup() {
        tasks.clear();
        owners.clear();
        duplicate = false;
        firstDetailMs = firstDetailWallMs = minimum = null;
    }
    function record(line, terminated = true) {
        if (BOOT_MARKER.test(line)) {
            stack.bootMarkers++;
            stack.lastGateMs = null;
            stack.lastGateFlags = null;
            if (tasks.size) stack.incompleteGroups++;
            endGroup();
            return false;
        }
        // A gate change proves only that the periodic sampler ran (possibly
        // skipped). It cannot repair a damaged line or supply a missing group.
        const gate = terminated && line.length <= 512 && /^\[METRICS\] [^\r\n]* up=\d+s d6Ms=(\d{1,10})(?: d6Flags=(\d{1,2}))?\r?$/.exec(line);
        if (/^\[METRICS\] /.test(line) && line.includes('d6Flags=') && !protocolLine.test(line) &&
            (!gate || !gate[2] || Number(gate[1]) > 0xffffffff || Number(gate[2]) > 31 ||
                line.indexOf('d6Flags=') !== line.lastIndexOf('d6Flags='))) {
            stack.gateFlagErrors++;
            return false;
        }
        if (gate && Number(gate[1]) <= 0xffffffff && !protocolLine.test(line)) {
            const uptimeMs = Number(gate[1]);
            const flags = gate[2] === undefined ? null : Number(gate[2]);
            stack.gateSamples++;
            if (stack.lastGateMs === uptimeMs && stack.lastGateFlags !== flags) stack.gateFlagErrors++;
            if (stack.lastGateMs !== uptimeMs) {
                // This first observation can refer to a sample before the window.
                if (stack.gateSamples === 1) stack.initialGateFlags = flags;
                if (flags) stack.gateOutputFailures++;
                stack.lastGateFlags = flags;
                stack.gateFlagMask |= flags ?? 0;
                const intervalMs = stack.lastGateMs === null ? null : (uptimeMs - stack.lastGateMs) >>> 0;
                if (intervalMs !== null) stack.gateChanges++;
                if (timed) {
                    if (stack.gateEvents.length < 1024) {
                        stack.gateEvents.push({ offsetMs: performance.now() - start.mono, wallOffsetMs: Date.now() - start.wall,
                            boot: stack.bootMarkers, uptimeMs, intervalMs, flags });
                    } else stack.gateEventsOmitted++;
                }
                stack.lastGateMs = uptimeMs;
            }
        }
        if (!STACK_MARKER.test(line) || /^\[(?:MQTT|PROTO-ALIVE)/i.test(line)) return false;
        const offsetMs = timed ? performance.now() - start.mono : null;
        const wallOffsetMs = timed ? Date.now() - start.wall : null;
        const event = terminated && parseStackRecord(line.replace(/\r$/, ''));
        if (!event) {
            stack.badFrames++;
            const markers = line.split('Health: ', 3).length - 1;
            const hasEnd = /(?:us|B|owner=[a-z0-9-]+|skipped: [A-Z_]+)\r?$/.test(line);
            if (!markers) stack.badFrameMissingPrefix++;
            if (markers > 1) stack.badFrameMultiplePrefixes++;
            if (!hasEnd) stack.badFrameMissingEnd++;
            if (!terminated) stack.badFrameUnterminated++;
            stack.lastBadFrame = {
                kind: line.includes('task stack low:') ? 'detail' : line.includes('sample skipped') ? 'skip' :
                    line.includes('sample ok') ? 'ok' : 'summary',
                hasPrefix: markers > 0, hasEnd, terminated, sizeBucket: Math.min(48, Math.floor(line.length / 32))
            };
            stack.firstBadFrameMs ??= offsetMs;
            stack.firstBadFrameWallMs ??= wallOffsetMs;
            stack.lastBadFrameMs = offsetMs;
            stack.lastBadFrameWallMs = wallOffsetMs;
            if (tasks.size) stack.incompleteGroups++;
            endGroup();
            return true;
        }
        if (!event.skip) {
            stack.observedMinimumBytes = Math.min(stack.observedMinimumBytes ?? Infinity,
                event.hwmBytes ?? event.minHwmBytes);
        }
        if (timed) {
            if (stack.events.length < 4096) stack.events.push({ offsetMs, wallOffsetMs, boot: stack.bootMarkers, ...event });
            else stack.eventsOmitted++;
        }
        if (event.skip) {
            stack.skips[event.skip] = (stack.skips[event.skip] || 0) + 1;
            if (tasks.size) stack.incompleteGroups++;
            endGroup();
        } else if (event.task !== undefined) {
            if (stack.lowTasks.length < 48) stack.lowTasks.push(event);
            else stack.omitted++;
            if (!event.owner || event.owner === 'unknown') stack.unknownOwnerRows++;
            firstDetailMs ??= offsetMs;
            firstDetailWallMs ??= wallOffsetMs;
            if (tasks.size >= 48 || tasks.has(event.task)) duplicate = true;
            else tasks.add(event.task);
            // Only an explicit, whitelisted role in a complete group counts.
            if (event.owner && event.owner !== 'unknown') {
                if (owners.has(event.owner)) duplicate = true;
                owners.set(event.owner, event.hwmBytes);
            }
            minimum = Math.min(minimum ?? event.hwmBytes, event.hwmBytes);
        } else {
            // Preserve the legacy summary count and minimum even if the
            // corresponding task detail was outside this capture.
            stack.summaries++;
            stack.last = event;
            stack.minHwmBytes = Math.min(stack.minHwmBytes ?? event.minHwmBytes, event.minHwmBytes);
            if (duplicate || tasks.size !== event.low || (tasks.size && minimum !== event.minHwmBytes) ||
                (timed && tasks.size && (offsetMs < firstDetailMs || offsetMs - firstDetailMs > 5000 ||
                    wallOffsetMs < firstDetailWallMs || wallOffsetMs - firstDetailWallMs > 5000))) {
                stack.incompleteGroups++;
            } else {
                stack.validGroups++;
                for (const [owner, hwm] of owners) {
                    if (!Object.hasOwn(stack.ipcMinHwmBytes, owner)) continue;
                    stack.ipcMinHwmBytes[owner] = Math.min(stack.ipcMinHwmBytes[owner] ?? hwm, hwm);
                }
                if (timed) {
                    if (stack.lastValidMs !== null) {
                        const gap = offsetMs - stack.lastValidMs;
                        stack.minGapMs = Math.min(stack.minGapMs ?? gap, gap);
                        stack.maxGapMs = Math.max(stack.maxGapMs ?? gap, gap);
                        if (gap > 600000) stack.gapsOver600s++;
                        if (gap < 300000) stack.gapsUnder300s++;
                        stack.validSpanMs = offsetMs - stack.firstValidMs;
                        const wallGap = wallOffsetMs - stack.lastValidWallMs;
                        stack.wallMinGapMs = Math.min(stack.wallMinGapMs ?? wallGap, wallGap);
                        stack.wallMaxGapMs = Math.max(stack.wallMaxGapMs ?? wallGap, wallGap);
                        if (wallGap > 600000) stack.wallGapsOver600s++;
                        if (wallGap < 300000) stack.wallGapsUnder300s++;
                        stack.wallSpanMs = wallOffsetMs - stack.firstValidWallMs;
                    }
                    stack.firstValidMs ??= offsetMs;
                    stack.firstValidWallMs ??= wallOffsetMs;
                    stack.lastValidMs = offsetMs;
                    stack.lastValidWallMs = wallOffsetMs;
                }
            }
            endGroup();
        }
        return true;
    }
    function finish(healthy = false, identityInterrupted = false, staCoverage = false) {
        if (tasks.size) stack.incompleteGroups++;
        endGroup();
        if (stack.bootMarkers || identityInterrupted) {
            stack.ipcMinHwmBytes = { 'ipc-core0': null, 'ipc-core1': null };
        }
        stack.continuous24h = timed && healthy && staCoverage && !stack.bootMarkers && !identityInterrupted &&
            stack.validSpanMs >= D6_WINDOW_MS && stack.wallSpanMs >= D6_WINDOW_MS &&
            !stack.wallGapsOver600s && !stack.wallGapsUnder300s &&
            !stack.gapsOver600s && !stack.gapsUnder300s && !stack.badFrames &&
            !stack.incompleteGroups && !stack.eventsOmitted && !stack.gateEventsOmitted &&
            !stack.gateOutputFailures && !stack.gateFlagErrors && !Object.keys(stack.skips).length;
        return stack;
    }
    return { record, finish };
}

function extractDiagnostics(output, noMqtt = false) {
    const tracker = createStackTracker();
    const mqtt = { states: {}, failures: {}, webDeferred: 0 };
    const count = (counts, key) => { counts[key] = (counts[key] || 0) + 1; };
    // A timeout may cut the last record anywhere, even in the middle of a number.
    for (const match of output.matchAll(/^([^\n]+)(\n|$)/gm)) {
        const line = match[1].replace(/\r$/, '');
        if (tracker.record(line, Boolean(match[2])) || noMqtt || !match[2] || line.length > 192) continue;
        if (line.startsWith('[PROTO-ALIVE]')) {
            const m = /^\[PROTO-ALIVE\] handle called heap=\d{1,10} mqtt=(?:(?:0x)?[a-f0-9A-F]{6,8} conn=([01])|(disabled|off|NULL\(start-failed\)))$/.exec(line);
            if (m) count(mqtt.states, m[2] || (m[1] === '1' ? 'connected' : 'disconnected'));
        } else if (line.startsWith('[MQTT]')) {
            const m = /^\[MQTT\] Connect FAILED rc=(-?\d{1,3}) \(cnt=\d{1,10}\)$/.exec(line);
            if (m) count(mqtt.failures, m[1]);
            if (line === '[MQTT] Reconnect deferred: web foreground request active') mqtt.webDeferred++;
        }
    }
    const taskStack = tracker.finish();
    return noMqtt ? { taskStack } : { taskStack, mqtt };
}

function writeJsonReport(outputPath, result) {
    const resolvedPath = path.resolve(outputPath);
    fs.mkdirSync(path.dirname(resolvedPath), { recursive: true });
    fs.writeFileSync(resolvedPath, JSON.stringify(result, null, 2));
}

class DeviceHealthChecker {
    constructor() {
        this.results = [];
        this.errors = [];
        this.warnings = [];
        this.successes = [];
        this.serialTimeoutMs = 20000;
        this.requireSta = false;
        this.noMqtt = false;
        this.watchParent = false;
    }

    normalizePort(port) {
        const value = String(port).trim();
        return /^COM\d+$/i.test(value) ? value.toUpperCase() : `COM${value}`;
    }

    collectNumbers(output, pattern) {
        const values = [];
        let match;
        while ((match = pattern.exec(output)) !== null) {
            values.push(Number(match[1]));
        }
        return values.filter(Number.isFinite);
    }

    summarizeNumbers(values) {
        return {
            samples: values.length,
            min: values.length ? values.reduce((a, b) => Math.min(a, b)) : null,
            max: values.length ? values.reduce((a, b) => Math.max(a, b)) : null,
            last: values.length ? values[values.length - 1] : null
        };
    }

    extractUptimeSeconds(output) {
        const values = [];
        let match;
        // Preserve serial order across interleaved STATUS and METRICS lines.
        const uptime = /\b(?:uptime=(\d+)h(\d+)m(\d+)s|up=(\d+)s)\b/gi;
        while ((match = uptime.exec(output)) !== null) {
            values.push(match[4] !== undefined ? Number(match[4])
                : Number(match[1]) * 3600 + Number(match[2]) * 60 + Number(match[3]));
        }
        return values.filter(Number.isFinite);
    }

    extractNetworkState(output) {
        const candidates = [];
        const statusPattern = /^\[STATUS\][ \t]+WiFi=(CONNECTED|AP_MODE)\b[^\r\n]*\b(?:ip|ap_ip)=(\d{1,3}(?:\.\d{1,3}){3})\b/gim;
        const disconnectedPattern = /^\[STATUS\][ \t]+WiFi=(DISCONNECTED|CONNECTING|CONNECT_FAILED|CONN_FAIL|UNKNOWN|NO_SSID|IDLE)\b/gim;
        const connectedPattern = /^\[WiFi\][ \t]+Connected![ \t]+IP=(\d{1,3}(?:\.\d{1,3}){3})\b/gim;
        let match;
        let staReports = 0;

        while ((match = statusPattern.exec(output)) !== null) {
            // A WiFi event and the STATUS line that follows it are not two
            // independent STA reports. Only count complete periodic records.
            if (match[1] === 'CONNECTED' && /^ rssi=-?\d+ ch=\d+\r?\n/.test(output.slice(statusPattern.lastIndex))) {
                staReports++;
            }
            candidates.push({
                index: match.index,
                mode: match[1].toUpperCase() === 'CONNECTED' ? 'STA' : 'AP',
                ip: match[2]
            });
        }
        while ((match = connectedPattern.exec(output)) !== null) {
            candidates.push({ index: match.index, mode: 'STA', ip: match[1] });
        }
        while ((match = disconnectedPattern.exec(output)) !== null) {
            candidates.push({ index: match.index, mode: match[1].toUpperCase(), ip: null });
        }

        candidates.sort((a, b) => a.index - b.index);
        const states = new Set(candidates.filter(item => item.mode === 'STA').map(item => item.ip));
        return { mode: candidates.at(-1)?.mode ?? null, ip: candidates.at(-1)?.ip ?? null, staReports,
            staAddressChanged: states.size > 1, staInterrupted: candidates.some(item => item.mode !== 'STA') };
    }

    extractTelemetry(output, serial = output) {
        if (this.noMqtt) {
            output = output.replace(/^.*(?:\[MQTT\S*\]|\[PROTO-ALIVE\]).*$/gim, '');
            serial = output;
        }
        // Keep minima and last samples across interleaved records from the same pool.
        const dramFree = this.collectNumbers(output,
            /^(?:\[METRICS\].*?\bdram8|\[STATUS\].*?\bfree8|\[LOOP-ALIVE\]\s+heap)=(\d+)\b/gim);
        const bootHeap = this.collectNumbers(output, /\[BOOT\]\s+Platform ready!\s+Heap:\s*(\d+)\s+bytes/gi);
        // MALLOC_CAP_8BIT may span both pools, including when less than 1 MiB remains.
        const protocolHeap = this.collectNumbers(output, /^\[PROTO-ALIVE\] handle called heap=(\d+)\b/gm);
        const largestBlock = this.collectNumbers(output, /^\[(?:METRICS|STATUS|PROTO-ALIVE)\].*?\bblk8=(\d+)\b/gim);
        const explicitPsram = this.collectNumbers(output, /^(?:\[BOOT\].*?Free PSRAM:\s*|\[STATUS\].*?\bpsram=)(\d+)\b/gim);
        const uptime = this.extractUptimeSeconds(output);
        const network = this.extractNetworkState(output);
        return {
            dramFree: this.summarizeNumbers(dramFree),
            largestBlock: this.summarizeNumbers(largestBlock),
            psramFree: this.summarizeNumbers(explicitPsram),
            heap8: this.summarizeNumbers(protocolHeap),
            bootHeap: this.summarizeNumbers(bootHeap),
            dramBootMinimum: this.summarizeNumbers(this.collectNumbers(output, /^\[METRICS\] heap=\d+ min=(\d+)\b/gm)),
            fragmentationPercent: this.summarizeNumbers(this.collectNumbers(output, /^\[METRICS\].*?\bfrag=(\d+)%/gm)),
            ...extractDiagnostics(serial, this.noMqtt),
            uptime: this.summarizeNumbers(uptime),
            networkMode: network.mode,
            staReports: network.staReports,
            staAddressChanged: network.staAddressChanged,
            staInterrupted: network.staInterrupted,
            ip: network.ip
        };
    }

    /**
     * Check serial output for boot success indicators
     */
    getSerialCaptureMaxBuffer() {
        // STATUS/METRICS heartbeats accumulate during long acceptance runs.
        // Scale the host-side capture buffer with the requested duration so an
        // eight-hour healthy device is not killed by execFile's default cap.
        const estimatedBytes = Math.ceil(this.serialTimeoutMs / 1000) * 512;
        return Math.min(16 * 1024 * 1024, Math.max(1024 * 1024, estimatedBytes));
    }

    checkSerialOutput(port) {
        return new Promise((resolve) => {
            const portName = this.normalizePort(port);
            console.log(`\n🔍 Checking serial output on ${portName}...`);

            const args = [
                'device', 'monitor', '--port', portName, '--baud', '115200',
                '--dtr', '0', '--rts', '0', '--filter', 'direct', '--quiet', '--no-reconnect'
            ];
            if (this.noMqtt) {
                resolve(this.captureRestricted(portName, args));
                return;
            }
            execFile('pio', args, {
                timeout: this.serialTimeoutMs,
                maxBuffer: this.getSerialCaptureMaxBuffer(),
                env: { ...process.env, PYTHONUNBUFFERED: '1' }
            }, (error, stdout, stderr) => {
                    const output = [stdout, stderr].filter(Boolean).join('\n');
                    const timedOut = error && (error.code === 'ETIMEDOUT' ||
                        (error.killed && error.code == null));
                    // PlatformIO can return zero after reporting a lost port on stderr.
                    const captureFailed = Boolean(error && !timedOut) || /Disconnected \(/i.test(stderr || '');
                    if (captureFailed) {
                        this.errors.push(`${portName}: serial capture failed`);
                    }
                    
                    let hasError = false;
                    let hasSuccess = false;
                    let bootFailureDetected = false;
                    
                    // Check for success patterns
                    const successPatterns = [
                        /\[BOOT\] Platform ready/i,
                        /\[STATUS\].*OK/i,
                        /\[HEARTBEAT\]/i,
                        /\[LOOP-ALIVE\].*heap=/i,
                        /\[PROTO-ALIVE\].*heap=/i,
                        /\[STATUS\].*uptime=/i,
                        /WiFi\.begin/i,
                        /Mode: AP\/STA/i,
                        /FastBee.*ready/i
                    ];
                    
                    const telemetry = this.extractTelemetry(output, stdout || '');
                    
                    findBootFailurePatterns(output).forEach(pattern => {
                        hasError = true;
                        bootFailureDetected = true;
                        this.errors.push(`${portName}: Boot failure detected - Pattern: ${pattern}`);
                    });
                    
                    successPatterns.forEach(pattern => {
                        if (pattern.test(output)) {
                            hasSuccess = true;
                            this.successes.push(`${portName}: Success pattern found - ${pattern}`);
                        }
                    });

                    if (this.requireSta && (telemetry.networkMode !== 'STA' || !telemetry.ip)) {
                        hasError = true;
                        this.errors.push(
                            `${portName}: STA required, observed ${telemetry.networkMode || 'UNKNOWN'} ` +
                            `at ${telemetry.ip || 'no IP'}`
                        );
                    }
                    
                    const result = {
                        port: portName,
                        status: captureFailed ? 'error' : hasError ? 'failed' : (hasSuccess ? 'success' : 'unknown'),
                        // The monitor distinguishes silent windows from gaps by this field.
                        // Never persist raw serial lines, even on errors or partial captures.
                        bootLog: output.trim() ? `capture present; bootFailure=${bootFailureDetected}` : '',
                        serialOutput: output,
                        telemetry
                    };
                    
                    this.results.push(result);
                    
                    if (hasError) {
                        console.log(bootFailureDetected
                            ? `  ❌ FAILED: Boot loop or corruption detected`
                            : `  ❌ FAILED: Device health requirement not met`);
                    } else if (hasSuccess) {
                        console.log(`  ✅ SUCCESS: Normal boot sequence detected`);
                    } else {
                        console.log(`  ⚠️ UNKNOWN: Could not determine boot status`);
                    }
                    
                    resolve(result);
                });
        });
    }

    // Keep a single port open across D6 intervals. Only bounded numeric
    // summaries survive a line, never payloads, SSIDs or raw console text.
    captureRestricted(port, args) {
        return new Promise((resolve) => {
            const expectedSta = this.requireSta ? process.env.FASTBEE_EXPECTED_STA : null;
            if (this.requireSta && (!expectedSta || !require('net').isIPv4(expectedSta) ||
                /^(?:0|127)\./.test(expectedSta) || Number(expectedSta.split('.')[0]) >= 224)) {
                throw new Error('A fixed unicast FASTBEE_EXPECTED_STA is required');
            }
            const parent = this.watchParent ? process.stdin : null;
            if (parent && (!expectedSta || parent.isTTY || !parent.readable || parent.readableEnded || parent.destroyed)) {
                throw new Error('Parent supervision requires an open redirected input pipe');
            }
            const started = performance.now();
            const wallStarted = Date.now();
            const tracker = createStackTracker({ mono: started, wall: wallStarted });
            const elapsed = () => Math.floor(performance.now() - started);
            const telemetry = this.extractTelemetry('');
            let carry = '', discard = false, present = false, bootFailure = false;
            let timedOut = false, captureFailed = false, stoppedOnIdentity = false;
            let failure = null, stderrTail = '', frames = 0;
            let firstSampleMs = null, lastSampleMs = null;
            let staAddress = null;
            telemetry.staAddressChanged = false;
            telemetry.staInterrupted = false;
            telemetry.serialOverflows = 0;
            telemetry.serialDecodeErrors = 0;
            telemetry.uptimeResets = 0;
            telemetry.uptimeAmbiguous = 0;
            telemetry.staMatched = false;
            telemetry.staCoverage = false;
            telemetry.staFirstMs = telemetry.staLastMs = null;
            telemetry.staFirstWallMs = telemetry.staLastWallMs = null;
            telemetry.staMaxGapMs = telemetry.staWallMaxGapMs = null;
            const checkStaGap = (heartbeat) => {
                // Include both window edges. Keep sub-ms host precision at
                // the upper bound, and reject a backwards receipt clock.
                const mono = performance.now() - started;
                const wall = Date.now() - wallStarted;
                const gap = mono - (telemetry.staLastMs ?? 0);
                const wallGap = wall - (telemetry.staLastWallMs ?? 0);
                telemetry.staMaxGapMs = Math.max(telemetry.staMaxGapMs ?? 0, gap);
                telemetry.staWallMaxGapMs = Math.max(telemetry.staWallMaxGapMs ?? 0, wallGap);
                if (gap < 0 || wallGap < 0 || gap > STA_MAX_GAP_MS || wallGap > STA_MAX_GAP_MS) {
                    telemetry.staInterrupted = true;
                }
                if (heartbeat) {
                    telemetry.staFirstMs ??= mono;
                    telemetry.staFirstWallMs ??= wall;
                    telemetry.staLastMs = mono;
                    telemetry.staLastWallMs = wall;
                }
            };
            // Invoke the interpreter directly. On Windows killing a pio.exe
            // launcher need not terminate the Python process holding the port.
            const penv = path.join(require('os').homedir(), '.platformio', 'penv', 'Scripts', 'python.exe');
            const python = process.env.FASTBEE_PYTHON || (fs.existsSync(penv) ? penv : 'python');
            const env = { ...process.env, PYTHONUNBUFFERED: '1' };
            for (const key of Object.keys(env)) if (key.toUpperCase() === 'FASTBEE_EXPECTED_STA') delete env[key];
            const child = spawn(python, ['-m', 'platformio', ...args], {
                windowsHide: true, stdio: ['pipe', 'pipe', 'pipe'],
                env
            });
            const timer = setTimeout(() => {
                timedOut = true;
                child.kill();
            }, this.serialTimeoutMs);
            const stopCapture = () => {
                if (stoppedOnIdentity) return;
                stoppedOnIdentity = true;
                carry = '';
                clearTimeout(timer);
                child.kill();
            };
            const heartbeatTimer = expectedSta ? setInterval(() => {
                checkStaGap(false);
                if (telemetry.staInterrupted) stopCapture();
            }, 1000) : null;
            const onParentLost = () => {
                telemetry.parentInterrupted = true;
                stopCapture();
            };
            const parentEvents = ['end', 'error', 'close', 'data'];
            // Keep only a fixed classification. Driver diagnostics can contain
            // private data, and tokens may straddle two pipe reads on Windows.
            const fail = reason => {
                failure ??= reason;
                captureFailed = true;
                clearTimeout(timer);
                child.kill();
            };
            child.on('error', () => { captureFailed = true; failure ??= 'processError'; });
            child.stdout.on('error', () => fail('stdoutError'));
            child.stderr?.on('error', () => fail('stderrError'));
            child.stderr?.on('data', chunk => {
                const text = stderrTail + chunk.toString();
                stderrTail = text.slice(-32);
                if (/ClearCommError/i.test(text)) fail('ClearCommError');
                else if (/SerialException|Disconnected \(/i.test(text)) fail('serialError');
            });
            child.stdout.setEncoding('utf8');
            child.stdout.on('data', chunk => {
                if (stoppedOnIdentity) return;
                const lines = (carry + chunk).split('\n');
                carry = lines.pop();
                for (const line of lines) {
                    if (discard) { discard = false; continue; }
                    frames++;
                    if (protocolLine.test(line)) {
                        if (STACK_MARKER.test(line)) tracker.record(line, false);
                        continue;
                    }
                    if (BOOT_MARKER.test(line) || /^\s*(?:ESP-ROM:|\[BOOT\])/i.test(line) ||
                        findBootFailurePatterns(line).length) {
                        bootFailure = true;
                        tracker.record(line);
                        return stopCapture();
                    }
                    if (this.requireSta && /^\[WiFi\]\s+Disconnected!/i.test(line)) {
                        telemetry.staInterrupted = true;
                        return stopCapture();
                    }
                    if (line.includes('\ufffd')) telemetry.serialDecodeErrors++;
                    if (line.length > 512) {
                        telemetry.serialOverflows++;
                        tracker.record(line, false);
                        continue;
                    }
                    if (tracker.record(line)) {
                        present = true;
                        continue;
                    }
                    if (!/^(?:\[(?:STATUS|METRICS|LOOP-ALIVE|BOOT|WiFi)\]|(?:\[\d{4}-.*?\] \[\w+ *\] )?Health: )/.test(line)) continue;
                    present = true;
                    const networkLine = /^\[STATUS\]\s+WiFi=|^\[WiFi\]/i.test(line);
                    // SSIDs and connection messages cannot supply heap or
                    // uptime readings, even if they contain a field name.
                    const sample = this.requireSta && networkLine ? this.extractNetworkState(line + '\n')
                        : this.extractTelemetry(line.replace(/\s+mqtt_q=\S+/g, '') + '\n');
                    const mode = sample.networkMode ?? sample.mode;
                    if (this.requireSta && !mode && /^(?:\[STATUS\]\s+WiFi=|\[WiFi\]\s+Connected!)/i.test(line)) {
                        telemetry.staInterrupted = true;
                        return stopCapture();
                    }
                    const now = elapsed();
                    for (const [key, value] of Object.entries(sample)) {
                        if (!value?.samples) continue;
                        const dest = telemetry[key];
                        if (key === 'uptime' && dest.samples && value.last < dest.last - 5) {
                            // Old firmware used millis()/1000. A rollover and a
                            // reboot in the same 600 s window cannot be separated.
                            if (dest.last <= 4294967 && 4294967 - dest.last + value.last <= 600) telemetry.uptimeAmbiguous++;
                            else telemetry.uptimeResets++;
                        }
                        dest.min = Math.min(dest.min ?? value.min, value.min);
                        dest.max = Math.max(dest.max ?? value.max, value.max);
                        dest.last = value.last;
                        dest.samples += value.samples;
                        if (key === 'dramFree') {
                            firstSampleMs ??= now;
                            lastSampleMs = now;
                        }
                    }
                    if (mode) {
                        telemetry.staReports += sample.staReports;
                        if (mode === 'STA') {
                            if ((expectedSta && sample.ip !== expectedSta) ||
                                (staAddress && staAddress !== sample.ip)) telemetry.staAddressChanged = true;
                            if (expectedSta && sample.staReports && !telemetry.staAddressChanged) checkStaGap(true);
                            staAddress = sample.ip;
                        } else if (staAddress || this.requireSta) telemetry.staInterrupted = true;
                        telemetry.networkMode = mode;
                        if (!this.requireSta) telemetry.ip = sample.ip;
                    }
                    if (telemetry.staAddressChanged || telemetry.uptimeResets || telemetry.uptimeAmbiguous ||
                        (this.requireSta && telemetry.staInterrupted)) {
                        // Never consume the remaining records as the same device.
                        return stopCapture();
                    }
                }
                if (carry.length > 512) {
                    if (!discard && !protocolLine.test(carry)) {
                        telemetry.serialOverflows++;
                        tracker.record(carry, false);
                    }
                    carry = '';
                    discard = true;
                }
            });
            child.on('close', code => {
                clearTimeout(timer);
                clearInterval(heartbeatTimer);
                if (parent) {
                    for (const event of parentEvents) parent.off(event, onParentLost);
                    parent.pause();
                }
                const failed = captureFailed || (!timedOut && !stoppedOnIdentity) || (Number.isInteger(code) && code !== 0);
                if (!discard && carry && !protocolLine.test(carry)) {
                    tracker.record(carry, false);
                    if (this.requireSta && /^(?:\[STATUS\]\s+WiFi=|\[WiFi\]\s+(?:Disconnected|Connected)!)/i.test(carry)) {
                        telemetry.staInterrupted = true;
                    }
                }
                if (expectedSta) {
                    checkStaGap(false);
                    telemetry.staMatched = staAddress === expectedSta && !telemetry.staAddressChanged &&
                        !telemetry.staInterrupted && !stoppedOnIdentity && !failed;
                    telemetry.staCoverage = telemetry.staMatched && telemetry.staReports >= 2 &&
                        telemetry.staLastMs > telemetry.staFirstMs;
                }
                const interrupted = bootFailure || (this.requireSta && !telemetry.staCoverage) || stoppedOnIdentity;
                const clean = !failed && telemetry.dramFree.samples > 0 && !telemetry.serialOverflows &&
                    !telemetry.serialDecodeErrors && !telemetry.staInterrupted;
                const stack = telemetry.taskStack = tracker.finish(clean, interrupted, telemetry.staCoverage);
                const unhealthy = interrupted || telemetry.serialOverflows || telemetry.serialDecodeErrors ||
                    stack.bootMarkers || stack.badFrames || stack.incompleteGroups || Object.keys(stack.skips).length ||
                    stack.gateOutputFailures || stack.gateFlagErrors ||
                    (stack.observedMinimumBytes !== null && stack.observedMinimumBytes < 512) ||
                    (this.serialTimeoutMs >= D6_WINDOW_MS && !stack.continuous24h);
                if (failed || unhealthy) this.errors.push(`${port}: restricted capture failed`);
                const report = {
                    port, telemetry,
                    status: failed ? 'error' : unhealthy ? 'failed' : telemetry.dramFree.samples ? 'success' : 'unknown',
                    bootLog: present || bootFailure ? `capture present; bootFailure=${bootFailure}` : '',
                    capture: { processMs: elapsed(), wallMs: Date.now() - wallStarted, startedAtMs: wallStarted,
                        completed: timedOut && !failed && !stoppedOnIdentity, frames,
                        failure: failure ?? (failed ? 'earlyExit' : stoppedOnIdentity ? 'interrupted' : null),
                        firstSampleMs, lastSampleMs,
                        dramSpanMs: firstSampleMs === null ? null : lastSampleMs - firstSampleMs }
                };
                this.results.push(report);
                resolve(report);
            });
            if (parent) {
                for (const event of parentEvents) parent.on(event, onParentLost);
                parent.resume();
            }
        });
    }

    /**
     * Verify peripheral initialization in logs
     */
    verifyPeripherals(port, serialOutput = '') {
        return new Promise((resolve) => {
            const portName = this.normalizePort(port);
            console.log(`  🔧 Verifying peripheral initialization on ${portName}...`);
            const content = serialOutput || '';
            
            const peripheralChecks = [
                { name: 'DHT11', pattern: /DHT11|Sensor.*initialized|Temperature/, enabled: true },
                { name: 'OLED/LCD', pattern: /LCD.*init|OLED.*display|U8g2/, enabled: true },
                { name: 'LED', pattern: /LED.*pin|GPIO.*led/i, enabled: true },
                { name: 'MQTT', pattern: /MQTT.*connected|PubSubClient/i, enabled: true }
            ];
            
            const results = {
                peripherals: [],
                warnings: []
            };
            
            peripheralChecks.forEach(check => {
                if (check.pattern.test(content)) {
                    results.peripherals.push({
                        name: check.name,
                        status: 'initialized',
                        confidence: 'high'
                    });
                } else if (check.enabled) {
                    results.warnings.push(`${check.name}: Not detected in boot log`);
                }
            });
            
            resolve(results);
        });
    }

    /**
     * Run comprehensive health check
     */
    async runFullCheck(ports = ['COM4', 'COM11', 'COM15', 'COM7', 'COM16']) {
        console.log('\n=== Device Health Check Suite ===\n');
        
        const startTime = Date.now();
        
        const selected = ports.map(port => this.normalizePort(port));
        if (this.watchParent && !(this.noMqtt && this.requireSta)) {
            throw new Error('--watch-parent requires --no-mqtt and --require-sta');
        }
        if (this.noMqtt && this.requireSta && selected.length !== 1) {
            throw new Error('A fixed STA requires exactly one serial port');
        }
        if (!selected.length || selected.some(port => !/^COM[1-9]\d*$/.test(port)) ||
            new Set(selected).size !== selected.length) throw new Error('Expected unique COM ports');
        for (const port of selected) {
            await this.checkSerialOutput(port).then(result => {
                const { serialOutput } = result;
                delete result.serialOutput;
                if (result.status !== 'error') {
                    const telemetry = result.telemetry;
                    if (telemetry && telemetry.dramFree.samples === 0) {
                        if (telemetry.psramFree.samples || telemetry.heap8?.samples || telemetry.bootHeap?.samples) {
                            // Other heap counters indicate activity but cannot establish DRAM headroom.
                            this.warnings.push(
                                `${result.port}: no internal DRAM heap telemetry found; ` +
                                `only other heap counters observed`
                            );
                        } else {
                            result.status = 'failed';
                            this.errors.push(`${result.port}: no DRAM heap telemetry found in capture`);
                        }
                    }
                    if (!this.noMqtt) return this.verifyPeripherals(port, serialOutput);
                }
                return null;
            });
        }
        
        const duration = ((Date.now() - startTime) / 1000).toFixed(2);
        
        console.log('\n' + '='.repeat(50));
        console.log(`Health Check Complete (${duration}s)`);
        console.log('=' .repeat(50));
        
        this.results.forEach(r => {
            if (r.port === undefined) return; // skip nested results
            
            const statusColor = r.status === 'success' ? '✅' : 
                               r.status === 'failed' ? '❌' : '⚠️';
            console.log(`\n${statusColor} ${r.port}: ${r.status.toUpperCase()}`);
            const telemetry = r.telemetry;
            if (telemetry && telemetry.dramFree.samples > 0) {
                const blockText = telemetry.largestBlock.samples > 0
                    ? `, largest block min/last=${telemetry.largestBlock.min}/${telemetry.largestBlock.last} B`
                    : '';
                const psramText = telemetry.psramFree.samples > 0
                    ? `, PSRAM min/last=${telemetry.psramFree.min}/${telemetry.psramFree.last} B`
                    : '';
                const networkText = telemetry.ip
                    ? `, network=${telemetry.networkMode || 'UNKNOWN'}, IP=${telemetry.ip}`
                    : '';
                console.log(`   DRAM heap min/last=${telemetry.dramFree.min}/${telemetry.dramFree.last} B${blockText}${psramText}${networkText}`);
            }
        });
        
        if (this.successes.length > 0) {
            console.log(`\n📊 Successful detections: ${this.successes.length}`);
            this.successes.forEach(s => console.log(`  → ${s}`));
        }
        
        if (this.errors.length > 0) {
            console.log(`\n❌ Errors: ${this.errors.length}`);
            this.errors.forEach(e => console.log(`  ERROR: ${e}`));
        }

        if (this.warnings.length > 0) {
            console.log(`\n⚠️ Warnings: ${this.warnings.length}`);
            this.warnings.forEach(w => console.log(`  WARN: ${w}`));
        }
        
        console.log('='.repeat(50) + '\n');
        
        return {
            success: this.errors.length === 0,
            results: this.results,
            warnings: this.warnings,
            duration: duration
        };
    }
}

// Main execution
if (require.main === module) {
    const checker = new DeviceHealthChecker();
    const args = process.argv.slice(2);
    const portArg = args.indexOf('--port');
    const portsArg = args.indexOf('--ports');
    const secondsArg = args.indexOf('--seconds');
    const jsonArg = args.indexOf('--json');
    checker.requireSta = args.includes('--require-sta');
    checker.noMqtt = args.includes('--no-mqtt');
    checker.watchParent = args.includes('--watch-parent');
    let ports = ['COM4', 'COM11', 'COM15', 'COM7', 'COM16'];
    if (portArg >= 0 && args[portArg + 1]) ports = [args[portArg + 1]];
    if (portsArg >= 0 && args[portsArg + 1]) ports = args[portsArg + 1].split(',').filter(Boolean);
    if (secondsArg >= 0 && args[secondsArg + 1]) {
        const seconds = Number(args[secondsArg + 1]);
        if (Number.isFinite(seconds) && seconds > 0) checker.serialTimeoutMs = Math.round(seconds * 1000);
    }
    if (args.includes('--help') || args.includes('-h')) {
        console.log('Usage: node scripts/test-device-health.js [--port COM4 | --ports COM4,COM11] [--seconds 20] [--require-sta] [--no-mqtt] [--watch-parent] [--json result.json]');
        process.exit(0);
    }
    if (checker.noMqtt && (portArg < 0 && portsArg < 0 || portArg >= 0 && portsArg >= 0 ||
        !args[Math.max(portArg, portsArg) + 1])) {
        console.error('--no-mqtt requires explicit --port or --ports');
        process.exit(1);
    }
    console.log('\n🛡️  Running device health validation...\n');

    checker.runFullCheck(ports).then(result => {
        if (jsonArg >= 0 && args[jsonArg + 1]) {
            const serialSafeResult = {
                ...result,
                results: result.results.map(({ serialOutput, ...entry }) => entry)
            };
            writeJsonReport(args[jsonArg + 1], serialSafeResult);
        }
        if (!result.success) {
            console.log('\n❌ HEALTH CHECK FAILED - Some devices have issues!\n');
            process.exit(1);
        }
        
        console.log('\n✅ All devices passed health check!\n');
        process.exit(0);
    }).catch(err => {
        console.error('\n❌ Health check error:', err);
        process.exit(1);
    });
}

module.exports = {
    DeviceHealthChecker,
    findBootFailurePatterns,
    writeJsonReport
};
