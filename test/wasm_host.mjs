// wasm_host.mjs - acuens_image.wasm in a real WebAssembly engine (Node's V8), the way a page uses
// it: no import object, files copied into memory from aimg_wasm_alloc, answers read back. The files
// of test/vectors decode to the reference's pixels; every format is written and read again;
// resizing, stripping, hashing; then sizes at the edge of 32 bits and memory that must not grow.
//
//   node test/wasm_host.mjs build/acuens_image.wasm test/vectors
import { readFileSync } from "node:fs";
import zlib from "node:zlib";

const [, , file, vectors] = process.argv;
const module = await WebAssembly.compile(readFileSync(file));
const fails = [];
let checks = 0;
const check = (ok, what) => { checks++; if (!ok) { fails.push(what); if (fails.length < 30) console.log("FAIL " + what); } };
check(WebAssembly.Module.imports(module).length === 0, "the module imports nothing");
const { exports: e } = await WebAssembly.instantiate(module, {});
const mem = () => new Uint8Array(e.memory.buffer), view = () => new DataView(e.memory.buffer);
const ARG = -2, NOMEM = -3, CORRUPT = -4, LIMIT = -5, UNSUPPORTED = -6;
const JPEG = 1, PNG = 2, WEBP = 3, QOI = 4, BMP = 5, ICO = 6, PPM = 7, PGM = 8, PAM = 9, RGB = 3, RGBA = 4;
const LOSSLESS = 1, PROGRESSIVE = 2;

// ---- small helpers a page would have
const put = (b) => { const p = e.aimg_wasm_alloc(b.length || 1); if (!p) throw new Error("no memory"); mem().set(b, p); return p; };
const answer = (at) => {
  if (!at) return e.aimg_wasm_err();
  const v = view(), [p, n, w, h, pixfmt, flags] = [0, 4, 8, 12, 16, 20].map((i) => v.getUint32(at + i, true));
  const data = mem().slice(p, p + n);
  e.aimg_wasm_free(p);
  return { data, w, h, pixfmt, flags };
};
const using = (b, f) => { const p = put(b), r = f(p, b.length); e.aimg_wasm_free(p); return r; };
const decode = (b, flags = 0, pixfmt = 0) => using(b, (p, n) => answer(e.aimg_wasm_decode(p, n, flags, pixfmt)));
const encode = (a, format, quality = 0, flags = 0, colors = 0) =>
  using(a.data, (p) => { const r = answer(e.aimg_wasm_encode(p, a.w, a.h, a.pixfmt, format, quality, flags, colors)); return r.data ?? r; });
const resize = (a, w, h, mode = 0, filter = 0, flags = 0) => using(a.data, (p) => answer(e.aimg_wasm_resize(p, a.w, a.h, a.pixfmt, w, h, mode, filter, flags)));
const strip = (b, flags = 0) => using(b, (p, n) => { const r = answer(e.aimg_wasm_strip(p, n, flags)); return r.data ?? r; });
const hash = (b) => using(b, (p, n) => {
  const at = e.aimg_wasm_hash(p, n);
  if (!at) return e.aimg_wasm_err();
  const v = view();
  return { phash: v.getBigUint64(at, true), dhash: v.getBigUint64(at + 8, true), blake3: Buffer.from(mem().slice(at + 16, at + 48)).toString("hex") };
});
const INFO = ["format", "width", "height", "channels", "bit_depth", "colorspace", "has_alpha", "progressive", "animated", "frame_count", "orientation",
  "dpi_x", "dpi_y", "has_exif", "has_gps", "has_icc", "has_xmp", "has_text", "icc_offset", "icc_size", "icc_parts"];
const inspect = (b) => using(b, (p, n) => {
  const at = e.aimg_wasm_inspect(p, n);
  if (!at) return e.aimg_wasm_err();
  const text = (i, k) => { const s = mem().slice(at + i, at + i + k); return Buffer.from(s.slice(0, s.indexOf(0))).toString(); };
  const r = Object.fromEntries(INFO.map((k, i) => [k, view().getUint32(at + 4 * i, true)]));
  return { ...r, camera_make: text(84, 64), camera_model: text(148, 64), datetime: text(212, 32) };
});
const distance = (a, b) => { let x = a ^ b, n = 0; for (; x; x &= x - 1n) n++; return n; };
const same = (a, b) => a.length === b.length && Buffer.compare(Buffer.from(a), Buffer.from(b)) === 0;
let table;
const crc = zlib.crc32 ?? ((b) => {
  table ??= Uint32Array.from({ length: 256 }, (_, i) => { for (let k = 0; k < 8; k++) i = i & 1 ? (i >>> 1) ^ 0xedb88320 : i >>> 1; return i; });
  let c = 0xffffffff;
  for (const x of b) c = table[(c ^ x) & 255] ^ (c >>> 8);
  return ~c >>> 0;
});

// ---- the self-test, in WebAssembly
const rep = e.aimg_wasm_alloc(2000), passed = e.aimg_selftest(rep, 2000);
const report = Buffer.from(mem().slice(rep, mem().indexOf(0, rep))).toString();
check(passed === 0 && report.includes("jpeg: ok") && !report.includes("BAD"), "aimg_selftest:\n" + report);
e.aimg_wasm_free(rep);

// ---- files of the reference encoders
let count = 0;
for (const line of readFileSync(vectors + "/index.txt", "utf8").split("\n")) {
  if (!line || line.startsWith("#")) continue;
  const [name, w, h, ch, want] = line.split(" "), b = readFileSync(vectors + "/" + name), a = decode(b);
  check(a.w === +w && a.h === +h && a.data.length === w * h * ch && crc(a.data) === parseInt(want, 16), `${name}: other pixels than the reference (${a.w ?? a})`);
  const i = inspect(b);
  check(i.width === +w && i.height === +h && i.orientation === 1, `${name}: inspect says ${i.width} x ${i.height}`);
  if (i.format <= WEBP) check(same(decode(strip(b)).data, a.data), `${name}: other pixels after strip`);
  count++;
}
check(count >= 140, `${count} vectors`);

// ---- writing and reading every format
const make = (w, h, pixfmt) => {
  const per = pixfmt === RGBA ? 4 : 3, data = new Uint8Array(w * h * per);
  for (let y = 0, i = 0; y < h; y++)
    for (let x = 0; x < w; x++, i += per) {
      const n = (Math.imul(x * 73 + y * 151, 2654435761) >>> 28) - 8, r = Math.hypot(x - w / 3, y - h / 2);
      data[i] = Math.min(255, 128 + 100 * Math.sin(x / 19) + n), data[i + 1] = Math.min(255, 120 + 90 * Math.cos(y / 23) + n), data[i + 2] = r < h / 3 ? 220 : 60 + ((x + y) >> 2) % 90;
      if (per === 4) data[i + 3] = Math.max(0, Math.min(255, (h / 2 - r) * 20));
    }
  return { data, w, h, pixfmt };
};
const psnr = (a, b) => { let s = 0; for (let i = 0; i < a.length; i++) s += (a[i] - b[i]) ** 2; return 10 * Math.log10(65025 * a.length / s); };
const photo = make(320, 200, RGB), icon = make(120, 90, RGBA);
for (const [name, a] of [["photo", photo], ["icon", icon]]) {
  for (const [format, flags] of [[PNG, 0], [PNG, 256 * 10], [WEBP, LOSSLESS], [QOI, 0], [BMP, 0], [PAM, 0]].concat(name === "photo" ? [[PPM, 0]] : [])) {
    const f = encode(a, format, 0, flags), b = decode(f);
    check(b.pixfmt === a.pixfmt && same(a.data, b.data), `${name} through format ${format}, flags ${flags}`);
    check(e.aimg_wasm_err() === 0 && inspect(f).format === format, `${name}: format ${format}`);
  }
  for (const [q, flags] of [[85, 0], [85, PROGRESSIVE], [85, 16 * 2]]) {
    const b = decode(encode(a, JPEG, q, flags));
    check(b.w === a.w && (name === "icon" || psnr(a.data, b.data) > 34), `${name} through JPEG, flags ${flags}: ${psnr(a.data, b.data).toFixed(1)} dB`);
  }
  const b = decode(encode(a, WEBP, 90));
  check(b.w === a.w && b.pixfmt === a.pixfmt && (name === "icon" || psnr(a.data, b.data) > 34), `${name} through lossy WebP`);
  if (name === "icon") check(a.data.every((v, i) => i % 4 !== 3 || v === b.data[i]), "alpha through lossy WebP");
}
if (zlib.inflateSync) { // our PNG by Node's zlib: one filter byte and the pixels in each row
  const f = encode(photo, PNG), at = Buffer.from(f).indexOf("IDAT"), n = new DataView(f.buffer).getUint32(at - 4);
  check(zlib.inflateSync(f.slice(at + 4, at + 4 + n)).length === 200 * (1 + 320 * 3), "the IDAT by Node's zlib");
}
check(encode(photo, PNG, 0, 0, 256).length < encode(photo, PNG).length * 0.8, "256 colors");
check(inspect(encode(icon, ICO)).format === ICO && encode(photo, PGM).length === 15 + 320 * 200, "ICO, PGM");

// ---- resize, metadata, hashes
const small = resize(photo, 160, 0);
check(small.w === 160 && small.h === 100 && small.data.length === 48000, "resize by width");
check(resize(photo, 50, 50, 1).h === 31 && resize(photo, 50, 50, 2).h === 50, "resize into and over a square");
const half = resize(icon, 60, 45);
check(half.data.every((v, i) => i % 4 !== 0 || half.data[i + 3] < 40 || v > 20), "no dark seam");
const jpeg = encode(photo, JPEG);
const exif = Buffer.from("\xff\xe1\0\x4aExif\0\0II*\0\x08\0\0\0\x02\0\x0f\x01\x02\0\x05\0\0\0\x26\0\0\0\x25\x88\x04\0\x01\0\0\0\x2c\0\0\0\0\0\0\0Acme\0\0\x01\0\x01\0\x02\0\x02\0\0\0N\0\0\0\0\0\0\0\0\0\0\0", "latin1");
const tagged = Buffer.concat([jpeg.slice(0, 2), exif, jpeg.slice(2)]), seen = inspect(tagged), bare = strip(tagged);
check(seen.has_exif && seen.has_gps && seen.camera_make === "Acme", "EXIF and GPS are seen: " + JSON.stringify(seen));
check(!inspect(bare).has_exif && !inspect(bare).has_gps && !Buffer.from(bare).includes("Acme") && same(decode(bare).data, decode(tagged).data), "strip: no EXIF, the same pixels");
const u32 = (v) => { const b = Buffer.alloc(4); b.writeUInt32LE(v); return b; }, chunk = (tag, b) => Buffer.concat([Buffer.from(tag), u32(b.length), b, Buffer.alloc(b.length & 1)]);
const webp = (...parts) => { const b = Buffer.concat(parts); return Buffer.concat([Buffer.from("RIFF"), u32(b.length + 4), Buffer.from("WEBP"), b]); };
{ // two frames, and 30,000 levels of frames in the second: far more than the stack has room for
  const box = Buffer.from("\0\0\0\0\0\0\x0f\0\0\x0f\0\0\x46\0\0\0", "latin1"), dot = Buffer.from(encode(make(16, 16, RGB), WEBP, 0, LOSSLESS)).subarray(12);
  const head = [chunk("VP8X", Buffer.from("\x02\0\0\0\x0f\0\0\x0f\0\0", "latin1")), chunk("ANIM", Buffer.alloc(6)), chunk("ANMF", Buffer.concat([box, dot]))];
  const levels = Array.from({ length: 30000 }, (_, i) => Buffer.concat([Buffer.from("ANMF"), u32(24 * (29999 - i) + 16), box]));
  const deep = webp(...head, chunk("ANMF", Buffer.concat([box, dot, ...levels])));
  check(deep.length > 720000 && inspect(deep).frame_count === 2 && same(strip(deep), webp(...head, head[2])), "strip: 30,000 levels of frames");
  check(same(strip(webp(...head, head[2])), webp(...head, head[2])), "strip: two frames stay");
}
const h1 = hash(jpeg), h2 = hash(encode(small, WEBP, 60)), h3 = hash(encode(icon, PNG));
check(distance(h1.phash, h2.phash) <= 6 && distance(h1.dhash, h2.dhash) <= 6 && distance(h1.phash, h3.phash) >= 20, "perceptual hashes");
check(/^[0-9a-f]{64}$/.test(h1.blake3) && h1.blake3 !== h2.blake3, "BLAKE3");

// ---- what is not a picture, and sizes at the edge of 32 bits
check(decode(Buffer.from("GIF89a..........")) === UNSUPPORTED && decode(jpeg.slice(0, 40)) === CORRUPT && strip(encode(photo, BMP)) === UNSUPPORTED, "errors");
const bomb = Buffer.from("qoif\xff\xff\xff\xff\xff\xff\xff\xff\x04\0\0\0\0\0\0\0\0\x01", "latin1");
check([LIMIT, CORRUPT].includes(decode(bomb)), "a QOI of 2^64 pixels");
bomb.writeUInt32BE(65535, 4), bomb.writeUInt32BE(65535, 8);
check(decode(bomb) === LIMIT && e.memory.buffer.byteLength < 64 << 20, "65535 x 65535");
const canary = put(new Uint8Array(4096).fill(0x5a)), before = e.memory.buffer.byteLength;
for (const n of [0xfffffff0, 0xffffffff, 0xffffffe0, 0xffff0000, 0x80000000, 0x7fffffff, 0x7ffe0001]) {
  check(e.aimg_wasm_alloc(n) === 0 && e.aimg_wasm_err() === NOMEM, `aimg_wasm_alloc(0x${n.toString(16)})`);
  check(e.aimg_alloc(n) === 0, `aimg_alloc(0x${n.toString(16)})`);
}
check(e.aimg_wasm_alloc(0) === 0, "aimg_wasm_alloc(0)");
check(e.memory.buffer.byteLength === before && mem().slice(canary, canary + 4096).every((v) => v === 0x5a), "a refused size changes nothing");
const next = put(new Uint8Array(4096));
check(mem().slice(canary, canary + 4096).every((v) => v === 0x5a), "the next block is another one");
for (const [w, h] of [[0x10000, 0x10000], [0xffffffff, 0xffffffff], [0x40000001, 4], [0, 5], [0x80000000, 2], [0x80000000, 0x80000000], [0x40000000, 0x40000000]]) {
  check(e.aimg_wasm_encode(canary, w, h, RGBA, PNG, 0, 0, 0) === 0 && e.aimg_wasm_err() < 0, `encode ${w} x ${h}`);
  check(e.aimg_wasm_resize(canary, w, h, RGBA, 10, 10, 0, 0, 0) === 0, `resize from ${w} x ${h}`);
  check(e.aimg_wasm_resize(canary, 32, 32, RGBA, w, h, 0, 0, 0) === 0 || w === 0, `resize to ${w} x ${h}`);
}
check(e.aimg_wasm_decode(0, 100, 0, 0) === 0 && e.aimg_wasm_err() === ARG, "no address");
e.aimg_wasm_free(next), e.aimg_wasm_free(canary), e.aimg_wasm_free(0);

// ---- the same work again and again needs no more memory; reset gives it all back
const round = () => { decode(encode(photo, WEBP, 80)), decode(encode(icon, PNG, 0, 0, 64)), hash(jpeg), strip(tagged), resize(photo, 99, 77), decode(jpeg.slice(0, 500)), decode(encode(photo, JPEG, 70, PROGRESSIVE)); };
round();
const level = e.memory.buffer.byteLength;
for (let i = 0; i < 25; i++) round();
check(e.memory.buffer.byteLength === level, `memory grows: ${level} to ${e.memory.buffer.byteLength} bytes`);
const first = (e.aimg_wasm_reset(), e.aimg_wasm_alloc(1000));
for (let i = 0; i < 100; i++) e.aimg_wasm_alloc(100000);
e.aimg_wasm_reset();
check(e.aimg_wasm_alloc(1000) === first, "after a reset memory starts at the front again");
e.aimg_wasm_reset();
round();
check(same(decode(encode(photo, PNG)).data, photo.data), "work after a reset");

// ---- speed, for the record
const big = make(1024, 1024, RGB);
const speed = (f) => { let best = 1e9; for (let i = 0; i < 3; i++) { const t = performance.now(); f(); best = Math.min(best, performance.now() - t); } return (1048.576 / best).toFixed(0); };
const bj = encode(big, JPEG), bp = encode(big, PNG), bw = encode(big, WEBP, 0, LOSSLESS);
console.log(`wasm_host: Node ${process.versions.node}: MP/s with copies: JPEG decode ${speed(() => decode(bj))}, encode ${speed(() => encode(big, JPEG))}; PNG decode ${speed(() => decode(bp))}; ` +
  `WebP lossless decode ${speed(() => decode(bw))}; resize to half ${speed(() => resize(big, 512, 512))}; memory ${(e.memory.buffer.byteLength / 1048576).toFixed(0)} MiB`);
console.log(`wasm_host: ${checks} checks, ${fails.length} failures (${count} files with the reference's pixels, all formats both ways, resize, strip, hashes, sizes at the edge of 32 bits)`);
process.exit(fails.length ? 1 : 0);
