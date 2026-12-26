// Screenshots of the native UI through the same scenarios as capture_web.mjs, and how they differ from the web ones: for each, the number
// of pixels that differ at all and by more than a little, a picture of where (<name>.diff.png: the web shot dimmed; visible differences in green, ones of a few levels in blue),
// and with --boxes the elements whose layout differs.
//
//   node launcher/tools/compare_native.mjs <FalconLauncher.exe> <web-dir> <out-dir> [--boxes] [--no-capture] [name ...]
import { spawnSync } from 'node:child_process';
import { mkdirSync, readFileSync, writeFileSync, existsSync, rmSync } from 'node:fs';
import { join, resolve } from 'node:path';
import { deflateSync, inflateSync, crc32 } from 'node:zlib';
import { scenarios } from './scenarios.mjs';

const args = process.argv.slice(2);
const flags = new Set(args.filter((a) => a.startsWith('--')));
const [exe, webDir, outDir, ...only] = args.filter((a) => !a.startsWith('--'));
if (!exe || !webDir || !outDir) throw new Error('usage: compare_native.mjs <exe> <web-dir> <out-dir> [--boxes] [--no-capture] [name ...]');
const out = resolve(outDir);
const home = join(resolve(webDir), 'home');  // the same data folder: its path is drawn on the pages
mkdirSync(out, { recursive: true });

function readPng(file) {
  const data = readFileSync(file);
  let at = 8, width = 0, height = 0, channels = 0;
  const parts = [];
  while (at < data.length) {
    const length = data.readUInt32BE(at);
    const type = data.toString('latin1', at + 4, at + 8);
    const body = data.subarray(at + 8, at + 8 + length);
    if (type === 'IHDR') {
      width = body.readUInt32BE(0);
      height = body.readUInt32BE(4);
      channels = body[9] === 6 ? 4 : 3;
    } else if (type === 'IDAT') parts.push(body);
    at += 12 + length;
  }
  const raw = inflateSync(Buffer.concat(parts));
  const stride = width * channels;
  const rows = Buffer.alloc(stride * height);
  for (let y = 0; y < height; y++) {
    const filter = raw[y * (stride + 1)];
    for (let x = 0; x < stride; x++) {
      const value = raw[y * (stride + 1) + 1 + x];
      const a = x >= channels ? rows[y * stride + x - channels] : 0;
      const b = y ? rows[(y - 1) * stride + x] : 0;
      const c = y && x >= channels ? rows[(y - 1) * stride + x - channels] : 0;
      let predicted = 0;
      if (filter === 1) predicted = a;
      else if (filter === 2) predicted = b;
      else if (filter === 3) predicted = (a + b) >> 1;
      else if (filter === 4) {
        const p = a + b - c, pa = Math.abs(p - a), pb = Math.abs(p - b), pc = Math.abs(p - c);
        predicted = pa <= pb && pa <= pc ? a : pb <= pc ? b : c;
      }
      rows[y * stride + x] = (value + predicted) & 255;
    }
  }
  return { width, height, channels, rows };
}

function writePng(file, width, height, rgb) {
  const chunk = (type, body) => {
    const head = Buffer.alloc(8);
    head.writeUInt32BE(body.length);
    head.write(type, 4, 'latin1');
    const tail = Buffer.alloc(4);
    tail.writeUInt32BE(crc32(Buffer.concat([head.subarray(4), body])));
    return Buffer.concat([head, body, tail]);
  };
  const header = Buffer.alloc(13);
  header.writeUInt32BE(width);
  header.writeUInt32BE(height, 4);
  header[8] = 8;
  header[9] = 2;
  const raw = Buffer.alloc((width * 3 + 1) * height);
  for (let y = 0; y < height; y++) rgb.copy(raw, y * (width * 3 + 1) + 1, y * width * 3, (y + 1) * width * 3);
  writeFileSync(file, Buffer.concat([Buffer.from([137, 80, 78, 71, 13, 10, 26, 10]), chunk('IHDR', header), chunk('IDAT', deflateSync(raw)), chunk('IEND', Buffer.alloc(0))]));
}

function capture(scenario) {
  const actions = (scenario.actions ?? []).filter((a) => a.click || a.hover || a.scroll !== undefined || a.type || a.wait);
  const script = join(out, `${scenario.name}.actions`);
  writeFileSync(script, JSON.stringify(actions));
  const list = ['--mock', scenario.mock, '--screenshot', join(out, `${scenario.name}.png`), '--wait', '1200', '--ui-script', script];
  if (scenario.page) list.push('--page', scenario.page);
  for (const kind of ['png', 'json']) rmSync(join(out, `${scenario.name}.${kind}`), { force: true });
  spawnSync(resolve(exe), list, { env: { ...process.env, FALCON_LAUNCHER_HOME: home }, stdio: 'ignore', windowsHide: true, timeout: 40000 });
}

function compare(name) {
  const web = readPng(join(resolve(webDir), `${name}.png`));
  const native = readPng(join(out, `${name}.png`));
  if (web.width !== native.width || web.height !== native.height) return console.log(`${name}: sizes differ`);
  const picture = Buffer.alloc(web.width * web.height * 3);
  let any = 0, much = 0;
  for (let i = 0; i < web.width * web.height; i++) {
    let d = 0;
    for (let c = 0; c < 3; c++) d = Math.max(d, Math.abs(web.rows[i * web.channels + c] - native.rows[i * native.channels + c]));
    if (d > 0) any++;
    if (d > 16) much++;
    for (let c = 0; c < 3; c++) picture[i * 3 + c] = d > 16 ? [0, 255, 0][c] : d > 4 ? [60, 90, 255][c] : web.rows[i * web.channels + c] * 0.6;
  }
  writePng(join(out, `${name}.diff.png`), web.width, web.height, picture);
  console.log(`${name}: ${any} pixels differ, ${much} by more than 16`);
  if (flags.has('--boxes')) boxes(name);
}

function boxes(name) {
  const load = (file) => JSON.parse(readFileSync(file)).filter((b) => !/^(body|div$|path|circle|rect|polygon|svg)/.test(b.el) || b.text);
  const web = load(join(resolve(webDir), `${name}.json`));
  const native = load(join(out, `${name}.json`));
  const used = new Map();
  let shown = 0;
  for (const w of web) {
    const n = used.get(w.el) ?? 0;
    used.set(w.el, n + 1);
    const m = native.filter((b) => b.el === w.el)[n];
    if (!m) {
      if (shown++ < 12) console.log(`   missing ${w.el} #${n} ${w.rect}`);
      continue;
    }
    if (w.rect.some((v, i) => Math.abs(v - m.rect[i]) > 0.6) && shown++ < 12) console.log(`   ${w.el} #${n}: web ${w.rect.join(' ')}  native ${m.rect.join(' ')}`);
  }
}

for (const scenario of scenarios) {
  if (only.length && !only.includes(scenario.name)) continue;
  if (!flags.has('--no-capture')) capture(scenario);
  if (!existsSync(join(out, `${scenario.name}.png`))) console.log(`${scenario.name}: no screenshot`);
  else if (!existsSync(join(out, `${scenario.name}.json`))) console.log(`${scenario.name}: NOT the native UI (it fell back to the web page)`);
  else compare(scenario.name);
}
