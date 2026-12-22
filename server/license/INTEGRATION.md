# 他のアプリから使う

SW AUDIO のライセンスサーバーは、SEVENTHWELL の有料デスクトップアプリで共通に使える。アプリごとにサーバーを作らず、製品コードを 1 つ決めてつなぐ。

状態（2026-12-22）：**未公開**。アドレスは `https://sw-audio.seventh-well.com` の予定。本番の公開鍵もまだない。

## 使えるアプリ

- **使える**：自分のサイトで売る Mac・Windows・Linux のアプリ、プラグイン。
- **使えない**：App Store で配るアプリ。ライセンスキーで機能を開けることが禁止されている（[App Review Guidelines 3.1.1](https://developer.apple.com/app-store/review/guidelines/#in-app-purchase)）。App 内課金を使う。

## 流れ

1. 購入者が Stripe で払うと、サーバーがキー（`SWL-XXXXX-XXXXX-XXXXX-XXXXX`）を発行する。
2. アプリが、キー・PC のコード・製品コードを送る（最初の 1 回だけ）。
3. サーバーが、署名したライセンスファイルを返す。1 本で 3 台まで。
4. アプリは、埋め込んだ公開鍵で署名を確かめて保存する。次からは通信しない。

## アプリを足す手順

1. 製品コードを決め、下の表に足す（この文書の PR）。英小文字・数字・ハイフンで 2〜32 文字。
2. Stripe の商品のメタデータ `sku` に製品コードを入れる。サーバーの変更は要らない。
3. アプリに、製品コード・公開鍵・サーバーのアドレスを埋め込む。
4. 有効化の画面と、署名の確認を作る（下の仕様と見本）。

| 製品コード | アプリ | 状態 |
| --- | --- | --- |
| `eq01`・`in07` など | SW AUDIO の各製品 | 組み込み済み |
| `studio`・`live`・`all` | SW AUDIO のまとめ売り。**他のアプリでは受け付けない** | 組み込み済み |
| `model600` | MODEL 600（OBS プラグイン） | 設計済み、承認待ち |

## 有効化：`POST /api/activate`

```json
{ "key": "SWL-XXXXX-XXXXX-XXXXX-XXXXX", "machine": "<16 進 64 桁>", "product": "model600" }
```

- `product` は必ず送る。別の製品のキーを入れたとき、台数を使わずに断れる（SW AUDIO のプラグインだけは送らない）。
- キーに打ち間違い検出用の桁はない。長さと使えない文字だけはアプリでも分かるが、あとはサーバーの `not_found` で分かる。
- 小文字、空白、`O`（→0）、`I`・`L`（→1）はサーバーが直す。
- 成功すると `{ "license": "<ライセンスファイルの中身>", "active": 1, "max": 3 }`。`active` は使用中の台数。同じ PC は何度でもよく、台数は増えない。

| HTTP | `code` | 意味 | 画面で伝えること |
| --- | --- | --- | --- |
| 400 | `input` | 形が違う | キーを確かめてもらう |
| 404 | `not_found` | ないキー | キーを確かめてもらう |
| 403 | `product` | 別の製品のキー | どのアプリのキーかを確かめてもらう |
| 403 | `refunded` | 返金済み | 問い合わせ先 |
| 409 | `max` | 3 台で使用中 | `/manage` で使わない PC を解除してもらう |
| 500 | なし | サーバーの問題 | 時間をおいて再試行 |

## 解除：`POST /api/deactivate`

`{ "key", "machine" }` を送ると `{ "removed": true, "remaining": 2 }` が返る。`remaining` は今年あと何回解除できるか（1 本につき 365 日で 3 回）。使い切ると 429 と `limit`。成功を確かめてから、手元のライセンスファイルを消す。ライセンスファイルにキーは入っていないので、解除ボタンを付けるアプリはキーも手元に保存しておく。

ブラウザで開くページもある：`/manage`（使用中の PC の一覧と解除）、`/activate`（ネットのない PC 用にファイルを作る）。

## PC のコード（`machine`）

OS の番号（Windows：`MachineGuid`、macOS：`IOPlatformUUID`、Linux：`/etc/machine-id`）を、元に戻せない形にした 16 進 64 桁。番号そのものは送らない。

計算は BLAKE2b-256（`SW AUDIO licence v1` ＋ NUL 1 バイト ＋ 番号）。C++ なら `sw::license::machineHash(kMachineSalt)`。複数のアプリをまとめて売るときは、この計算にそろえる（違うと同じ PC が 2 台と数えられる）。

## ライセンスファイルの確認

次のファイルは仕様の例で、見本の鍵で本当に署名してある。別の言語で作ったら、これが通ることを確かめる（製品 `sample-app`、バージョン 1、PC のコードは `a` が 64 個）。

公開鍵（番号 1）：`3eb685af90282b3ca7f86b18ec6109e9f7da4bfedcbdc1d8328eac6f4df16915`（見本用。製品には使わない）

```text
SW-LICENSE 1
key=1
product=sample-app
license=L-20261222-00000001
machine=aaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaa
issued=2026-12-22
major=1
sig=stAcbjK0xmfbcYRxLrhzIjK06NoAUMLYxV/4sHgIsxofUlV0duCkK7ByqBo7uCCPFcvsYf0m3tHoBnSAL/hiAQ==
```

1. 8 KiB を超えるもの、NUL を含むものは断る。`\r` と末尾の空行を取り除く。
2. 最後の行の `sig=` が署名（Base64）。その行より前の全バイト（最後の改行を含む）を、`key` の番号の公開鍵で Ed25519 で確かめる。
3. 署名が正しいときだけ、`product` に自分の製品コードがあること、`major` が自分のメジャーバージョン以上であること、`machine` がこの PC であることを確かめる。
4. 知らない項目は無視する（あとで足せるように）。

保存先は全アプリ共通：Windows `%APPDATA%\SEVENTHWELL\Licenses`、macOS `~/Library/Application Support/SEVENTHWELL/Licenses`、Linux `~/.local/share/SEVENTHWELL/Licenses`。ファイル名は `<license の値>.swlicense`。他のアプリのファイルもあるので、消したり書き換えたりしない。

## 見本のコード

- **JavaScript**（Electron など）：`examples/client.mjs`。有効化と確認。
- **C++**：`core/include/sw/license.hpp`、`core/src/license.cpp`、`core/third_party/monocypher/`。`check()` の `accepted` に自分の製品コードだけを渡す。

どちらも `test/server.test.js` でサーバーと通して確かめている。

## まだ共通で使えないもの

- **更新情報とダウンロード**（`/api/latest`、`/api/download`）は SW AUDIO 専用。他のアプリの更新には使わない。
- **メジャーバージョン**（`LICENSE_MAJOR`）と**台数**（`MAX_ACTIVATIONS`）は全製品で同じ値。
- **Stripe を通さないキー**（レビュー用など）を出す手段はない。
- 一度有効化した PC は、返金や解除のあともネットなしで動き続ける。
