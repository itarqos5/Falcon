// Screenshots of the web (React) launcher, the reference the native UI is compared with. Each scenario starts the real launcher in its demo
// mode (no network, no account, its own empty data folder, a window that shows nothing), drives it through Chromium's debugging port and
// saves <name>.png and <name>.json (the box of every element and every line of text).
//
//   node launcher/tools/capture_web.mjs <FalconLauncher.exe> <out-dir> [name ...]
import { spawn } from 'node:child_process';
import { mkdirSync, writeFileSync } from 'node:fs';
import { join, resolve } from 'node:path';
import { scenarios } from './scenarios.mjs';

const [exe, outDir, ...only] = process.argv.slice(2);
if (!exe || !outDir) throw new Error('usage: capture_web.mjs <exe> <out-dir> [name ...]');
const out = resolve(outDir);
const home = join(out, 'home');
mkdirSync(home, { recursive: true });

const port = 9347;
const browserArguments =
  '--disable-features=CalculateNativeWinOcclusion,msSmartScreenProtection,Translate,msEdgeTranslate,AutofillServerCommunication,OptimizationHints,MediaRouter,msWebOOUI,msPdfOOUI,msEdgeShopping ' +
  `--disable-background-networking --disable-component-update --disable-sync --disable-default-apps --disable-extensions --no-first-run --renderer-process-limit=1 --in-process-gpu --remote-debugging-port=${port} ${process.env.CAPTURE_EXTRA ?? ""}`;

const sleep = (ms) => new Promise((done) => setTimeout(done, ms));

async function target() {
  for (let i = 0; i < 150; i++) {
    try {
      const list = await (await fetch(`http://127.0.0.1:${port}/json/list`)).json();
      const page = list.find((t) => t.type === 'page' && t.url.startsWith('https://falcon.launcher/'));
      if (page) return page.webSocketDebuggerUrl;
    } catch {}
    await sleep(100);
  }
  throw new Error('the launcher never showed its page');
}

function connect(url) {
  return new Promise((done, fail) => {
    const socket = new WebSocket(url);
    const waiting = new Map();
    let id = 0;
    const send = (method, params = {}) =>
      new Promise((ok, no) => {
        waiting.set(++id, { ok, no });
        socket.send(JSON.stringify({ id, method, params }));
      });
    socket.onmessage = (event) => {
      const message = JSON.parse(event.data);
      const w = waiting.get(message.id);
      if (!w) return;
      waiting.delete(message.id);
      if (message.error) w.no(new Error(message.error.message));
      else w.ok(message.result);
    };
    socket.onopen = () => done({ send, close: () => socket.close() });
    socket.onerror = () => fail(new Error('no debugging connection'));
  });
}

// Runs in the page: every element's box, and the box of every line of every text node.
const dumpLayout = `(() => {
  const boxes = [];
  const round = (v) => Math.round(v * 100) / 100;
  const rect = (r) => [round(r.x), round(r.y), round(r.width), round(r.height)];
  const walk = (el) => {
    const name = el.tagName.toLowerCase() + (typeof el.className === 'string' && el.className ? '.' + el.className.trim().replace(/\\s+/g, '.') : '');
    const box = { el: name, rect: rect(el.getBoundingClientRect()) };
    const lines = [];
    for (const node of el.childNodes) {
      if (node.nodeType !== 3 || !node.textContent.trim()) continue;
      const range = document.createRange();
      range.selectNodeContents(node);
      lines.push({ text: node.textContent, rects: [...range.getClientRects()].map(rect) });
    }
    if (lines.length) box.text = lines;
    boxes.push(box);
    if (el.tagName !== 'svg') for (const child of el.children) walk(child);
  };
  walk(document.body);
  return JSON.stringify(boxes);
})()`;

// Animations are held at their first frame: the native UI's screenshot mode does the same.
const freeze = `document.getAnimations().forEach((a) => { a.pause(); a.currentTime = 0; })`;

async function capture(scenario) {
  const args = ['--web-ui', '--mock', scenario.mock, '--screenshot', join(out, 'unused.png'), '--wait', '600000'];
  if (scenario.page) args.push('--page', scenario.page);
  const child = spawn(resolve(exe), args, {
    env: { ...process.env, FALCON_LAUNCHER_HOME: home, FALCON_LAUNCHER_BROWSER_ARGS: browserArguments },
    stdio: 'ignore',
    windowsHide: true,
  });
  try {
    const page = await connect(await target());
    const evaluate = async (expression) => (await page.send('Runtime.evaluate', { expression, returnByValue: true, awaitPromise: true })).result.value;
    await page.send('Page.enable');
    for (let i = 0; i < 100 && !(await evaluate(`!!document.querySelector('.app') && !document.querySelector('.boot')`)); i++) await sleep(50);
    await sleep(700);
    for (const action of scenario.actions ?? []) {
      const at = async (selector, index = 0) =>
        JSON.parse(await evaluate(`(() => { const r = document.querySelectorAll(${JSON.stringify(selector)})[${index}].getBoundingClientRect(); return JSON.stringify([r.x + r.width / 2, r.y + r.height / 2]); })()`));
      if (action.click || action.hover) {
        const [x, y] = await at(action.click ?? action.hover, action.index);
        await page.send('Input.dispatchMouseEvent', { type: 'mouseMoved', x, y });
        if (action.click) {
          await page.send('Input.dispatchMouseEvent', { type: 'mousePressed', x, y, button: 'left', clickCount: 1 });
          await page.send('Input.dispatchMouseEvent', { type: 'mouseReleased', x, y, button: 'left', clickCount: 1 });
        }
      } else if (action.scroll !== undefined) {
        await evaluate(`document.querySelector('.content').scrollTop = ${action.scroll}`);
      } else if (action.type) {
        await page.send('Input.insertText', { text: action.type });
      }
      await sleep(action.wait ?? 700);
    }
    await evaluate(freeze);
    await sleep(100);
    const shot = await page.send('Page.captureScreenshot', { format: 'png' });
    writeFileSync(join(out, `${scenario.name}.png`), Buffer.from(shot.data, 'base64'));
    writeFileSync(join(out, `${scenario.name}.json`), await evaluate(dumpLayout));
    page.close();
  } finally {
    child.kill();
    await sleep(600);  // (the debugging port is free once the browser process has gone)
  }
}

for (const scenario of scenarios) {
  if (only.length && !only.includes(scenario.name)) continue;
  await capture(scenario);
  console.log(scenario.name);
}
