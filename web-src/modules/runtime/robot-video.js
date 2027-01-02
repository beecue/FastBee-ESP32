(function () {
    'use strict';

    // Bound the compressed body AND decoded dimensions before invoking the decoder.
    function jpegSize(bytes) {
        const word = i => bytes[i] * 256 + bytes[i + 1];
        if (word(0) !== 0xffd8 || word(bytes.length - 2) !== 0xffd9) throw new Error();
        let i = 2;
        while (i + 9 < bytes.length && bytes[i++] === 255) {
            const marker = bytes[i++], length = word(i);
            if (length < 2 || i + length > bytes.length) break;
            if (marker === 0xc0 || marker === 0xc2) {
                const h = word(i + 3), w = word(i + 5);
                if (length >= 11 && w && h && w <= 1280 && h <= 960) return [w, h];
                break;
            }
            if (marker === 0xda) break;
            i += length;
        }
        throw new Error();
    }

    // A single stream with backpressure. Only accept explicitly sized JPEG
    // parts. Neither HTTP chunks nor JPEG magic delimit MIME boundaries.
    async function multipart(item, type, draw) {
        const match = /^multipart\/x-mixed-replace\s*;\s*boundary=("?)([a-z0-9_.-]{1,70})\1$/i.exec(type);
        if (!match) throw new Error();
        const delimiter = '--' + match[2];
        let chunk, pos = 0;
        async function refill() {
            const {done, value} = await item.reader.read();
            if (item.abort.signal.aborted || done || !value?.length || value.length > 524288) throw new Error();
            chunk = value;
            pos = 0;
        }
        async function line() {
            let text = '';
            while (text.length < 160) {
                if (!chunk || pos === chunk.length) await refill();
                const code = chunk[pos++];
                if (code === 13) {
                    if (pos === chunk.length) await refill();
                    if (chunk[pos++] !== 10) throw new Error();
                    return text;
                }
                if (code < 32 || code > 126) throw new Error();
                text += String.fromCharCode(code);
            }
            throw new Error();
        }
        if ((await line() || await line()) !== delimiter) throw new Error();
        let windowStart = performance.now(), frames = 0;
        for (;;) {
            if (performance.now() - windowStart >= 1000) {
                windowStart = performance.now();
                frames = 0;
            }
            if (++frames > 60) throw new Error();
            let jpeg = false, size = 0;
            for (let i = 0; ; ++i) {
                const header = await line();
                if (!header) break;
                if (i >= 6) throw new Error();
                if (!jpeg && /^content-type: *image\/jpeg *$/i.test(header)) jpeg = true;
                else if (!size && /^content-length: *[1-9]\d{0,5} *$/i.test(header)) size = Number(header.split(':')[1]);
                else if (!/^x-timestamp: *\d+(\.\d+)? *$/i.test(header)) throw new Error();
            }
            if (!jpeg || !size || size > item.buffer.length) throw new Error();
            for (let offset = 0; offset < size;) {
                if (pos === chunk.length) await refill();
                const n = Math.min(size - offset, chunk.length - pos);
                item.buffer.set(chunk.subarray(pos, pos + n), offset);
                pos += n;
                offset += n;
            }
            if (await line() !== '' || await line() !== delimiter) throw new Error();
            await draw(item, item.buffer.subarray(0, size));
        }
    }

    AppState.registerModule('robot-video', {robotJpegSize: jpegSize, readRobotMultipart: multipart});
})();
