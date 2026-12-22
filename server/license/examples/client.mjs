// 共通ライセンスサーバーを使うアプリの見本（Node 20 以上。依存なし）。説明は ../INTEGRATION.md。
// 製品コードと公開鍵はアプリに埋め込む。秘密鍵はサーバーだけが持つ。
const enc = new TextEncoder();
const MAX_BYTES = 8192;
const fromB64 = (s) => Uint8Array.from(atob(s), (c) => c.charCodeAt(0));
const fromHex = (s) => Uint8Array.from(s.match(/../g), (h) => parseInt(h, 16));

// ライセンスファイルを確かめる（通信なし）。publicKeys は { 鍵の番号: 公開鍵の 16 進 64 桁 }。
// 戻り値：{ status, license }。status が 'valid' のときだけ機能を開ける
export async function checkLicense(text, { product, major, machine, publicKeys }) {
  if (typeof text !== 'string' || text.length > MAX_BYTES || text.includes('\0')) return { status: 'not_a_license' };
  const t = text.replace(/\r/g, '').replace(/[\n \t]+$/, '');
  const cut = t.lastIndexOf('\n') + 1;
  const signed = t.slice(0, cut), last = t.slice(cut);
  if (!signed.startsWith('SW-LICENSE 1\n') || !/^sig=[A-Za-z0-9+/]{86}==$/.test(last)) return { status: 'not_a_license' };
  const f = Object.create(null);
  for (const line of signed.trimEnd().split('\n').slice(1)) {
    const i = line.indexOf('=');
    if (i < 1 || line.slice(0, i) in f) return { status: 'not_a_license' };   // 同じ項目が 2 つあるものも断る
    f[line.slice(0, i)] = line.slice(i + 1);
  }
  if (!f.product || !/^\d{1,4}$/.test(f.key ?? '') || !/^\d{1,3}$/.test(f.major ?? '')) return { status: 'not_a_license' };
  const hex = publicKeys[Number(f.key)];
  if (!hex) return { status: 'unknown_key' };
  const pk = await crypto.subtle.importKey('raw', fromHex(hex), { name: 'Ed25519' }, false, ['verify']);
  if (!(await crypto.subtle.verify({ name: 'Ed25519' }, pk, fromB64(last.slice(4)), enc.encode(signed)))) return { status: 'bad_signature' };
  // ここから先の項目は、署名が正しいので信用してよい
  const license = { id: f.license, products: f.product.split(','), major: Number(f.major), machine: f.machine, issued: f.issued };
  if (!license.products.includes(product)) return { status: 'wrong_product', license };
  if (major > license.major) return { status: 'newer_major', license };
  if (license.machine && license.machine !== machine) return { status: 'wrong_machine', license };
  return { status: 'valid', license };
}

// 有効化。成功したら { license: ライセンスファイルの中身, active, max }、失敗したら { code, active?, max? }（INTEGRATION.md の表）。
// 受け取った中身は checkLicense で確かめてから保存する
export async function activate(server, { key, machine, product }, fetcher = fetch) {
  let r;
  try {
    r = await fetcher(new Request(`${server}/api/activate`, {
      method: 'POST', headers: { 'Content-Type': 'application/json' }, body: JSON.stringify({ key, machine, product }), signal: AbortSignal.timeout(15000),
    }));
  } catch { return { code: 'offline' }; }
  const j = await r.json().catch(() => ({}));
  if (r.ok && typeof j.license === 'string') return { license: j.license, active: j.active, max: j.max };
  return j.code === 'max' ? { code: j.code, active: j.active, max: j.max } : { code: j.code ?? 'server' };
}
