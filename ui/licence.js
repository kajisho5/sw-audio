/* The licence and update part of the bottom strip (left end) and its two boxes. Design: docs/design/license_update_central.md, docs/design/license_screens/.
   What decides anything (is this licence good, is that version newer) is in the plug-in (plugin/clap/gui_license.hpp); this shows its answer and talks to the server.
   SWLICENCE.attach(strip, bridge, product): bridge.call('licinfo' ...), bridge.onLicence(cb). Without onLicence, or in a build that does not check licences (state "off"), nothing is shown. */
(function (global) {
  const T = {
    ja: {
      trial: '体験中 — 有効化する', trialS: '体験中', ok: '有効化済み', okS: '有効', out: v => v + ' が出ています', outS: '新', title: 'ライセンス', close: '閉じる',
      stTrial: '体験中です。60 秒ごとに 3 秒の無音が入ります。', stOk: 'このパソコンで有効化されています。', key: 'ライセンスキー', go: '有効化する', busy: '有効化しています…', file: 'ライセンスファイルを読み込む',
      covers: (p, m) => '対象：' + p + '（' + m + '.x の更新はすべて無料）', all: 'すべての製品', used: (a, m) => '有効化したパソコン：' + a + ' / ' + m + ' 台', list: 'パソコンの一覧を開く',
      code: 'このパソコンのコード', copy: 'コピー', copied: 'コピーしました', noCode: 'このパソコンの番号を読み取れません。', upd: '新しいバージョンを 1 日 1 回確認する',
      now: v => 'いま使っているのは ' + v + ' です。更新は無料です。', dl: 'ダウンロードページを開く', skip: '今回は知らせない',
      e: {
        input: 'キーの形が正しくありません。SWL- で始まるキーを、そのまま貼り付けてください。', not_found: 'このキーは見つかりません。打ち間違いがないか確かめてください。', refunded: 'このキーは返金済みのため使えません。',
        max: m => 'このキーは ' + m + ' 台で使用中です。使わなくなったパソコンを解除すると、ここで使えます。', product: 'このライセンスは別の製品用です。この製品では使えません。', major: 'このライセンスは前のバージョン用です。このバージョンでは使えません。',
        machine: '別のパソコン用のライセンスファイルです。このパソコンのコードで作り直してください。', unknown: 'このプラグインが知らない鍵のライセンスです。プラグインを最新のバージョンに更新してください。', bad: 'ライセンスファイルではないか、内容が壊れています。もう一度作り直してください。',
        save: '有効化はできましたが、このパソコンに保存できませんでした。ディスクの空きと書き込みの権限を確かめて、もう一度押してください。', saveSet: '設定を保存できませんでした。ディスクの空きと書き込みの権限を確かめてください。', browser: s => 'ブラウザを開けませんでした。このアドレスを開いてください：' + s,
        net: s => 'サーバーにつながりません。ネットのないパソコンでは、別のパソコンで ' + s + '/activate を開き、右のコードを入れてできたファイルを読み込んでください。', server: 'サーバーで問題が起きました。少し待ってから、もう一度押してください。'
      }
    },
    en: {
      trial: 'Trial — activate', trialS: 'Trial', ok: 'Activated', okS: 'Active', out: v => v + ' is available', outS: 'New', title: 'License', close: 'Close',
      stTrial: 'Trial: 3 seconds of silence every 60 seconds.', stOk: 'Activated on this computer.', key: 'License key', go: 'Activate', busy: 'Activating…', file: 'Load license file',
      covers: (p, m) => 'Covers ' + p + ' (all ' + m + '.x updates are free)', all: 'all products', used: (a, m) => 'Active on ' + a + ' of ' + m + ' computers', list: 'Open list of computers',
      code: 'This computer’s code', copy: 'Copy', copied: 'Copied', noCode: 'This computer’s ID cannot be read.', upd: 'Check for new versions once a day',
      now: v => 'You are using ' + v + '. The update is free.', dl: 'Open download page', skip: 'Skip this version',
      e: {
        input: 'That is not a license key. Paste the whole key, starting with SWL-.', not_found: 'This key was not found. Check it for typing mistakes.', refunded: 'This key was refunded and can no longer be used.',
        max: m => 'This key is in use on ' + m + ' computers. Free one you no longer use, then activate here.', product: 'This license is for another product and does not work here.', major: 'This license is for an earlier version and does not cover this one.',
        machine: 'This license file is for another computer. Make a new one with this computer’s code.', unknown: 'This plug-in does not know the key of this license. Update the plug-in to the newest version.', bad: 'This is not a license file, or it is damaged. Make a new one.',
        save: 'Activated, but the license could not be saved on this computer. Check disk space and write permission, then try again.', saveSet: 'The setting could not be saved. Check disk space and write permission.', browser: s => 'The browser could not be opened. Open this address: ' + s,
        net: s => 'The server cannot be reached. If this computer is offline, open ' + s + '/activate on another one, enter the code shown here, and load the file it makes.', server: 'Something went wrong on the server. Wait a moment, then try again.'
      }
    }
  };
  const CSS = '.lic{display:flex;gap:14px;align-items:center;margin-right:auto;font:500 13px/20px "Barlow Condensed","Noto Sans JP","Hiragino Sans","Yu Gothic UI",sans-serif;white-space:nowrap}'
    + '.lic-c{display:flex;gap:6px;align-items:center;height:20px;padding:0;border:0;background:none;color:#cacaca;font:inherit;letter-spacing:.03em;cursor:pointer}.lic-c:hover{color:#fff}.lic-c i{width:7px;height:7px;border-radius:50%}'
    + '.lic-c:focus-visible,.lic-w :focus-visible{outline:2px solid #9cc0ff;outline-offset:2px}'
    + '.lic-w,.lic-w *{box-sizing:border-box;min-width:0}.lic-w{color:#f0f0f0;font:14px/1.55 "Noto Sans JP","Hiragino Sans","Yu Gothic UI",system-ui,sans-serif;text-align:left;text-transform:none;letter-spacing:normal}.lic-w p{margin:0}'
    + '.lic-d{position:absolute;inset:0 0 22px;z-index:10000;display:flex;padding:10px;overflow:auto;background:rgba(5,5,6,.74)}'
    + '.lic-b{width:700px;max-width:100%;margin:auto;background:#17181b;border:1px solid #3a3c42;border-radius:8px;box-shadow:0 18px 50px #000}'
    + '.lic-b header{display:flex;align-items:center;justify-content:space-between;padding:10px 10px 10px 20px;border-bottom:1px solid #2f3136}.lic-b header b{font-size:16px}.lic-b .lq-x{flex:none;width:32px;height:32px;border:0;background:none;color:inherit;font:20px/1 sans-serif;cursor:pointer}'
    + '.lic-b .lq-c{display:grid;grid-template-columns:1.25fr 1fr;gap:24px;padding:16px 20px 18px}.lic-n .lq-c{grid-template-columns:1fr;gap:18px}.lic-b label.lq-h,.lic-b .lq-h{display:block;font-weight:500;margin-bottom:4px}'
    + '.lic-f{width:100%;height:38px;padding:0 10px;border:1px solid #4a4d55;border-radius:5px;background:#08090a;color:inherit;font:14px "Space Mono",monospace}.lic-f::placeholder{color:#8e8e8e;opacity:1}.lic-n .lic-f{font-size:12px}'
    + '.lic-w .lq-b{min-height:38px;padding:5px 16px;border-radius:5px;border:1px solid #4a4d55;background:#222327;color:inherit;font:inherit;cursor:pointer}.lic-w .lq-b:hover{border-color:#8e8e8e}.lic-w .lq-b.lq-go{background:#2f6fd0;border-color:#2f6fd0;color:#fff;font-weight:700}.lic-w .lq-b:disabled{opacity:.6;cursor:default}'
    + '.lic-w .lq-row{display:flex;gap:8px;margin-top:10px;flex-wrap:wrap}.lic-w .lq-st{display:flex;gap:8px;align-items:baseline;margin:0 0 12px}.lic-w .lq-st i{flex:none;width:9px;height:9px;border-radius:50%}.lic-w .lq-msg{margin:10px 0 0;color:#ffd890;overflow-wrap:anywhere;user-select:text;-webkit-user-select:text}.lic-w .lq-msg:empty{display:none}'
    + '.lic-w .lq-code{font:12px/1.5 "Space Mono",monospace;color:#cacaca;overflow-wrap:anywhere;background:#08090a;border-radius:5px;padding:7px 9px;margin-bottom:8px;user-select:text;-webkit-user-select:text}'
    + '.lic-w .lq-sw{display:flex;gap:10px;align-items:center;padding:10px 20px;border-top:1px solid #2f3136;cursor:pointer}.lic-w .lq-sw input{appearance:none;-webkit-appearance:none;width:36px;height:20px;border-radius:10px;background:#5a5c63;position:relative;margin:0;flex:none;cursor:pointer}.lic-w .lq-sw input::after{content:"";position:absolute;top:3px;bottom:3px;left:3px;width:14px;border-radius:50%;background:#fff}.lic-w .lq-sw input:checked{background:#3b7fe6}.lic-w .lq-sw input:checked::after{left:19px}'
    + '.lic-p{position:absolute;left:10px;bottom:28px;z-index:10000;width:390px;max-width:calc(100% - 20px);background:#17181b;border:1px solid #3a3c42;border-radius:8px;padding:14px 16px;box-shadow:0 12px 36px #000}.lic-p p{margin:4px 0 0}';
  const el = (tag, cls, text) => { const e = document.createElement(tag); if (cls) e.className = cls; if (text !== undefined) e.textContent = text; return e; };

  function attach(strip, bridge, prod) {
    if (!bridge.onLicence) return null;
    const t = /^ja\b/i.test(global.navigator.language || '') ? T.ja : T.en, short = strip.clientWidth < 480;
    const st = el('style'); st.textContent = CSS; const box = el('span', 'lic'); strip.prepend(box); strip.append(st);
    let s = null, win = null, pop = null, opener = null, places = null, msg = '', withList = false, busy = false, dead = false, waiting = '';   // waiting: the call whose result the person is waiting for
    const send = (n, a) => { waiting = n; bridge.call(n, a === undefined ? '' : a); };
    const layer = () => strip.parentNode;
    const button = (cls, text, fn) => { const b = el('button', cls, text); b.type = 'button'; b.onclick = fn; return b; };
    // the page's own shortcuts (undo, typing into a knob) stay out of the box; Escape closes it; Tab stays inside a dialog
    const keys = (node, close, trap) => { node.addEventListener('keydown', e => { e.stopPropagation(); if (e.key === 'Escape' && !e.isComposing) { e.preventDefault(); close(); } else if (trap && e.key === 'Tab') { const f = [...node.querySelectorAll('button:not(:disabled),input:not([hidden])')], a = node.getRootNode().activeElement; if (e.shiftKey && a === f[0]) { e.preventDefault(); f[f.length - 1].focus(); } else if (!e.shiftKey && a === f[f.length - 1]) { e.preventDefault(); f[0].focus(); } } }); node.addEventListener('keyup', e => e.stopPropagation()); };
    const refocus = () => { const b = box.querySelector(opener === 'new' ? '[data-lic="new"]' : '[data-lic="state"]') || box.querySelector('button'); if (b) b.focus(); };
    const closeWin = () => { if (win) { win.remove(); win = null; msg = ''; withList = false; refocus(); } };
    const closePop = () => { if (pop) { pop.remove(); pop = null; refocus(); } };
    const say = (m, list) => { msg = m; withList = !!list; draw(); };

    function chips() {
      const had = box.contains(box.getRootNode().activeElement) ? box.getRootNode().activeElement.dataset.lic : null; box.textContent = '';
      if (!s || s.state === 'off') return;
      const chip = (id, color, long, brief, fn) => { const b = button('lic-c', '', fn), i = el('i'); i.style.background = color; b.append(i, short ? brief : long); b.dataset.lic = id; if (short) { b.title = long; b.setAttribute('aria-label', long); } box.append(b); if (had === id) b.focus(); };
      if (s.state === 'ok') chip('state', '#2bd14a', t.ok, t.okS, openWin); else chip('state', '#f0c93d', t.trial, t.trialS, openWin);
      if (s.newer) chip('new', '#9cc0ff', t.out(s.newer), t.outS, openPop);
    }
    const names = () => s.products.map(p => p === 'all' ? t.all : p.toUpperCase()).join('・');
    function openPop() {
      if (pop) { closePop(); return; }
      closeWin(); opener = 'new'; pop = el('div', 'lic-w lic-p'); pop.setAttribute('role', 'dialog'); pop.setAttribute('aria-label', t.out(s.newer));
      const row = el('div', 'lq-row'), m = el('p', 'lq-msg'); m.setAttribute('role', 'alert');
      const go = button('lq-b lq-go', t.dl, () => { send('licopen', 'download'); }); row.append(go, button('lq-b', t.skip, () => { send('updskip'); closePop(); }));
      pop.append(el('b', '', t.out(s.newer)), el('p', '', t.now(s.version)), row, m); keys(pop, closePop, false); layer().append(pop); go.focus();
    }
    function openWin() {
      if (win) { closeWin(); return; }
      if (pop) { pop.remove(); pop = null; }
      opener = 'state'; win = el('div', 'lic-w lic-d'); win.addEventListener('click', e => { if (e.target === win) closeWin(); }); keys(win, closeWin, true); layer().append(win);
      if (!msg && s.state !== 'ok' && t.e[s.why]) msg = t.e[s.why];
      draw(true); send('licinfo');   // (another product's window may have put a licence in)
    }
    function draw(first) {
      if (!win) return;
      const root = win.getRootNode(), act = root.activeElement, keep = act && win.contains(act) ? act.dataset.k : null, old = win.querySelector('.lic-f'), typed = old ? old.value : '', sel = old && keep === 'key' ? [old.selectionStart, old.selectionEnd] : null, top = win.scrollTop; win.textContent = '';
      const b = el('div', 'lic-b' + (layer().clientWidth < 620 ? ' lic-n' : '')), h = el('header'), x = button('lq-x', '×', closeWin), c = el('div', 'lq-c'), l = el('div'), r = el('div'), on = s.state === 'ok', title = t.title + ' — SW ' + prod.code + ' ' + prod.name.replace(/\s*進化版$/, '');
      b.setAttribute('role', 'dialog'); b.setAttribute('aria-modal', 'true'); b.setAttribute('aria-label', title); x.setAttribute('aria-label', t.close); x.dataset.k = 'x'; h.append(el('b', '', title), x);
      const p = el('p', 'lq-st'), dot = el('i'); dot.style.background = on ? '#2bd14a' : '#f0c93d'; p.append(dot, el('span', '', on ? t.stOk : t.stTrial)); l.append(p);
      const m = el('p', 'lq-msg', msg); m.setAttribute('role', 'alert'); const list = () => { const w = el('div', 'lq-row'), g = button('lq-b', t.list, () => send('licopen', 'manage')); g.dataset.k = 'list'; w.append(g); return w; };
      let focus = null;
      if (on) {
        l.append(el('p', '', t.covers(names(), s.major))); if (places) l.append(el('p', '', t.used(places[0], places[1]))); l.append(list(), m); focus = x;
      } else {
        const lab = el('label', 'lq-h', t.key), f = el('input', 'lic-f'), row = el('div', 'lq-row'), go = button('lq-b lq-go', busy ? t.busy : t.go, () => activate(f.value)), file = el('input'), pick = button('lq-b', t.file, () => file.click());
        f.id = 'lic-key'; lab.htmlFor = 'lic-key'; f.placeholder = 'SWL-XXXXX-XXXXX-XXXXX-XXXXX'; f.autocomplete = 'off'; f.spellcheck = false; f.maxLength = 100; f.value = typed; f.dataset.k = 'key'; go.dataset.k = 'go'; pick.dataset.k = 'pick'; f.readOnly = busy; go.disabled = pick.disabled = busy;
        f.addEventListener('keydown', e => { if (e.key === 'Enter' && !e.isComposing) activate(f.value); });
        file.type = 'file'; file.hidden = true; file.onchange = () => { const q = file.files[0]; if (!q) return; if (q.size > 8192) { say(t.e.bad); return; } q.text().then(install, () => say(t.e.bad)); };
        row.append(go, pick, file); l.append(lab, f, row, m); if (withList) l.append(list()); focus = f;
      }
      r.append(el('span', 'lq-h', t.code));
      if (s.machine) { const code = el('div', 'lq-code', s.machine.replace(/(.{8})(?=.)/g, '$1 ')), cp = button('lq-b', t.copy, () => copy(cp, code)); cp.dataset.k = 'copy'; r.append(code, cp); } else r.append(el('p', '', t.noCode));
      const sw = el('label', 'lq-sw'), u = el('input'); u.type = 'checkbox'; u.checked = s.updates; u.dataset.k = 'upd'; u.onchange = () => send('updset', u.checked ? '1' : '0'); sw.append(u, el('span', '', t.upd));
      c.append(l, r); b.append(h, c, sw); win.append(b); win.scrollTop = top;
      const back = keep && [...win.querySelectorAll('[data-k]')].find(e => e.dataset.k === keep && !e.disabled); if (back) { back.focus(); if (sel && back === focus) back.setSelectionRange(sel[0], sel[1]); } else if (first || keep) focus.focus();
    }
    function copy(b, code) {   // (the clipboard API is not there for a page without an address: the old way)
      const a = el('textarea'); a.value = s.machine; a.style.cssText = 'position:fixed;left:-999px'; win.append(a); a.select(); let done = false; try { done = document.execCommand('copy'); } catch (e) { /* not allowed: the code is selected instead */ } a.remove();
      if (done) { b.textContent = t.copied; setTimeout(() => { b.textContent = t.copy; }, 1500); b.focus(); } else { const g = global.getSelection(), q = document.createRange(); q.selectNodeContents(code); g.removeAllRanges(); g.addRange(q); }
    }
    const ask = async (path, opt) => { const c = new AbortController(), k = setTimeout(() => c.abort(), 20000); try { const r = await fetch(s.server + path, { ...opt, credentials: 'omit', cache: 'no-store', signal: c.signal }); return { status: r.status, text: await r.text() }; } finally { clearTimeout(k); } };
    const install = text => { send('licinstall', encodeURIComponent(text)); };
    async function activate(key) {
      if (busy) return;
      if (!key.trim()) { say(t.e.input); return; }
      if (!s.machine) { say(t.noCode); return; }
      busy = true; say(''); let r = null, j = null;
      try { r = await ask('/api/activate', { method: 'POST', headers: { 'Content-Type': 'application/json' }, body: JSON.stringify({ key: key.trim(), machine: s.machine }) }); } catch (e) { /* said below */ }
      if (r) try { j = JSON.parse(r.text); } catch (e) { /* not our server's answer: said below */ }
      busy = false; if (dead) return;
      if (r && r.status === 200 && j && typeof j.license === 'string') { places = Number.isInteger(j.active) && Number.isInteger(j.max) ? [j.active, j.max] : null; draw(); install(j.license); return; }
      if (!r) say(t.e.net(s.server)); else if (j && j.code === 'max') say(t.e.max(Number.isInteger(j.max) ? j.max : 3), true); else say(j && ['input', 'not_found', 'refunded', 'product'].includes(j.code) ? t.e[j.code] : t.e.server);
    }
    async function look() { try { const r = await ask('/api/latest'); if (!dead && r.status === 200 && r.text.length <= 4096) bridge.call('updtext', encodeURIComponent(r.text)); } catch (e) { /* no connection: nothing is said, tomorrow again */ } }
    bridge.onLicence(n => {
      const was = s, w = waiting; s = n; waiting = '';
      if (!was || was.state !== n.state || was.newer !== n.newer) chips();
      if (pop && !n.newer) { pop.remove(); pop = null; }
      if (n.result) {
        const k = n.result, m = k === 'ok' ? '' : k === 'browser' ? t.e.browser(n.server + (w === 'licopen' && pop ? '/download' : '/manage')) : k === 'save' && w === 'updset' ? t.e.saveSet : t.e[k] || t.e.bad;
        if (pop && !win) pop.querySelector('.lq-msg').textContent = m; else say(m);
      } else if (was && was.state !== n.state) say(''); else if (!was || was.updates !== n.updates || was.why !== n.why) draw();
      if (n.check && n.state !== 'off') look();
    });
    bridge.call('licinfo', '');
    // while in the trial: a licence that another product's window put in counts here too
    const timer = setInterval(() => { if (s && s.state === 'demo' && !busy && !waiting && document.visibilityState === 'visible') bridge.call('licinfo', ''); }, 10000);
    return { destroy() { dead = true; clearInterval(timer); } };
  }
  global.SWLICENCE = { attach };
})(typeof window !== 'undefined' ? window : globalThis);
