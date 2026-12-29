'use strict';

const zlib = require('zlib');
const { gzipAsync, deflateAsync } = require('@gfx/zopfli');

// Build-host work only. Both encoders emit ordinary gzip; the ESP32 still
// streams .gz files and the browser receives exactly the same decoded bytes.
// A longer search can pick different block boundaries. Retain the original
// candidate too, since the later search is not necessarily smaller.
const ZOPFLI_ITERATIONS = [15, 60];

// Keep the generated version literal in a single gzip member. Z_SYNC_FLUSH
// ends with a byte-aligned, non-final empty stored block. Use that block for
// the real stamp, leaving both compressed parts independent of its value.
async function gzipVersioned(raw, file, cacheVersion) {
    if (typeof cacheVersion !== 'string' || !/^v\d{8}-\d{4}-[a-f0-9]{8}$/.test(cacheVersion)) {
        throw new Error('Invalid Web cache version');
    }
    const stamp = Buffer.from(file === 'sw.js' ? cacheVersion : cacheVersion.slice(1));
    const start = raw.indexOf(stamp);
    if (start < 0 || raw.lastIndexOf(stamp) !== start) {
        throw new Error('Missing or ambiguous Web version in ' + file);
    }

    const head = zlib.deflateRawSync(raw.subarray(0, start), {
        level: 9, finishFlush: zlib.constants.Z_SYNC_FLUSH
    });
    if (head.length < 5 || head.readUInt32LE(head.length - 4) !== 0xffff0000) {
        throw new Error('Unexpected Web gzip flush boundary');
    }
    head.writeUInt16LE(stamp.length, head.length - 4);
    head.writeUInt16LE(stamp.length ^ 0xffff, head.length - 2);

    const end = start + stamp.length;
    const tail = raw.subarray(end);
    // Reuse static history where possible. A NUL never matches text, so no
    // back-reference can read stamp bytes. This dictionary is encoder-only.
    const dictionary = Buffer.from(raw.subarray(0, end));
    dictionary.fill(0, start);
    let body = zlib.deflateRawSync(tail, {level: 9, dictionary: tail.includes(0) ? undefined : dictionary});
    for (const numiterations of ZOPFLI_ITERATIONS) {
        const candidate = Buffer.from(await deflateAsync(tail, {numiterations}));
        if (!zlib.inflateRawSync(candidate).equals(tail)) throw new Error('Web deflate round-trip verification failed');
        if (candidate.length < body.length) body = candidate;
    }

    // Node supplies the ordinary ten-byte header and the CRC32/ISIZE for
    // the entire original. Never compare sizes against a version-dependent stream.
    const frame = zlib.gzipSync(raw, {level: 9});
    if (frame[3] !== 0) throw new Error('Unexpected Web gzip header');
    const result = Buffer.concat([frame.subarray(0, 10), head, stamp, body, frame.subarray(-8)]);
    if (!zlib.gunzipSync(result).equals(raw)) throw new Error('Web gzip round-trip verification failed');
    return result;
}

async function gzipWebAsset(input, file, cacheVersion) {
    const raw = Buffer.isBuffer(input) ? input : Buffer.from(input);
    if ((file === 'index.html' || file === 'sw.js') && cacheVersion !== undefined) {
        return gzipVersioned(raw, file, cacheVersion);
    }
    let smallest = zlib.gzipSync(raw, { level: 9 });
    for (const numiterations of ZOPFLI_ITERATIONS) {
        const candidate = Buffer.from(await gzipAsync(raw, {numiterations}));
        // Check before publishing/deleting originals, even if zlib is smaller.
        if (!zlib.gunzipSync(candidate).equals(raw)) {
            throw new Error('Web gzip round-trip verification failed');
        }
        if (candidate.length < smallest.length) smallest = candidate;
    }
    return smallest;
}

module.exports = { gzipWebAsset };
