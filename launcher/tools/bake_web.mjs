// Records the pixels the web view's graphics card draws for icons, rounded corners and the logo, for the native UI to use
// (launcher/src/ui/baked_data.hpp). The native UI names what it needs: run it with FALCON_BAKE_LOG=<list> (compare_native.mjs passes the
// environment on), then
//
//   node launcher/tools/bake_web.mjs <FalconLauncher.exe> <list> <work-dir>
//
// and rebuild. Keys already in the header are kept, so the list only has to name what is new.
import { spawn } from 'node:child_process';
import { mkdirSync, readFileSync, writeFileSync } from 'node:fs';
import { dirname, join, resolve } from 'node:path';
import { fileURLToPath } from 'node:url';
import { inflateSync } from 'node:zlib';

const [exe, listFile, work] = process.argv.slice(2);
if (!exe || !listFile || !work) throw new Error('usage: bake_web.mjs <exe> <list> <work-dir>');
const launcher = resolve(dirname(fileURLToPath(import.meta.url)), '..');
const header = join(launcher, 'src/ui/baked_data.hpp');
const read = (file) => readFileSync(join(launcher, file), 'utf8').replace(/\r\n/g, '\n');
mkdirSync(join(work, 'home'), { recursive: true });

const old = [...readFileSync(header, 'utf8').matchAll(/^\/\/ key: (.+)$/gm)].map((m) => m[1].trim()).filter((k) => !(k.startsWith('logo|') && k.split('|').length < 4));
const keys = [...new Set([...old, ...readFileSync(listFile, 'utf8').split('\n').map((k) => k.trim()).filter(Boolean)])].sort();

// ---- what each key looks like in the page
const names = { kCheck: 'Check', kCross: 'Cross', kMinus: 'Minus', kAlert: 'AlertCircle', kShield: 'ShieldAlert', kGear: 'Gear', kCopy: 'Copy', kExternal: 'External', kPlay: 'Play', kSpinner: 'Spinner', kFolder: 'Folder', kSignOut: 'SignOut', kDownload: 'Download', kLock: 'Lock', kRefresh: 'Refresh', kCpu: 'Cpu', kHome: 'HomeIcon', kTerminal: 'Terminal', kSearch: 'Search', kBox: 'Box', kSparkles: 'Sparkles' };
const views = read('src/ui/views.cpp');
const paths = new Map();  // the native path string -> the constant's name
for (const m of views.matchAll(/constexpr const char\* (k\w+) =((?:\s*"[^"]*")+);/g)) paths.set([...m[2].matchAll(/"([^"]*)"/g)].map((s) => s[1]).join(''), m[1]);
const icons = read('ui/src/icons.tsx');
const inner = (component) => {
  const at = icons.indexOf(`export const ${component} =`);
  if (at < 0) throw new Error(`no icon ${component}`);
  const svg = icons.slice(at, icons.indexOf('</svg>', at));
  return svg.slice(svg.indexOf('>', svg.indexOf('<svg')) + 1);
};
const logo = read('ui/src/logo.ts').match(/data:image\/png;base64,[A-Za-z0-9+/=]+/)[0];

const items = keys.map((key) => {
  const [kind, a, b, ...rest] = key.split('|');
  if (kind === 'icon') {
    const path = rest.join('|');
    const size = Number(a);
    const name = names[paths.get(path)];
    if (paths.get(path) === 'kChevron') {
      // The arrow a browser gives a <select>, cut out where the native UI puts its own (20 pixels, 87 and 9 into the select).
      return { key, width: size, height: size, channels: 1, cut: [87, 9], wide: true, html: '<select class="select" style="width:106px;height:38px;background:transparent;border-color:transparent;color:#fff"><option></option></select>' };
    }
    if (!name) throw new Error(`unknown icon path ${path}`);
    const style = b === '1' ? 'fill="currentColor" stroke="none"' : 'fill="none" stroke="currentColor" stroke-width="2" stroke-linecap="round" stroke-linejoin="round"';
    return { key, width: size, height: size, channels: 1, cut: [0, 0], html: `<svg width="${size}" height="${size}" viewBox="0 0 24 24" ${style} style="display:block;color:#fff">${inner(name)}</svg>` };
  }
  if (kind === 'corner') {
    const r = Number(a), border = Number(b);
    const n = Math.max(Math.ceil(r), Math.ceil(border));
    const side = 2 * n + 8;
    const paint = border > 0 ? `border:${border}px solid #fff` : 'background:#fff';
    return { key, width: n, height: n, channels: 1, cut: [0, 0], html: `<div style="box-sizing:border-box;width:${side}px;height:${side}px;border-radius:${r}px;${paint}"></div>` };
  }
  if (kind === 'dash') {
    const width = Math.ceil(Number(a)), height = Math.ceil(Number(b));
    return { key, width, height, channels: 1, cut: [0, 0], wide: true, html: `<div style="box-sizing:border-box;width:${a}px;height:${b}px;border:${rest[1]}px dashed #fff;border-radius:${rest[0]}px"></div>` };
  }
  if (kind === 'mark') {
    const size = Number(a);
    return { key, width: size, height: size, channels: 4, cut: [0, 0], html: `<div style="background:#${rest[0]};width:${size}px;height:${size}px"><svg width="${size}" height="${size}" viewBox="0 0 23 23" style="display:block">${inner('Microsoft')}</svg></div>` };
  }
  const width = Number(a), radius = Number(b);
  return { key, width, height: width, channels: 4, cut: [0, 0], html: `<div style="background:#${rest[0]}"><img src="${logo}" style="display:block;width:${width}px;height:${width}px;border-radius:${radius}px;object-fit:contain"></div>` };
});

// ---- the launcher's page, through Chromium's debugging port
const port = 9349;
const sleep = (ms) => new Promise((done) => setTimeout(done, ms));
function readPng(data) {
  let at = 8, width = 0, height = 0, channels = 0;
  const parts = [];
  while (at < data.length) {
    const length = data.readUInt32BE(at);
    const type = data.toString('latin1', at + 4, at + 8);
    const body = data.subarray(at + 8, at + 8 + length);
    if (type === 'IHDR') (width = body.readUInt32BE(0)), (height = body.readUInt32BE(4)), (channels = body[9] === 6 ? 4 : 3);
    else if (type === 'IDAT') parts.push(body);
    at += 12 + length;
  }
  const raw = inflateSync(Buffer.concat(parts));
  const stride = width * channels;
  const rows = Buffer.alloc(stride * height);
  for (let y = 0; y < height; y++) {
    const filter = raw[y * (stride + 1)];
    for (let x = 0; x < stride; x++) {
      const a = x >= channels ? rows[y * stride + x - channels] : 0;
      const b = y ? rows[(y - 1) * stride + x] : 0;
      const c = y && x >= channels ? rows[(y - 1) * stride + x - channels] : 0;
      let p = 0;
      if (filter === 1) p = a;
      else if (filter === 2) p = b;
      else if (filter === 3) p = (a + b) >> 1;
      else if (filter === 4) {
        const q = a + b - c, pa = Math.abs(q - a), pb = Math.abs(q - b), pc = Math.abs(q - c);
        p = pa <= pb && pa <= pc ? a : pb <= pc ? b : c;
      }
      rows[y * stride + x] = (raw[y * (stride + 1) + 1 + x] + p) & 255;
    }
  }
  return { at: (x, y) => [rows[(y * width + x) * channels], rows[(y * width + x) * channels + 1], rows[(y * width + x) * channels + 2]] };
}

const child = spawn(resolve(exe), ['--web-ui', '--mock', 'ready', '--screenshot', join(resolve(work), 'unused.png'), '--wait', '600000'], {
  env: { ...process.env, FALCON_LAUNCHER_HOME: join(resolve(work), 'home'), FALCON_LAUNCHER_BROWSER_ARGS: `--disable-features=CalculateNativeWinOcclusion --remote-debugging-port=${port}` },
  stdio: 'ignore',
  windowsHide: true,
});
const results = new Map();
try {
  let url;
  for (let i = 0; i < 150 && !url; i++) {
    await sleep(100);
    try {
      url = (await (await fetch(`http://127.0.0.1:${port}/json/list`)).json()).find((t) => t.type === 'page' && t.url.startsWith('https://falcon.launcher/'))?.webSocketDebuggerUrl;
    } catch {}
  }
  const socket = new WebSocket(url);
  await new Promise((done) => (socket.onopen = done));
  let id = 0;
  const waiting = new Map();
  socket.onmessage = (event) => {
    const message = JSON.parse(event.data);
    waiting.get(message.id)?.(message.result);
  };
  const send = (method, params = {}) => new Promise((done) => (waiting.set(++id, done), socket.send(JSON.stringify({ id, method, params }))));
  await sleep(1500);

  const cell = 100, columns = 9, perPage = columns * 6;
  const shoot = async (page, ground) => {
    let down = 10;  // (the wide things, one under the other on pages of their own)
    const placed = page.map((item, i) => {
      if (!item.wide) return { html: item.html, x: 10 + (i % columns) * cell, y: 10 + Math.floor(i / columns) * cell };
      down += item.height + 10;
      return { html: item.html, x: 10, y: down - item.height - 10 };
    });
    const done_ = await send('Runtime.evaluate', {
      expression: `document.body.innerHTML = ''; document.body.style.background = '${ground}';
        for (const it of ${JSON.stringify(placed)}) { const d = document.createElement('div'); d.style.cssText = 'position:absolute;left:' + it.x + 'px;top:' + it.y + 'px'; d.innerHTML = it.html.replaceAll(' style="', ' data-css="'); document.body.appendChild(d); for (const e of d.querySelectorAll('[data-css]')) e.style.cssText = e.dataset.css; }
        new Promise((done) => setTimeout(done, 400))`,
      awaitPromise: true,
    });
    if (done_.exceptionDetails) throw new Error(JSON.stringify(done_.exceptionDetails.exception));
    const shot = await send('Page.captureScreenshot', { format: 'png' });
    return { picture: readPng(Buffer.from(shot.data, 'base64')), placed };
  };

  const pages = [];
  const small = items.filter((item) => !item.wide), wide = items.filter((item) => item.wide);
  for (let start = 0; start < small.length; start += perPage) pages.push(small.slice(start, start + perPage));
  for (let start = 0; start < wide.length; start += 3) pages.push(wide.slice(start, start + 3));
  for (const page of pages) {
    const black = await shoot(page, '#000000');
    page.forEach((item, i) => {
      const { x, y } = black.placed[i];
      const out = Buffer.alloc(item.width * item.height * item.channels);
      for (let row = 0; row < item.height; row++) {
        for (let column = 0; column < item.width; column++) {
          const px = x + item.cut[0] + column, py = y + item.cut[1] + row;
          const [r, g, b] = black.picture.at(px, py);
          const at = (row * item.width + column) * item.channels;
          if (item.channels === 1) out[at] = g;
          else out.set([b, g, r, 255], at);  // (over its own background already)
        }
      }
      results.set(item.key, { ...item, pixels: out });
    });
  }
  socket.close();
} finally {
  child.kill();
}

let text = '#pragma once\n\n// Generated by launcher/tools/bake_web.mjs from the pixels the web view draws; do not edit.\n#include <cstdint>\n\nnamespace launcher::ui {\nstruct Baked {\n    const char* key;\n    int width, height, channels;  // 1: coverage; 4: premultiplied BGRA\n    const std::uint8_t* pixels;\n};\n';
let index = 0;
const table = [];
for (const key of keys) {
  const item = results.get(key);
  const lines = [];
  for (let i = 0; i < item.pixels.length; i += 40) lines.push('    ' + [...item.pixels.subarray(i, i + 40)].join(',') + ',');
  text += `// key: ${key}\ninline constexpr std::uint8_t kBaked${index}[] = {\n${lines.join('\n')}\n};\n`;
  table.push(`    {"${key}", ${item.width}, ${item.height}, ${item.channels}, kBaked${index}},`);
  index++;
}
text += `inline constexpr Baked kBaked[] = {\n${table.join('\n')}\n};\n}  // namespace launcher::ui\n`;
writeFileSync(header, text);
console.log(`${keys.length} recorded`);
