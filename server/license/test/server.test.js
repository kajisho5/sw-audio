// SW AUDIO licence server: node --test (Node 20+). Stripe and D1 are replaced by fakes; the crypto is the real WebCrypto.
// With SW_LICENSE_TOOL=<path to build/sw_license>, the licences it issues are also checked by the plug-ins' C++ code.
import { test } from 'node:test';
import assert from 'node:assert/strict';
import { execFileSync } from 'node:child_process';
import { mkdtempSync, readFileSync, writeFileSync, rmSync } from 'node:fs';
import { tmpdir } from 'node:os';
import { join } from 'node:path';
import { keyHash, licenseKeyFor, normalizeKey, toB64, toHex, verifyStripeSignature } from '../src/core.js';
import { D1Store, MemoryStore } from '../src/store.js';
import { handle } from '../src/worker.js';
import * as client from '../examples/client.mjs';

const enc = new TextEncoder();
const NOW = 1_790_000_000;
const MACHINE = (c) => c.repeat(64);

async function setup(skus = ['in07']) {
  const kp = await crypto.subtle.generateKey({ name: 'Ed25519' }, true, ['sign', 'verify']);
  const env = {
    STRIPE_WEBHOOK_SECRET: 'whsec_test_secret',
    STRIPE_API_KEY: 'rk_test_unused',
    LICENSE_KEY_SECRET: 'test-licence-key-secret',
    LICENSE_PRIVATE_KEY: toB64(await crypto.subtle.exportKey('pkcs8', kp.privateKey)),
    LICENSE_KEY_ID: '1', LICENSE_MAJOR: '1', MAX_ACTIVATIONS: '3',
  };
  const store = new MemoryStore();
  const calls = [];
  const deps = {
    store,
    now: () => NOW,
    lineItemSkus: async (sid) => { calls.push(sid); return skus; },
    privateKey: async () => kp.privateKey,
  };
  const publicRaw = new Uint8Array(await crypto.subtle.exportKey('raw', kp.publicKey));
  return { env, store, deps, kp, publicRaw, calls };
}
async function signed(env, body, t = NOW, secret = env.STRIPE_WEBHOOK_SECRET) {
  const k = await crypto.subtle.importKey('raw', enc.encode(secret), { name: 'HMAC', hash: 'SHA-256' }, false, ['sign']);
  const sig = toHex(await crypto.subtle.sign('HMAC', k, enc.encode(`${t}.${body}`)));
  return `t=${t},v1=${sig}`;
}
function post(path, body, headers = {}) {
  return new Request(`https://licence.example${path}`, { method: 'POST', body, headers });
}
function checkoutEvent(id, sessionId, status = 'paid', type = 'checkout.session.completed') {
  return JSON.stringify({ id, type, data: { object: { id: sessionId, mode: 'payment', payment_status: status, payment_intent: `pi_${sessionId}` } } });
}
async function webhook(s, body, headerOverride) {
  const h = headerOverride ?? (await signed(s.env, body));
  return handle(post('/stripe/webhook', body, { 'stripe-signature': h }), s.env, s.deps);
}
async function activate(s, key, machine, product) {
  const r = await handle(post('/api/activate', JSON.stringify({ key, machine, product })), s.env, s.deps);
  return { status: r.status, body: await r.json() };
}

test('Stripe signatures: a good one passes; wrong secret, changed body, old timestamp, garbage are refused', async () => {
  const s = await setup();
  const body = checkoutEvent('evt_1', 'cs_test_0000000001');
  assert.equal((await verifyStripeSignature(await signed(s.env, body), body, s.env.STRIPE_WEBHOOK_SECRET, NOW)).ok, true);
  assert.equal((await webhook(s, body, await signed(s.env, body, NOW, 'whsec_other'))).status, 400);
  assert.equal((await webhook(s, body.replace('paid', 'unpaid'), await signed(s.env, body))).status, 400);
  assert.equal((await webhook(s, body, await signed(s.env, body, NOW - 3600))).status, 400);   // a replay an hour later
  assert.equal((await webhook(s, body, 't=1,v1=zz')).status, 400);
  assert.equal((await webhook(s, body, '')).status, 400);
  assert.equal(s.store.licenses.length, 0);
});

test('a paid Checkout Session makes one licence (twice delivered = one); unpaid waits for the async success; refunds stop activations', async () => {
  const s = await setup(['in07', 'studio,live', 'BAD SKU']);
  assert.equal((await webhook(s, checkoutEvent('evt_a', 'cs_test_unpaid0001', 'unpaid'))).status, 200);
  assert.equal(s.store.licenses.length, 0);
  assert.equal((await webhook(s, checkoutEvent('evt_b', 'cs_test_unpaid0001', 'paid', 'checkout.session.async_payment_succeeded'))).status, 200);
  assert.equal(s.store.licenses.length, 1);
  assert.equal(s.store.licenses[0].products, 'in07,studio,live');   // the invalid sku is dropped
  await webhook(s, checkoutEvent('evt_c', 'cs_test_unpaid0001'));   // the same session again
  assert.equal(s.store.licenses.length, 1);
  // the key: derived from the session, only its hash stored
  const key = await licenseKeyFor(s.env.LICENSE_KEY_SECRET, 'cs_test_unpaid0001');
  assert.match(key, /^SWL-[0-9A-HJKMNP-TV-Z]{5}(-[0-9A-HJKMNP-TV-Z]{5}){3}$/);
  assert.equal(s.store.licenses[0].key_hash, await keyHash(key));
  assert.ok(!JSON.stringify(s.store).includes(key));
  // refund: no more activations
  assert.equal((await activate(s, key, MACHINE('a'))).status, 200);
  const refund = JSON.stringify({ id: 'evt_r', type: 'charge.refunded', data: { object: { refunded: true, payment_intent: 'pi_cs_test_unpaid0001' } } });
  assert.equal((await webhook(s, refund)).status, 200);
  assert.equal((await activate(s, key, MACHINE('b'))).status, 403);
});

test('activation: a licence file bound to the computer, signed so the plug-in accepts it; at most 3 computers; deactivation frees one', async () => {
  const s = await setup(['in07']);
  await webhook(s, checkoutEvent('evt_1', 'cs_test_buyer00001'));
  const key = await licenseKeyFor(s.env.LICENSE_KEY_SECRET, 'cs_test_buyer00001');
  const r = await activate(s, key.toLowerCase().replace(/-/g, ' '), MACHINE('a'));   // typed loosely
  assert.equal(r.status, 200);
  assert.deepEqual(Object.keys(r.body).sort(), ['active', 'license', 'max']);
  assert.deepEqual([r.body.active, r.body.max], [1, 3]);
  const text = r.body.license;
  assert.match(text, /^SW-LICENSE 1\nkey=1\nproduct=in07\nlicense=L-\d{8}-[0-9a-f]{8}\nmachine=a{64}\nissued=\d{4}-\d{2}-\d{2}\nmajor=1\nsig=[A-Za-z0-9+/]{86}==\n$/);
  // the signature with the public key, as the plug-in checks it
  const cut = text.lastIndexOf('sig=');
  const sig = Uint8Array.from(atob(text.slice(cut + 4).trim()), (c) => c.charCodeAt(0));
  assert.equal(await crypto.subtle.verify({ name: 'Ed25519' }, s.kp.publicKey, sig, enc.encode(text.slice(0, cut))), true);
  // the C++ check of the plug-ins (when the tool is built)
  if (process.env.SW_LICENSE_TOOL) {
    const dir = mkdtempSync(join(tmpdir(), 'swl-'));
    try {
      writeFileSync(join(dir, 'a.swlicense'), text);
      const out = execFileSync(process.env.SW_LICENSE_TOOL, ['verify', toHex(s.publicRaw), '1', join(dir, 'a.swlicense'), 'in07', '1', MACHINE('a')]).toString();
      assert.equal(out.trim(), 'licensed');
    } finally { rmSync(dir, { recursive: true, force: true }); }
  }
  // the same computer again: free; two more; the fifth is refused until one is deactivated
  assert.equal((await activate(s, key, MACHINE('a'))).status, 200);
  assert.equal((await activate(s, key, MACHINE('b'))).status, 200);
  assert.equal((await activate(s, key, MACHINE('c'))).status, 200);
  const full = await activate(s, key, MACHINE('d'));
  assert.equal(full.status, 409);
  assert.equal(full.body.code, 'max');
  assert.deepEqual([full.body.active, full.body.max], [3, 3]);
  assert.match(full.body.error, /\/manage/);
  const d = await handle(post('/api/deactivate', JSON.stringify({ key, machine: MACHINE('b') })), s.env, s.deps);
  assert.deepEqual(await d.json(), { removed: true, remaining: 2 });
  assert.equal((await activate(s, key, MACHINE('d'))).status, 200);
  // wrong inputs
  assert.equal((await activate(s, 'SWL-00000-00000-00000-00000', MACHINE('a'))).status, 404);
  assert.equal((await activate(s, key, 'not-a-machine')).status, 400);
  assert.equal((await activate(s, 'hello', MACHINE('a'))).status, 400);
  const bad = await handle(post('/api/activate', '{not json'), s.env, s.deps);
  assert.equal(bad.status, 400);
});

test('the thanks page: waits for the webhook, then shows the key (escaped); refuses anything that is not a session id', async () => {
  const s = await setup(['in07']);
  const get = (q) => handle(new Request(`https://licence.example/thanks?session_id=${encodeURIComponent(q)}`), s.env, s.deps);
  assert.equal((await get('cs_test_waiting001')).status, 202);
  await webhook(s, checkoutEvent('evt_1', 'cs_test_waiting001'));
  const r = await get('cs_test_waiting001');
  assert.equal(r.status, 200);
  const page = await r.text();
  assert.ok(page.includes(await licenseKeyFor(s.env.LICENSE_KEY_SECRET, 'cs_test_waiting001')));
  assert.equal(r.headers.get('referrer-policy'), 'no-referrer');
  assert.equal(r.headers.get('cache-control'), 'no-store');
  assert.equal((await get('<script>alert(1)</script>')).status, 400);
  // the form activation returns the file as a download
  const key = await licenseKeyFor(s.env.LICENSE_KEY_SECRET, 'cs_test_waiting001');
  const f = await handle(post('/activate', new URLSearchParams({ key, machine: MACHINE('e') }).toString(), { 'content-type': 'application/x-www-form-urlencoded' }), s.env, s.deps);
  assert.equal(f.status, 200);
  assert.match(f.headers.get('content-disposition'), /attachment/);
  assert.match(await f.text(), /^SW-LICENSE 1\n/);
});

test('licence keys: typed loosely they still match; anything else is not a key', () => {
  assert.equal(normalizeKey('swl-abcde-fghjk-mnpqr-stvwx'), 'SWL-ABCDE-FGHJK-MNPQR-STVWX');
  assert.equal(normalizeKey('SWL ABCDE FGHJK MNPQR STVWX'), 'SWL-ABCDE-FGHJK-MNPQR-STVWX');
  assert.equal(normalizeKey('SWL-0OIL1-00000-00000-00000'), 'SWL-00111-00000-00000-00000');   // O = 0, I = L = 1
  assert.equal(normalizeKey('SWL-ABCDE-FGHJK-MNPQR-STVWU'), null);   // U is not in the alphabet
  assert.equal(normalizeKey('SWL-ABCDE'), null);
  assert.equal(normalizeKey(42), null);
  assert.equal(normalizeKey('x'.repeat(100)), null);
});

test('the plug-in window may call /api/* from its page (CORS: any origin, no credentials); the rest of the site stays closed', async () => {
  const s = await setup();
  // the window's page has no origin of its own (Origin: null); text/plain keeps the request simple (no preflight), but one is answered
  const r = await handle(post('/api/activate', JSON.stringify({ key: 'SWL-00000-00000-00000-00000', machine: MACHINE('a') }), { Origin: 'null', 'Content-Type': 'text/plain' }), s.env, s.deps);
  assert.equal(r.status, 404);
  assert.equal(r.headers.get('access-control-allow-origin'), '*');
  assert.equal(r.headers.get('access-control-allow-credentials'), null);
  const pre = await handle(new Request('https://licence.example/api/activate', { method: 'OPTIONS', headers: { Origin: 'null', 'Access-Control-Request-Method': 'POST', 'Access-Control-Request-Headers': 'content-type' } }), s.env, s.deps);
  assert.equal(pre.status, 204);
  assert.equal(pre.headers.get('access-control-allow-origin'), '*');
  assert.match(pre.headers.get('access-control-allow-methods'), /POST/);
  assert.match(pre.headers.get('access-control-allow-headers').toLowerCase(), /content-type/);
  const de = await handle(post('/api/deactivate', '{not json'), s.env, s.deps);
  assert.equal(de.headers.get('access-control-allow-origin'), '*');
  const health = await handle(new Request('https://licence.example/health'), s.env, s.deps);
  assert.equal(health.headers.get('access-control-allow-origin'), null);
  const form = await handle(new Request('https://licence.example/activate', { method: 'OPTIONS' }), s.env, s.deps);
  assert.equal(form.status, 404);
});

test('freeing computers: at most MAX_DEACTIVATIONS a year (a licence file keeps working offline), then support; a year later again', async () => {
  const s = await setup(['in07']);
  await webhook(s, checkoutEvent('evt_1', 'cs_test_cycle00001'));
  const key = await licenseKeyFor(s.env.LICENSE_KEY_SECRET, 'cs_test_cycle00001');
  const free = async (m) => { const r = await handle(post('/api/deactivate', JSON.stringify({ key, machine: m })), s.env, s.deps); return { status: r.status, body: await r.json() }; };
  // activate -> free -> activate elsewhere: three times, then the fourth free is refused
  for (const c of ['a', 'b', 'c']) {
    assert.equal((await activate(s, key, MACHINE(c))).status, 200);
    assert.equal((await free(MACHINE(c))).status, 200);
  }
  assert.equal((await activate(s, key, MACHINE('d'))).status, 200);
  const no = await free(MACHINE('d'));
  assert.equal(no.status, 429);
  assert.equal(no.body.code, 'limit');
  assert.deepEqual(await s.store.activations(s.store.licenses[0].id), [MACHINE('d')]);
  // freeing a computer that is not in the list costs nothing
  const none = await free(MACHINE('e'));
  assert.deepEqual(none.body, { removed: false, remaining: 0 });
  // a year later the count starts again
  s.deps.now = () => NOW + 366 * 86400;
  assert.equal((await free(MACHINE('d'))).status, 200);
  assert.equal((await free('nope')).status, 400);
});

test('the pages: /activate (a form for a computer without the internet), /manage (the computers, a button to free each)', async () => {
  const s = await setup(['in07']);
  await webhook(s, checkoutEvent('evt_1', 'cs_test_manage0001'));
  const key = await licenseKeyFor(s.env.LICENSE_KEY_SECRET, 'cs_test_manage0001');
  const form = (path, fields) => handle(post(path, new URLSearchParams(fields).toString(), { 'content-type': 'application/x-www-form-urlencoded' }), s.env, s.deps);
  const a = await handle(new Request('https://licence.example/activate'), s.env, s.deps);
  assert.equal(a.status, 200);
  const at = await a.text();
  assert.match(at, /<form method="post" action="\/activate">/);
  assert.match(at, /name="key"/);
  assert.match(at, /name="machine"/);
  assert.equal((await handle(new Request('https://licence.example/manage'), s.env, s.deps)).status, 200);
  // a machine code typed in capitals is the same computer
  assert.equal((await form('/activate', { key, machine: MACHINE('A') })).status, 200);
  await activate(s, key, MACHINE('b'));
  const list = await form('/manage', { key });
  assert.equal(list.status, 200);
  const lt = await list.text();
  assert.ok(lt.includes('aaaaaaaa…aaaa') && lt.includes('bbbbbbbb…bbbb'));
  assert.equal((lt.match(/action="\/deactivate"/g) || []).length, 2);
  assert.ok(lt.includes('あと 3 回'));
  const freed = await form('/deactivate', { key, machine: MACHINE('a') });
  assert.equal(freed.status, 200);
  const ft = await freed.text();
  assert.ok(ft.includes('解除しました'));
  assert.ok(!ft.includes('aaaaaaaa…aaaa'));
  assert.ok(ft.includes('あと 2 回'));
  assert.equal((await form('/manage', { key: 'SWL-00000-00000-00000-00000' })).status, 404);
  const xss = await form('/manage', { key: '<script>' });
  assert.equal(xss.status, 400);
  assert.ok(!(await xss.text()).includes('<script>'));
});

// ---- releases: the newest version (signed) and the installers for licence holders
const SHA = 'ab'.repeat(32);
const RELEASE = {
  version: '1.2.0', date: '2026-12-22',
  files: [{ name: 'SW-AUDIO-1.2.0.dmg', platform: 'macos', size: 10, sha256: SHA }, { name: 'SW-AUDIO-1.2.0.zip', platform: 'windows', size: 5, sha256: SHA }],
};
class MemoryFiles {   // the part of an R2 bucket the server uses
  constructor(objects) { this.objects = objects; }
  async head(key) { const b = this.objects[key]; return b === undefined ? null : { size: b.length, httpEtag: '"e"' }; }
  async get(key, options) {
    const b = this.objects[key];
    if (b === undefined) return null;
    const { offset = 0, length = b.length - offset } = options?.range ?? {};
    const part = b.slice(offset, offset + length);
    return { size: b.length, httpEtag: '"e"', body: part, text: async () => part };
  }
}
async function releaseSetup(release = RELEASE) {
  const s = await setup(['eq01']);
  s.deps.files = new MemoryFiles({ 'releases/latest.json': typeof release === 'string' ? release : JSON.stringify(release), 'releases/1.2.0/SW-AUDIO-1.2.0.dmg': '0123456789', 'secret.txt': 'no' });
  await webhook(s, checkoutEvent('evt_1', 'cs_test_release001'));
  s.key = await licenseKeyFor(s.env.LICENSE_KEY_SECRET, 'cs_test_release001');
  s.get = (path, headers = {}) => handle(new Request(new URL(path, 'https://licence.example'), { headers }), s.env, s.deps);
  s.list = async (key) => { const r = await handle(post('/api/download', JSON.stringify({ key })), s.env, s.deps); return { status: r.status, body: await r.json() }; };
  return s;
}

test('the newest version: a signed text the plug-ins accept; nothing published yet = 404; a damaged release file is never signed', async () => {
  const s = await releaseSetup();
  const r = await s.get('/api/latest');
  assert.equal(r.status, 200);
  assert.equal(r.headers.get('access-control-allow-origin'), '*');
  const text = await r.text();
  assert.match(text, /^SW-UPDATE 1\nkey=1\nversion=1\.2\.0\ndate=2026-12-22\nsig=[A-Za-z0-9+/]{86}==\n$/);
  if (process.env.SW_LICENSE_TOOL) {
    const dir = mkdtempSync(join(tmpdir(), 'swu-'));
    try {
      writeFileSync(join(dir, 'u'), text);
      assert.equal(execFileSync(process.env.SW_LICENSE_TOOL, ['verify-update', toHex(s.publicRaw), '1', join(dir, 'u')]).toString().trim(), '1.2.0 2026-12-22');
    } finally { rmSync(dir, { recursive: true, force: true }); }
  }
  s.deps.files = new MemoryFiles({});
  assert.equal((await s.get('/api/latest')).status, 404);
  for (const bad of ['{', '{}', { ...RELEASE, version: '1.2' }, { ...RELEASE, date: '1.2.0\nkey=9' }, { ...RELEASE, files: [{ ...RELEASE.files[0], name: '../../secret.txt' }] },
    { ...RELEASE, files: [{ ...RELEASE.files[0], sha256: 'x' }] }, { ...RELEASE, files: [] }]) {
    const b = await releaseSetup(bad);
    assert.equal((await b.get('/api/latest')).status, 500, JSON.stringify(bad));
  }
});

test('downloads: only with a licence key that was not refunded; the links end after an hour and cannot be changed', async () => {
  const s = await releaseSetup();
  assert.equal((await s.list('SWL-00000-00000-00000-00000')).status, 404);
  assert.equal((await s.list('hello')).status, 400);
  const l = await s.list(s.key);
  assert.equal(l.status, 200);
  assert.equal(l.body.version, '1.2.0');
  assert.deepEqual(l.body.files.map(({ url, ...f }) => f), RELEASE.files);
  const u = new URL(l.body.files[0].url);
  assert.equal(u.origin, 'https://licence.example');
  assert.ok(!u.href.includes(s.key));
  const r = await s.get(u.href);
  assert.equal(r.status, 200);
  assert.equal(await r.text(), '0123456789');
  assert.equal(r.headers.get('content-length'), '10');
  assert.match(r.headers.get('content-disposition'), /attachment; filename="SW-AUDIO-1\.2\.0\.dmg"/);
  // changed: another file, a later end, no signature
  const other = new URL(u); other.pathname = '/download/1.2.0/SW-AUDIO-1.2.0.zip';
  const later = new URL(u); later.searchParams.set('e', String(NOW + 999999));
  for (const bad of [other.href, later.href, u.origin + u.pathname, u.origin + '/download/1.2.0/..%2F..%2Fsecret.txt' + u.search]) assert.equal((await s.get(bad)).status, 403, bad);
  // published but missing in the bucket
  assert.equal((await s.get(l.body.files[1].url)).status, 404);
  s.deps.now = () => NOW + 3601;
  assert.equal((await s.get(u.href)).status, 403);
  s.deps.now = () => NOW;
  await s.store.markRefunded('pi_cs_test_release001');
  assert.equal((await s.list(s.key)).status, 403);
});

test('the download page the plug-ins open: a key gives the links; a refunded key or one for another app does not', async () => {
  const s = await releaseSetup();
  const form = async (key) => { const r = await handle(new Request('https://licence.example/download', { method: 'POST', headers: { 'content-type': 'application/x-www-form-urlencoded' }, body: new URLSearchParams({ key }).toString() }), s.env, s.deps); return { status: r.status, text: await r.text() }; };
  const empty = await s.get('/download');
  assert.equal(empty.status, 200);
  assert.match(await empty.text(), /<form method="post" action="\/download">/);
  const good = await form(s.key);
  assert.equal(good.status, 200);
  assert.match(good.text, /1\.2\.0（2026-12-22）/);
  const link = /href="(https:\/\/licence\.example\/download\/1\.2\.0\/SW-AUDIO-1\.2\.0\.dmg[^"]*)"/.exec(good.text);
  assert.ok(link);
  assert.equal((await s.get(link[1].replaceAll('&amp;', '&'))).status, 200);
  assert.ok(!good.text.includes(s.key));
  assert.equal((await form('<script>alert(1)</script>')).status, 400);
  assert.equal((await form('SWL-00000-00000-00000-00000')).status, 404);
  const l = await s.store.licenseBySession('cs_test_release001'), products = l.products;
  l.products = 'sample-app';
  assert.equal((await form(s.key)).status, 403);
  assert.equal((await s.list(s.key)).body.code, 'product');
  for (const p of ['sample-app,eq01', 'live', 'all']) { l.products = p; assert.equal((await form(s.key)).status, 200, p); }
  l.products = products;
  s.deps.files = new MemoryFiles({});
  assert.equal((await form(s.key)).status, 404);
  s.deps.files = null;
  await s.store.markRefunded('pi_cs_test_release001');
  assert.equal((await form(s.key)).status, 403);
});

test('the form for a computer without the internet takes the code as the screen shows it (in groups)', async () => {
  const s = await releaseSetup(), code = '0a1b2c3d'.repeat(8);
  const r = await handle(new Request('https://licence.example/activate', { method: 'POST', body: new URLSearchParams({ key: s.key, machine: ` ${code.toUpperCase().replace(/(.{8})/g, '$1 ')}` }).toString() }), s.env, s.deps);
  assert.equal(r.status, 200);
  assert.match(await r.text(), new RegExp(`\nmachine=${code}\n`));
  const pattern = /name="machine"[^>]* pattern="([^"]+)"/.exec(await (await s.get('/activate')).text())[1];
  for (const [text, good] of [[code, true], [code.replace(/(.{8})/g, '$1 '), true], [code.slice(1), false], [code + '0', false]]) assert.equal(new RegExp(`^(?:${pattern})$`, 'v').test(text), good, text);
});

test('a broken-off download goes on where it stopped (one byte range)', async () => {
  const s = await releaseSetup();
  const u = (await s.list(s.key)).body.files[0].url;
  for (const [range, body, cr] of [['bytes=4-', '456789', 'bytes 4-9/10'], ['bytes=2-3', '23', 'bytes 2-3/10'], ['bytes=-3', '789', 'bytes 7-9/10'], ['bytes=8-99', '89', 'bytes 8-9/10']]) {
    const r = await s.get(u, { Range: range });
    assert.equal(r.status, 206, range);
    assert.equal(await r.text(), body);
    assert.equal(r.headers.get('content-range'), cr);
    assert.equal(r.headers.get('content-length'), String(body.length));
  }
  for (const range of ['bytes=10-', 'bytes=-0']) {
    const r = await s.get(u, { Range: range });
    assert.equal(r.status, 416, range);
    assert.equal(r.headers.get('content-range'), 'bytes */10');
  }
  for (const range of ['bytes=0-1,3-4', 'lines=1-2', 'bytes=5-2']) assert.equal((await s.get(u, { Range: range })).status, 200, range);
});

// ---- the server shared with other apps (INTEGRATION.md)
test('an app that names its product: a key for something else is refused and takes no place', async () => {
  const s = await setup(['studio']);
  await webhook(s, checkoutEvent('evt_1', 'cs_test_shared0001'));
  const key = await licenseKeyFor(s.env.LICENSE_KEY_SECRET, 'cs_test_shared0001');
  const r = await activate(s, key, MACHINE('a'), 'model600');
  assert.equal(r.status, 403);
  assert.equal(r.body.code, 'product');
  assert.deepEqual(await s.store.activations(s.store.licenses[0].id), []);
  assert.equal((await activate(s, key, MACHINE('a'), 'Not A Product')).status, 400);
  assert.equal((await activate(s, key, MACHINE('a'), 'studio')).status, 200);
  assert.equal((await activate(s, key, MACHINE('b'))).status, 200);   // the SW AUDIO plug-ins do not name one
});

// D1 over a real SQLite with the delay of a network: every statement is atomic, the time between two is not
const sqlite = await import('node:sqlite').catch(() => null);   // Node 22.5+
async function slowD1() {
  const { DatabaseSync } = sqlite;
  const db = new DatabaseSync(':memory:');
  db.exec(readFileSync(new URL('../schema.sql', import.meta.url), 'utf8'));
  const wait = () => new Promise((r) => setTimeout(r, 5));
  const bound = (st, args) => ({
    bind: (...a) => bound(st, a),
    run: async () => { await wait(); return { meta: { changes: Number(st.run(...args).changes) } }; },
    first: async () => { await wait(); return st.get(...args) ?? null; },
    all: async () => { await wait(); return { results: st.all(...args) }; },
  });
  return { prepare: (q) => bound(db.prepare(q), []) };
}
test('computers activated at the same moment never take more places than the licence has', { skip: !sqlite && 'needs node:sqlite (Node 22.5+)' }, async () => {
  const s = await setup(['model600']);
  s.store = s.deps.store = new D1Store(await slowD1());
  await webhook(s, checkoutEvent('evt_1', 'cs_test_race000001'));
  const key = await licenseKeyFor(s.env.LICENSE_KEY_SECRET, 'cs_test_race000001');
  const all = await Promise.all(['a', 'b', 'c', 'd', 'e', 'f'].map((c) => activate(s, key, MACHINE(c), 'model600')));
  assert.deepEqual(all.map((r) => r.status).sort(), [200, 200, 200, 409, 409, 409]);
  const l = await s.store.licenseBySession('cs_test_race000001');
  const active = await s.store.activations(l.id);
  assert.equal(active.length, 3);
  assert.equal((await activate(s, key, active[0], 'model600')).status, 200);   // full, but this computer has its place
});

test('the example client for other apps: activates, accepts its own licence and refuses every other', async () => {
  const s = await setup(['model600']);
  await webhook(s, checkoutEvent('evt_1', 'cs_test_client0001'));
  const key = await licenseKeyFor(s.env.LICENSE_KEY_SECRET, 'cs_test_client0001');
  const send = (r) => handle(r, s.env, s.deps);
  const app = { product: 'model600', major: 1, machine: MACHINE('a'), publicKeys: { 1: toHex(s.publicRaw) } };
  const { license } = await client.activate('https://licence.example', { key, ...app }, send);
  const status = async (text, over = {}) => (await client.checkLicense(text, { ...app, ...over })).status;
  assert.equal(await status(license), 'valid');
  assert.equal(await status(license.replace(/\n/g, '\r\n')), 'valid');   // a file that went through Windows line ends
  assert.equal(await status(license.replace('product=model600', 'product=model601')), 'bad_signature');
  assert.equal(await status(license.replace('major=1', 'major=9')), 'bad_signature');
  assert.equal(await status(`${license}x=1\n`), 'not_a_license');
  assert.equal(await status(license, { product: 'other-app' }), 'wrong_product');
  assert.equal(await status(license, { major: 2 }), 'newer_major');
  assert.equal(await status(license, { machine: MACHINE('b') }), 'wrong_machine');
  assert.equal(await status(license, { publicKeys: {} }), 'unknown_key');
  for (const bad of ['', 'SW-LICENSE 1\n', 'x'.repeat(9000), undefined]) assert.equal(await status(bad), 'not_a_license');
  assert.deepEqual(await client.activate('https://licence.example', { key, ...app, product: 'other-app' }, send), { code: 'product' });
  assert.deepEqual(await client.activate('https://licence.example', { key, ...app }, async () => { throw new Error('no network'); }), { code: 'offline' });
});

test('the sample licence printed in INTEGRATION.md checks out (other languages are tried against it)', async () => {
  const doc = readFileSync(new URL('../INTEGRATION.md', import.meta.url), 'utf8');
  const text = /```text\n(SW-LICENSE 1\n[^`]*)```/.exec(doc)[1];
  const hex = /公開鍵（番号 1）：`([0-9a-f]{64})`/.exec(doc)[1];
  const app = { product: 'sample-app', major: 1, machine: MACHINE('a'), publicKeys: { 1: hex } };
  assert.equal((await client.checkLicense(text, app)).status, 'valid');
  if (process.env.SW_LICENSE_TOOL) {
    const dir = mkdtempSync(join(tmpdir(), 'swd-'));
    try {
      writeFileSync(join(dir, 'a'), text);
      assert.equal(execFileSync(process.env.SW_LICENSE_TOOL, ['verify', hex, '1', join(dir, 'a'), 'sample-app', '1', MACHINE('a')]).toString().trim(), 'licensed');
    } finally { rmSync(dir, { recursive: true, force: true }); }
  }
});
