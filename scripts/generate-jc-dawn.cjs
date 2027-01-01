// Encode the original JT6 artwork for the dedicated 1024x600 JC board.
// Usage: node scripts/generate-jc-dawn.cjs [path/to/dawn.png]
'use strict';
const fs = require('node:fs');
const path = require('node:path');
const {inflateSync} = require('node:zlib');
const {createHash} = require('node:crypto');
const root = path.resolve(__dirname, '..');
const source = process.argv[2] || path.join(root, 'docs/examples/pending/jc1060p470c/dawn.png');
const image = fs.readFileSync(source);
const layout = JSON.parse(fs.readFileSync(path.join(root, 'docs/examples/pending/jc1060p470c/jt6-layout.json'), 'utf8'));
const photo = layout.pages.find(page => page.id === 'apps').photo;
const hash = data => createHash('sha256').update(data).digest('hex');
if (hash(image) !== 'a7ac3175881f981bd5aeba410e91ff64ffea1fc5025630c024c3f1f158815d19' ||
    hash(photo) !== '0f4f99e3fd3e09ca7d46bb7f9c430624496736b4890540f82444a0e2f14f9c50')
    throw Error('The approved source image and JT6 layout must match');

// The pinned PNG is non-interlaced 8-bit RGB. Reconstruct its filtered scanlines.
const width = image.readUInt32BE(16), height = image.readUInt32BE(20);
const stride = width * 3;
function rgb() {
    const chunks = [];
    for (let i = 8; i < image.length;) {
        const size = image.readUInt32BE(i);
        if (image.toString('ascii', i + 4, i + 8) === 'IDAT') chunks.push(image.subarray(i + 8, i + 8 + size));
        i += size + 12;
    }
    const raw = inflateSync(Buffer.concat(chunks), {maxOutputLength: (stride + 1) * height});
    const pixels = Buffer.alloc(stride * height);
    function paeth(a, b, c) {
        const da = Math.abs(b - c), db = Math.abs(a - c), dc = Math.abs(a + b - 2 * c);
        return da <= db && da <= dc ? a : db <= dc ? b : c;
    }
    for (let y = 0, i = 0, j = 0; y < height; ++y) {
        const filter = raw[i++];
        for (let x = 0; x < stride; ++x, ++j) {
            const a = x >= 3 ? pixels[j - 3] : 0, b = y ? pixels[j - stride] : 0;
            const c = x >= 3 && y ? pixels[j - stride - 3] : 0;
            pixels[j] = raw[i++] + (filter === 0 ? 0 : filter === 1 ? a : filter === 2 ? b :
                filter === 3 ? (a + b) >> 1 : paeth(a, b, c));
        }
    }
    return pixels;
}

// Reproduce ScreenPhoto::decode for exact comparison with the saved RGB565 preview.
function thumbnail() {
    const data = Buffer.from(photo, 'base64'), out = new Uint16Array(144 * 88);
    for (let i = 0; i < data.length; i += 8) {
        const a = data.readUInt16BE(i), b = data.readUInt16BE(i + 2);
        const base = Math.floor(i / 288) * 4 * 144 + (i / 8 % 36) * 4;
        for (let y = 0; y < 4; ++y) for (let x = 0; x < 4; ++x) {
            const k = (data[i + 4 + y] >> (x * 2)) & 3;
            const channel = (shift, mask) =>
                Math.floor((((a >> shift) & mask) * (3 - k) + ((b >> shift) & mask) * k) / 5);
            out[base + y * 144 + x] = channel(11, 31) << 11 | channel(5, 63) << 5 | channel(0, 31);
        }
    }
    return out;
}

// Match convertArt's centred cover crop. Integrate over each 1024x600 pixel
// footprint so a narrow silhouette can retain fractional coverage at the edge.
const W = 1024, H = 600;
function sample(pixels) {
    const out = Buffer.alloc(W * H * 3);
    const scale = Math.min(width / W, height / H);
    for (let y = 0; y < H; ++y) for (let x = 0; x < W; ++x) {
        const left = (width - W * scale) / 2 + x * scale, top = (height - H * scale) / 2 + y * scale;
        const values = [0, 0, 0];
        for (let j = Math.floor(top); j < top + scale; ++j) {
            const v = Math.min(j + 1, top + scale) - Math.max(j, top);
            for (let i = Math.floor(left); i < left + scale; ++i) {
                const weight = v * (Math.min(i + 1, left + scale) - Math.max(i, left));
                for (let c = 0; c < 3; ++c) values[c] += pixels[j * stride + i * 3 + c] * weight;
            }
        }
        for (let c = 0; c < 3; ++c) out[(y * W + x) * 3 + c] = Math.round(values[c] / (scale * scale));
    }
    return out;
}

function encode(pixels, tolerance) {
    const offsets = [0], spans = [];
    for (let y = 0; y < H; ++y) {
        let x = 0;
        while (x < W) {
            const start = x, min = [255,255,255], max = [0,0,0], sum = [0,0,0];
            for (; x < W; ++x) {
                const pos = (y * W + x) * 3;
                let fits = true;
                for (let c = 0; c < 3; ++c) {
                    min[c] = Math.min(min[c], pixels[pos + c]);
                    max[c] = Math.max(max[c], pixels[pos + c]);
                    if (max[c] - min[c] > tolerance) fits = false;
                }
                if (!fits) break;
                for (let c = 0; c < 3; ++c) sum[c] += pixels[pos + c];
            }
            // 10-bit inclusive end column and RGB565 with 2 fractional bits
            // per channel. Preserve the designer's 60% shade before quantising.
            const q = (c, n) => Math.round(sum[c] * n * 4 * 0.6 / (255 * (x - start)));
            spans.push(((x - 1) << 22 | q(0,31) << 15 | q(1,63) << 7 | q(2,31)) >>> 0);
        }
        offsets.push(spans.length);
    }
    return {offsets, spans};
}

function table(name, data, bits) {
    const lines = ['inline constexpr uint' + bits + '_t ' + name + '[] = {'];
    const perLine = bits === 16 ? 12 : 8;
    const fields = Array.from(data, value => '0x' + value.toString(16).padStart(bits / 4, '0'));
    for (let i = 0; i < fields.length; i += perLine)
        lines.push('    ' + fields.slice(i, i + perLine).join(', ') + ',');
    lines.push('};');
    return lines.join('\n');
}

const saved = thumbnail(), full = sample(rgb());
for (let tolerance = 1; tolerance <= 9; ++tolerance) {
    const {offsets, spans} = encode(full, tolerance);
    const bytes = saved.byteLength + offsets.length * 2 + spans.length * 4;
    if (bytes > 92 * 1024) continue;
    const text = ['// Generated by scripts/generate-jc-dawn.cjs from the original JT6 artwork.',
        '// 1024x600. Maximum source channel range per span: ' + tolerance + '.',
        table('kPreview', saved, 16), table('kRows', offsets, 16), table('kSpans', spans, 32), ''].join('\n');
    fs.writeFileSync(path.join(root, 'src/screen/JcDawnData.inc'), text);
    console.log(JSON.stringify({width, height, encodedWidth:W, encodedHeight:H, tolerance, bytes,
        spans:spans.length, dataSha256:hash(text)}));
    return;
}
throw Error('JC dawn asset budget exceeded');
