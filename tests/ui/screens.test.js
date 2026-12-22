// What a screen shows must be what the plug-in does (Playwright, against ui/preview.html; run like browser.test.js):
//   1. a rotary switch's printed positions (.pos): one is lit and it is the parameter's option, at the default and after a wheel notch; every option has a place on the dial;
//   2. a button that prints a number is not bound to another control that has the same number (EQ06's 100 % chip was "Low Hz 100", DY01's meter buttons were its Ratio);
//   3. the rack units' small windows follow the parameters: a flat EQ is a straight line, a boost shows at its frequency, off is off;
//   4. the windows that show the signal move with it, lamps follow it, and none of the design's example data is left standing;
//   5. LV12: a fader at 0 dB stands in the middle of its track, inside the window; a drag moves it 1:1.
//   NODE_PATH=$(npm root -g) [PW_CHROMIUM=/path/to/chrome] node tests/ui/screens.test.js            (CI: PW_CHANNEL=chrome)
const assert = require('assert');
const fs = require('fs'), http = require('http'), path = require('path');
const { chromium } = require('playwright');
const root = path.join(__dirname, '../../ui');
const types = { '.html': 'text/html', '.js': 'text/javascript', '.json': 'application/json', '.css': 'text/css', '.woff2': 'font/woff2' };
const server = http.createServer((req, res) => {
  const f = path.join(root, decodeURIComponent(req.url.split('?')[0]).replace(/\.\./g, ''));
  fs.readFile(f, (e, d) => { if (e) { res.writeHead(404); res.end(); } else { res.writeHead(200, { 'content-type': types[path.extname(f)] || 'application/octet-stream' }); res.end(d); } });
});
let browser, pg, base = '', checks = 0; const failed = [], errors = [];
const ok = (c, m) => { checks++; if (!c) failed.push(m); };           // every failure is listed, not only the first
const specs = JSON.parse(fs.readFileSync(path.join(root, 'specs.json'), 'utf8')).specs, skins = JSON.parse(fs.readFileSync(path.join(root, 'skins.json'), 'utf8'));
const idx = (code, name) => { const i = specs[code.toLowerCase()].findIndex(p => p.name === name); assert.ok(i >= 0, code + ' has no ' + name); return i; };
async function open(code) { await pg.goto(base + '/preview.html?p=' + code + '&sim=1'); await pg.waitForFunction(() => window.ready === true, null, { timeout: 15000 }); await pg.waitForTimeout(200); }
const set = async (code, o) => { for (const n in o) await pg.evaluate(([i, v]) => window.simSet(i, v), [idx(code, n), o[n]]); await pg.waitForTimeout(160); };
const R = 'document.getElementById("app").shadowRoot';
// the drawn line of the window (the thin stroke without a fill): its points, y up from the window's middle
const line = (n = 0) => pg.evaluate(([r, n]) => { const s = eval(r).querySelector('.win svg, .disp svg'), H = +(s.getAttribute('viewBox') || s.getAttribute('viewbox')).split(/\s+/)[3];
  const p = [...s.querySelectorAll('path')].filter(e => e.getAttribute('fill') === 'none' && +e.getAttribute('stroke-width') < 5 && !e.getAttribute('stroke-dasharray') && e.style.display !== 'none')[n];
  const m = (p.getAttribute('d').match(/-?\d+(\.\d+)?/g) || []).map(Number), o = []; for (let i = 0; i + 1 < m.length; i += 2) o.push([m[i], H / 2 - m[i + 1]]); return o; }, [R, n]);
const snap = () => pg.evaluate(r => { const s = eval(r).querySelector('.win svg, .disp svg'); return s.outerHTML; }, R);

(async () => {
  await new Promise(r => server.listen(0, '127.0.0.1', r)); base = 'http://127.0.0.1:' + server.address().port;
  const launch = process.env.PW_CHANNEL ? { channel: process.env.PW_CHANNEL } : { executablePath: process.env.PW_CHROMIUM || '/opt/pw-browsers/chromium' };
  browser = await chromium.launch({ ...launch, args: ['--no-sandbox'] }); pg = await browser.newPage({ viewport: { width: 1100, height: 850 } });
  pg.on('pageerror', e => errors.push(String(e)));
  const codes = Object.keys(skins).filter(c => c[0] !== '_' && specs[c.toLowerCase()]);

  // ---- 1. rotary switches
  let nPos = 0;
  for (const c of codes.filter(c => /class="pos"/.test(skins[c].html))) {
    await open(c); const sp = specs[c.toLowerCase()];
    const read = () => pg.evaluate(r => [...eval(r).querySelectorAll('.ctl')].filter(x => x.querySelector('.pos') && x.querySelector('[data-dial]')).map(x => ({ i: +x.dataset.p, t: [...x.querySelectorAll('.pos span')].map(s => s.textContent), a: [...x.querySelectorAll('.pos .a')].map(s => [...s.parentNode.children].indexOf(s)) })), R);
    const wheel = d => pg.evaluate(([r, d]) => eval(r).querySelectorAll('.ctl').forEach(x => { if (x.querySelector('.pos') && x.querySelector('[data-dial]')) x.querySelector('[data-dial]').dispatchEvent(new WheelEvent('wheel', { deltaY: d, bubbles: true, cancelable: true })); }), [R, d]);
    const judge = async when => { const v = await pg.evaluate(() => window.simValues());
      for (const q of await read()) { const p = sp[q.i]; if (!p || !p.steps || !p.steps.length) continue; nPos++;
        const k = p.steps.findIndex(s => Math.abs(s - v[q.i]) < 1e-6);
        if (c === 'VO02' && p.name === 'Key') { ok(q.a.length === 1 && q.t[q.a[0]] === p.labels[k], c + ' Key ' + when + ': lit ' + q.a.map(a => q.t[a]) + ', is ' + p.labels[k]); continue; }   // seven letters for twelve keys: the sharp is written into the lit letter
        ok(q.t.length === p.steps.length, c + ' ' + p.name + ': ' + q.t.length + ' positions printed, ' + p.steps.length + ' options');
        ok(q.a.length === 1 && q.a[0] === k, c + ' ' + p.name + ' ' + when + ': lit ' + JSON.stringify(q.a.map(a => q.t[a])) + ', is option ' + k); } return v; };
    const v0 = await judge('at the default'); const dirs = [1, -1]; const moved = new Set();
    for (const d of dirs) { await wheel(d); await pg.waitForTimeout(30); const v = await judge('after a wheel notch'); v.forEach((x, i) => { if (x !== v0[i]) moved.add(i); }); }
    for (const q of await read()) if (sp[q.i] && sp[q.i].steps && sp[q.i].steps.length) ok(moved.has(q.i), c + ' ' + sp[q.i].name + ': a wheel notch does not move the switch');
  }
  ok(nPos > 100, 'rotary switches were checked: ' + nPos);

  // ---- 2. buttons
  await open('EQ06'); await pg.evaluate(r => { const b = [...eval(r).querySelectorAll('button')].find(b => b.textContent.trim() === '100%'); if (b) b.click(); }, R);
  ok((await pg.evaluate(() => window.simValues()))[0] === specs.eq06[0].def, 'EQ06: the 100% chip does not write Low Hz'); ok(await pg.evaluate(() => window.zoomCalls.length) === 1, 'EQ06: the 100% chip asks for the next window size');
  await open('DY01');
  const dy = () => pg.evaluate(r => [...eval(r).querySelectorAll('.row')].filter(x => x.querySelector(':scope > .led') && x.querySelector(':scope > button')).map(x => ({ t: x.textContent.trim(), on: x.querySelector('button').classList.contains('on'), led: !x.querySelector('.led').classList.contains('off') })), R);
  const press = t => pg.evaluate(([r, t]) => [...eval(r).querySelectorAll('.row button')].find(b => b.textContent.trim() === t).click(), [R, t]);
  for (const [t, ratio, meter] of [['8', '8', 'GR'], ['+4', '8', '+4'], ['12', '12', '+4'], ['Off', '12', 'Off'], ['20', '20', 'Off'], ['GR', '20', 'GR']]) {
    await press(t); await pg.waitForTimeout(80); const s = await dy();
    ok(s.filter(x => x.on).map(x => x.t).join() === ratio + ',' + meter, 'DY01 after ' + t + ': lit ' + s.filter(x => x.on).map(x => x.t)); ok(s.every(x => x.on === x.led), 'DY01 after ' + t + ': the lamps are the buttons\'');
  }

  // ---- 3. the rack units' EQ curves: [product, a boost, where it should be highest (0 .. 1 of the width: 20 Hz - 20 kHz), what else must be reset]
  const xOf = f => Math.log(f / 20) / Math.log(1000);
  for (const [c, o, f] of [['EQ03', { Peak: 10 }, 2000], ['EQ04', { Mid: 18 }, 1600], ['EQ05', { 'HMF Gain': 15 }, 2000], ['EQ06', { 'Mid Gain': 12 }, 1500], ['CS01', { Mid: 18 }, 1600], ['CS03', { Mid: 12 }, 1500], ['VO07', { Presence: 6 }, 3000]]) {
    await open(c); if (c === 'VO07') await set(c, { HPF: 20 }); let p = await line();
    const mid = p.filter(q => q[0] > p[p.length - 1][0] * 0.25);   // (VO07's high-pass cannot be switched off: its corner is left of this)
    ok(p.length > 40 && mid.every(q => Math.abs(q[1]) < 0.6), c + ': every gain at 0 is a straight line on the centre: ' + Math.max(...mid.map(q => Math.abs(q[1]))));
    await set(c, o); p = await line(); const W = p[p.length - 1][0], top = p.reduce((a, b) => (b[1] > a[1] ? b : a)); ok(top[1] > 5 && Math.abs(top[0] / W - xOf(f)) < 0.03, c + ' ' + JSON.stringify(o) + ': the top is at ' + (top[0] / W).toFixed(3) + ', should be ' + xOf(f).toFixed(3) + ', height ' + top[1]);
  }
  await open('EQ09'); await set('EQ09', { Tilt: 6 }); { const p = await line(); ok(p[0][1] < -5 && p[p.length - 1][1] > 5, 'EQ09 Tilt +6: low down, high up: ' + p[0] + ' / ' + p[p.length - 1]); }
  await open('EQ04'); await set('EQ04', { HPF: 300 }); { const p = await line(); ok(p[0][1] < -15 && Math.abs(p[p.length - 1][1]) < 1, 'EQ04 HPF 300: the low end falls: ' + p[0]); }
  for (const c of ['EQ07', 'EQ08']) { await open(c); let p = await line(); ok(p.length > 40 && p.every(q => Math.abs(q[1]) < 0.6), c + ': every band is off: the curve is flat'); }

  // ---- 4. the windows follow what they show: every listed setting changes the drawing (with the simulated signal standing still, or the line itself)
  const calm = async (c, a, b) => { await open(c); await set(c, a); const x = JSON.stringify(await line()); await set(c, b); return x !== JSON.stringify(await line()); };
  for (const [c, a, b] of [['MD01', { Rate: 0.5 }, { Rate: 3 }], ['MD01', { Depth: 0 }, { Depth: 10 }], ['MD03', { Center: 400 }, { Center: 2000 }], ['MD07', { Rate: 2 }, { Rate: 8 }], ['VO04', { 'Pitch var': 0 }, { 'Pitch var': 10 }], ['SA07', { Wow: 0 }, { Wow: 10 }],
    ['SA03', { Drive: 0 }, { Drive: 10 }], ['LO02', { Sub: 0 }, { Sub: 10 }], ['RV02', { Decay: 0.5 }, { Decay: 6 }], ['RV05', { Decay: 0 }, { Decay: 10 }]]) ok(await calm(c, a, b), c + ': ' + JSON.stringify(a) + ' -> ' + JSON.stringify(b) + ' does not change the window');
  const shown = sel => pg.evaluate(([r, sel]) => [...eval(r).querySelectorAll(sel)].filter(e => e.style.display !== 'none').length, [R, sel]);
  for (const v of [1, 2, 3]) { await open('RV03'); await set('RV03', { Springs: v }); ok(await shown('.win svg > path') === v, 'RV03: ' + v + ' springs drawn'); }
  for (const v of [2, 3, 4, 6]) { await open('MD07'); await set('MD07', { Voices: v }); ok(await shown('.win svg > path') === v, 'MD07: ' + v + ' voices drawn'); }
  for (const v of [1, 4, 8]) { await open('VO04'); await set('VO04', { Voices: v }); ok(await shown('.win svg > path') === v, 'VO04: ' + v + ' voices drawn'); }
  await open('RS03'); for (const v of [2, 8, 16]) { await set('RS03', { Harmonics: v }); ok(await shown('.win svg > line[stroke-dasharray]') === v, 'RS03: ' + v + ' notches marked'); }
  for (const c of ['RV02', 'RV05']) { await open(c); const p = await line(); ok(p.every(q => q[1] >= 28 - 38 - 0.1), c + ': the tail does not go under the base line'); }
  await open('DL03'); await set('DL03', { Feedback: 0 }); ok(await shown('.win svg > rect[height]') <= 8 && await pg.evaluate(r => [...eval(r).querySelectorAll('.win svg > rect')].slice(2).every(e => e.style.display === 'none' || +e.getAttribute('height') < 1.5), R), 'DL03: Feedback 0 = one echo');
  for (const c of ['CS02', 'DY07', 'DY12', 'MS06', 'GT05', 'SA02', 'SA04', 'RS03', 'ST02', 'ST04', 'ST06', 'VO02', 'MT03', 'RS04', 'RS07', 'LV12']) { await open(c); const a = await snap2(c); await pg.waitForTimeout(900); ok(a !== await snap2(c), c + ': the window does not move with the signal'); }
  function snap2(c) { return c === 'LV12' ? pg.evaluate(r => [...eval(r).querySelectorAll('[data-fader]')].map(t => t.children[1].style.height).join(), R) : snap(); }

  // ---- lamps
  await open('VO02'); { const seen = new Set(); for (let k = 0; k < 40; k++) { seen.add(await pg.evaluate(r => [...eval(r).querySelectorAll('.led')].map(l => (l.classList.contains('off') ? 0 : 1)).join(''), R)); await pg.waitForTimeout(90); }
    ok(seen.size >= 3, 'VO02: Flat / In tune / Sharp follow the voice: ' + [...seen]); ok([...seen].every(s => (s.match(/1/g) || []).length <= 1), 'VO02: one lamp at a time'); }

  // ---- 5. LV12
  await open('LV12');
  const f12 = () => pg.evaluate(r => { const R_ = eval(r), t = R_.querySelector('[data-fader]'), c = t.children[2].getBoundingClientRect(), b = t.getBoundingClientRect(), d = R_.querySelector('.disp').getBoundingClientRect(); return { x: (c.top + c.height / 2 - b.top) / b.height, cy: c.top + c.height / 2, cx: c.left + c.width / 2, h: b.height, inside: b.top >= d.top && b.bottom <= d.bottom }; }, R);
  { const a = await f12(); ok(Math.abs(a.x - 0.5) < 0.02 && a.inside, 'LV12: 0 dB in the middle, the track inside the window: ' + JSON.stringify(a));
    await pg.mouse.move(a.cx, a.cy); await pg.mouse.down(); await pg.mouse.move(a.cx, a.cy - 40, { steps: 5 }); await pg.mouse.up(); await pg.waitForTimeout(120); const b = await f12(); ok(Math.abs(a.cy - b.cy - 40) < 3 && b.inside, 'LV12: a drag of 40 px moves the fader 40 px: ' + (a.cy - b.cy)); }

  // ---- labels that must not lie on each other
  await open('LV14'); for (const d of [0, 1, 12, 500]) { await set('LV14', { Delay: d }); ok(await pg.evaluate(r => { const t = [...eval(r).querySelectorAll('.disp svg > text')].filter(e => /PA|speaker/.test(e.textContent)).map(e => e.getBoundingClientRect()); return t[0].right + 4 <= t[1].left || t[1].right + 4 <= t[0].left; }, R), 'LV14: Main PA and Delay speaker apart at ' + d + ' ms'); }
  await open('VO02'); ok(await pg.evaluate(r => { const t = [...eval(r).querySelectorAll('.win svg > text')].filter(e => e.style.display !== 'none' && e.textContent).map(e => +e.getAttribute('y')).sort((a, b) => a - b); return t.length > 1 && t.every((y, i) => !i || y - t[i - 1] >= 11); }, R), 'VO02: the note names can be read (11 px apart)');

  ok(errors.length === 0, 'script errors: ' + errors.join(' | '));
  await browser.close(); server.close();
  if (failed.length) { console.error(failed.length + ' of ' + checks + ' screen checks failed:\n  ' + failed.join('\n  ')); process.exit(1); }
  console.log('screen checks: ' + nPos + ' rotary switch positions, buttons, EQ curves, windows, lamps, LV12, labels, ' + checks + ' checks passed');
})().catch(async e => { console.error(e); try { await browser.close(); } catch (_) { } server.close(); process.exit(1); });
