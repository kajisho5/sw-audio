// The licence and update part of the bottom strip (ui/licence.js) in a real browser, against ui/preview.html (?lic=demo | ok | off) and a stand-in for the licence server:
// the chips fit on every screen; the key and every answer of the server; a licence file; the daily look for a new version; Japanese and English; the keyboard; the zoomed window.
//   NODE_PATH=$(npm root -g) [PW_CHROMIUM=/path/to/chrome] node tests/ui/licence.test.js            (CI: PW_CHANNEL=chrome)
const assert = require('assert');
const fs = require('fs'), http = require('http'), path = require('path');
const { chromium } = require('playwright');

const root = path.join(__dirname, '../../ui');
const types = { '.html': 'text/html', '.js': 'text/javascript', '.json': 'application/json', '.css': 'text/css', '.woff2': 'font/woff2' };
const server = http.createServer((req, res) => {
  const f = path.join(root, decodeURIComponent(req.url.split('?')[0]).replace(/\.\./g, ''));
  fs.readFile(f, (e, d) => { if (e) { res.writeHead(404); res.end(); } else { res.writeHead(200, { 'content-type': types[path.extname(f)] || 'application/octet-stream' }); res.end(d); } });
});
let browser, base = '', checks = 0; const errors = [];
const ok = (c, m) => { checks++; assert.ok(c, m); };
const eq = (a, b, m) => { checks++; assert.strictEqual(a, b, m); };
const SRV = 'https://licence.example', CORS = { 'access-control-allow-origin': '*', 'access-control-allow-headers': 'Content-Type', 'access-control-allow-methods': 'POST' };

// one language's page: srv.answer decides what the server says; srv.seen is what it was asked
async function make(locale) {
  const cx = await browser.newContext({ locale, viewport: { width: 1100, height: 850 } }), pg = await cx.newPage(), srv = { seen: [], answer: null };
  pg.on('pageerror', e => errors.push(locale + ' page error: ' + e));
  await pg.route(SRV + '/**', r => { const q = r.request(); if (q.method() === 'OPTIONS') return r.fulfill({ status: 204, headers: CORS }); srv.seen.push([q.method(), new URL(q.url()).pathname, q.postData()]); const a = srv.answer; if (!a) return r.abort(); return r.fulfill({ status: a[0], headers: CORS, body: typeof a[1] === 'string' ? a[1] : JSON.stringify(a[1]) }); });
  const open = async (code, query = '') => { srv.seen.length = 0; await pg.goto(base + '/preview.html?p=' + code + query); await pg.waitForFunction(() => window.ready === true, null, { timeout: 15000 }); await pg.waitForTimeout(60); };
  const calls = n => pg.evaluate(k => window.licCalls.filter(c => c[0] === k).map(c => c[1]), n);
  return { cx, pg, srv, open, calls, state: pg.locator('[data-lic="state"]'), fresh: pg.locator('[data-lic="new"]'), dlg: pg.locator('.lic-d'), key: pg.locator('.lic-f'), go: pg.locator('.lic-d .lq-b.lq-go'), msg: pg.locator('.lic-w .lq-msg') };
}

async function everyScreen(locale, codes) {   // the chips are on the strip, left of the meters, not cut off, on one line
  const w = await make(locale);
  for (const c of codes) {
    await w.open(c, '&lic=demo&new=10.20.30');
    const m = await w.pg.evaluate(() => { const sh = document.getElementById('app').shadowRoot, l = sh.querySelector('.lic'), s = l.parentNode, n = l.nextElementSibling, r = e => e.getBoundingClientRect(); return { chips: l.children.length, gap: r(n).left - r(l).right, over: s.scrollWidth - s.clientWidth, left: r(l).left - r(s).left, top: r(l).top >= r(s).top - 0.5 && r(l).bottom <= r(s).bottom + 0.5, h: s.offsetHeight }; });
    ok(m.chips === 2 && m.gap >= 4 && m.over <= 0 && m.left >= 0 && m.top && m.h === 22, locale + ' ' + c + ': the chips fit the strip ' + JSON.stringify(m));
  }
  await w.cx.close();
}

async function japanese() {
  const w = await make('ja-JP'), { pg, srv } = w;
  await w.open('EQ01'); eq(await pg.locator('.lic-c').count(), 0, 'a build that does not check licences shows nothing');
  await w.open('EQ01', '&lic=off&upd=1'); await pg.waitForTimeout(150); eq(srv.seen.length, 0, '... and asks the server nothing');
  await w.open('EQ01', '&lic=demo'); eq(await w.state.textContent(), '体験中 — 有効化する', 'the trial chip'); eq(srv.seen.length, 0, 'opening the window sends nothing');
  await w.state.click(); ok(await w.key.evaluate(e => e.getRootNode().activeElement === e), 'the key field has the focus'); eq(await w.go.evaluate(e => getComputedStyle(e).backgroundColor), 'rgb(47, 111, 208)', 'the main button stands out');
  ok((await w.dlg.textContent()).includes('ライセンス — SW EQ01'), 'the title'); eq(await w.dlg.locator('.lq-sw input').isChecked(), false, 'looking for updates is off');
  const box = await pg.locator('.lic-b').boundingBox(); ok(box.width === 700 && box.height < 420, 'the box is the one of the design ' + JSON.stringify(box));
  // every answer
  await w.go.click(); ok((await w.msg.textContent()).includes('SWL-'), 'an empty key is not sent'); eq(srv.seen.length, 0, 'nothing sent');
  await w.key.fill('SWL-7K2M9-4TQXA-0HN3R-8VBCE');
  const says = async (a, part, name) => { srv.answer = a; await w.go.click(); await pg.waitForFunction(p => { const m = document.getElementById('app').shadowRoot.querySelector('.lic-w .lq-msg'); return m && m.textContent.includes(p); }, part, { timeout: 5000 }).catch(async () => { throw new Error(name + ': ' + await w.msg.textContent()); }); checks++; eq(await w.key.inputValue(), 'SWL-7K2M9-4TQXA-0HN3R-8VBCE', name + ': the key stays'); };
  await says([400, { code: 'input', error: 'x' }], 'キーの形', 'input'); await says([404, { code: 'not_found' }], '見つかりません', 'not found'); await says([403, { code: 'refunded' }], '返金済み', 'refunded'); await says([403, { code: 'product' }], '別の製品用', 'product');
  await says([500, { error: 'server error' }], 'サーバーで問題', 'server'); await says([200, '<html>a login page of a hotel</html>'], 'サーバーで問題', 'not our server'); await says(null, SRV + '/activate', 'no connection');
  eq(await w.dlg.locator('button', { hasText: 'パソコンの一覧' }).count(), 0, 'the list button only where it helps');
  await says([409, { code: 'max', active: 5, max: 5 }], '5 台で使用中', 'max'); await w.dlg.locator('button', { hasText: 'パソコンの一覧を開く' }).click(); eq((await w.calls('licopen')).join(), 'manage', 'the list of computers opens');
  await says([200, { license: 'BAD:product', active: 1, max: 3 }], '別の製品用', 'a licence the plug-in refuses'); await says([200, { license: 'BAD:save', active: 1, max: 3 }], '保存できません', 'not saved');
  const sent = JSON.parse(srv.seen[srv.seen.length - 1][2]); eq(JSON.stringify(Object.keys(sent)), '["key","machine"]', 'only the key and the computer code are sent'); eq(sent.machine.length, 64, 'the whole code');
  // it works: Enter in the field
  srv.answer = [200, { license: 'SW-LICENSE 1\nx=日本 100%\n', active: 2, max: 3 }]; await w.key.press('Enter'); await pg.locator('.lic-d', { hasText: 'このパソコンで有効化されています。' }).waitFor({ timeout: 5000 });
  eq(decodeURIComponent((await w.calls('licinstall')).pop()), 'SW-LICENSE 1\nx=日本 100%\n', 'the text reaches the plug-in unchanged');
  const done = await w.dlg.textContent(); ok(done.includes('対象：STUDIO（1.x の更新はすべて無料）') && done.includes('有効化したパソコン：2 / 3 台'), done); eq(await w.state.textContent(), '有効化済み', 'the chip'); eq(await w.msg.textContent(), '', 'no old message');
  // the keyboard: Tab stays in the box, Escape closes it and the chip has the focus again
  for (let i = 0; i < 9; i++) { await pg.keyboard.press('Tab'); ok(await w.dlg.evaluate(d => d.contains(d.getRootNode().activeElement)), 'Tab ' + i + ' stays in the box'); }
  await pg.keyboard.press('Escape'); eq(await w.dlg.count(), 0, 'Escape closes'); ok(await w.state.evaluate(e => e.getRootNode().activeElement === e), 'the focus is back on the chip');
  // a licence file
  await w.open('EQ01', '&lic=demo&why=machine'); await w.state.click(); ok((await w.msg.textContent()).includes('別のパソコン用'), 'why the file that is there does not count');
  const pick = async (name, text) => { const [fc] = await Promise.all([pg.waitForEvent('filechooser'), w.dlg.locator('button', { hasText: 'ライセンスファイルを読み込む' }).click()]); await fc.setFiles({ name, mimeType: 'application/octet-stream', buffer: Buffer.from(text) }); await pg.waitForTimeout(150); };
  await pick('a.txt', 'hello'); ok((await w.msg.textContent()).includes('壊れています'), 'not a licence'); await pick('big', 'x'.repeat(9000)); eq((await w.calls('licinstall')).length, 1, 'a big file is not sent'); await pick('SW_AUDIO.swlicense', 'SW-LICENSE 1\n'); ok((await w.dlg.textContent()).includes('有効化されています'), 'a good file'); eq(srv.seen.length, 0, 'without the internet');
  // updates
  await w.open('EQ01', '&lic=ok'); await w.state.click(); srv.answer = [200, 'SW-UPDATE 1\nversion=1.2.0\n']; await w.dlg.locator('.lq-sw').click(); await w.fresh.waitFor({ timeout: 5000 }); eq(srv.seen.map(x => x.join()).join('|'), 'GET,/api/latest,', 'one question, nothing in it'); eq(await w.fresh.textContent(), '1.2.0 が出ています', 'the new version');
  ok(await w.dlg.locator('.lq-sw input').isChecked(), 'the switch is on'); await pg.keyboard.press('Escape'); await w.fresh.click(); ok((await pg.locator('.lic-p').textContent()).includes('いま使っているのは 1.1.0 です'), 'the small box');
  await pg.locator('.lic-p .lq-b.lq-go').click(); eq((await w.calls('licopen')).join(), 'download', 'the download page'); await pg.evaluate(() => { window.licNoBrowser = true; }); await pg.locator('.lic-p .lq-b.lq-go').click(); await pg.waitForTimeout(50); ok((await w.msg.textContent()).includes(SRV + '/download'), 'no browser: the address');
  await pg.locator('.lic-p .lq-b', { hasText: '今回は知らせない' }).click(); await pg.waitForTimeout(50); eq(await w.fresh.count(), 0, 'not mentioned again'); eq(await pg.locator('.lic-p').count(), 0, 'the box is closed');
  for (const a of [null, [404, { code: 'none' }], [500, 'x'], [200, 'x'.repeat(5000)]]) { await w.open('EQ01', '&lic=ok'); srv.answer = a; await w.state.click(); await w.dlg.locator('.lq-sw').click(); await pg.waitForTimeout(120); eq((await w.calls('updtext')).length, 0, 'nothing usable: ' + JSON.stringify(a).slice(0, 30)); eq(await w.fresh.count(), 0, 'no chip'); eq(await w.msg.textContent(), '', 'nothing is said'); }
  // the narrow screen
  await w.open('DY04', '&lic=demo&new=1.2.0'); eq(await w.state.textContent() + '|' + await w.fresh.textContent(), '体験中|新', 'DY04: the short words'); eq(await w.state.getAttribute('aria-label'), '体験中 — 有効化する', 'and the long one for a screen reader');
  await w.cx.close();
}

async function boxes(locale, codes) {   // both boxes lie inside the screen and nothing is cut off, on the smallest and the usual shapes, also at 150 %
  const w = await make(locale), { pg } = w;
  for (const c of codes) for (const fit of [0, 1]) {
    await pg.setViewportSize({ width: 1100, height: 850 }); await w.open(c, '&lic=demo&new=1.2.0');
    if (fit) { const n = await pg.evaluate(() => window.screen_.fit.natural); await pg.setViewportSize({ width: Math.round(n[0] * 1.5), height: Math.round(n[1] * 1.5) }); await w.open(c, '&fit=1&lic=demo&new=1.2.0'); }
    const measure = sel => pg.evaluate(q => { const sh = document.getElementById('app').shadowRoot, b = sh.querySelector(q), r = b.getBoundingClientRect(), a = sh.firstElementChild.getBoundingClientRect(), cut = [...b.querySelectorAll('*')].filter(e => { const x = e.getBoundingClientRect(); return x.width && !e.hidden && (x.right > r.right + 1 || x.left < r.left - 1 || (e.tagName === 'BUTTON' && e.scrollWidth > e.clientWidth + 1)); }).map(e => e.tagName + ' ' + e.textContent.slice(0, 20)); const d = b.parentNode; return { in: r.left >= a.left - 1 && r.right <= a.right + 1, cut, scroll: d.classList.contains('lic-d') ? d.scrollHeight - d.clientHeight : 0, top: r.top - a.top }; }, sel);
    await w.state.click(); w.srv.answer = [409, { code: 'max', max: 3 }]; await w.key.fill('SWL-7K2M9-4TQXA-0HN3R-8VBCE'); await w.go.click(); await pg.locator('.lic-d .lq-msg:not(:empty)').waitFor();
    const m = await measure('.lic-b'); ok(m.in && !m.cut.length && m.top >= 0, locale + ' ' + c + (fit ? ' 150 %' : '') + ' dialog: ' + JSON.stringify(m)); if (m.scroll > 0) { await w.dlg.locator('.lq-sw input').click(); checks++; }   // (a low screen scrolls: the last part can be reached)
    await pg.keyboard.press('Escape'); await w.fresh.click(); const p = await measure('.lic-p'); ok(p.in && !p.cut.length && p.top >= 0, locale + ' ' + c + ' small box: ' + JSON.stringify(p));
  }
  await w.cx.close();
}

async function english() {
  const w = await make('de-DE'), { pg } = w; await w.open('EQ01', '&lic=demo&new=1.2.0'); eq(await w.state.textContent() + '|' + await w.fresh.textContent(), 'Trial — activate|1.2.0 is available', 'every other language: English'); await w.state.click();
  const t = await w.dlg.textContent(); ok(/This computer’s code/.test(t) && !/[ぁ-んァ-ヶ一-龠]/.test(t), 'no Japanese left: ' + t);
  // both languages have the same entries
  const same = await pg.evaluate(async () => { const src = await (await fetch('licence.js')).text(), T = new Function(src.slice(src.indexOf('const T = {'), src.indexOf('  const CSS')) + 'return T;')(), k = o => Object.keys(o).sort().join(); return k(T.ja) === k(T.en) && k(T.ja.e) === k(T.en.e); }); ok(same, 'the two languages have the same entries');
  await w.cx.close();
}

(async () => {
  await new Promise(r => server.listen(0, '127.0.0.1', r)); base = 'http://127.0.0.1:' + server.address().port;
  const launch = process.env.PW_CHANNEL ? { channel: process.env.PW_CHANNEL } : { executablePath: process.env.PW_CHROMIUM || '/opt/pw-browsers/chromium' };
  browser = await chromium.launch({ ...launch, args: ['--no-sandbox'] });
  const specs = JSON.parse(fs.readFileSync(path.join(root, 'specs.json'), 'utf8')).specs, codes = Object.keys(JSON.parse(fs.readFileSync(path.join(root, 'products.json'), 'utf8'))).filter(c => specs[c.toLowerCase()]);
  ok(codes.length >= 100, 'the products that exist: ' + codes.length);
  const half = codes.length >> 1, shapes = ['DY04', 'LV01', 'DY05', 'CR01', 'EQ01', 'EQ07'];
  await Promise.all([japanese(), english(), boxes('ja-JP', shapes), boxes('en-US', shapes), everyScreen('ja-JP', codes.slice(0, half)), everyScreen('ja-JP', codes.slice(half)), everyScreen('en-US', codes.slice(0, half)), everyScreen('en-US', codes.slice(half))]);
  eq(errors.length, 0, errors.join(' | '));
  await browser.close(); server.close(); console.log('licence screen: ' + codes.length + ' screens, Japanese and English: ' + checks + ' checks passed');
})().catch(async e => { console.error(e); try { await browser.close(); } catch (_) { } server.close(); process.exit(1); });
