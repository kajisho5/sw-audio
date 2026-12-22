# 現状と検証の履歴

2026-12-22 に CLAUDE.md から移した（v0.16.0 時点の記録）。

## 現状

現状は v0.16.0：132 製品が完成（単体テスト 1675 件（1656 件までは ASan・UBSan でも全合格、そのあとの追加分は関連テストだけ ASan 確認）。clap-validator・Steinberg VST3 validator とも Linux で全製品不合格 0。ThreadSanitizer のストレス試験（音声スレッド・窓のスレッド・ホストのメインスレッドを同時に）で全製品 0 件。GitHub Actions は run 191（485e6bf。Linux の画面まで）まで Windows・macOS（auval の aumf を含む）・Linux の全ジョブ（`race` ジョブを含む）で成功。途中の失敗はどれも直した：run 173 は macOS の ARM で SW Link の参照スペクトルの読み出しが混ざる不具合〔シーケンスロックのフェンス〕、run 174・175 は試験の作り〔書き手が動き出す前に試行が終わる／待つ長さをブロック数で固定していて 96 kHz では半分の時間になった：秒で決める〕と、調査中に見つけた readKey の別の不具合〔同じ製品の止まったスロットが 2 つあると鍵を読み続ける〕、run 180・182 は GCC 11 の TSan の誤検出〔`pthread_cond_clockwait`〕。run 186 は SW Link v5（出力ラウドネス・トラック名と種別の共有）・VO05 の Music from・LV29 の Interp from を含み、run 188 は拡大縮小、run 191 は Linux の画面（ランナーで X11 ホスト試験と TSan が通った）を含む。画面（UI）は全製品にデザインを載せ、中央の表示も大半が動く（残りと未実装の共通機能は `docs/tasks.md`。実機の DAW でしか確かめられないことは `docs/real_host_checklist.md`）。MIDI 入力（MD05・CR04・VO03・LV25）、共通機能の Low lat（仕様書が定める 11 製品すべて）・オーバーサンプリング（21 製品）・Unit A/B/C（42 製品）、SW Link の最初の部分は実装済み。ウィンドウの拡大縮小（デザインの「100%」チップ・縁のドラッグ。`plugin/clap/gui_zoom.hpp`）も実装済み。Linux の画面（別プロセスの WebKitGTK：`plugin/clap/gui_x11*.{hpp,cpp}`、README「Linux の画面」）も実装済み。残りは RS02（学習済みモデルが要る・保留）など（`docs/tasks.md`）。IN01〜IN06 の楽器プラグインは作らない（依頼者の決定）。

## 次にやること

`docs/tasks.md` の項目。進化機能（学習・解析のボタン）は仕様書にあるものをすべて実装済み（EQ02・EQ05・EQ07・DY04・DY10・CS02・CS03・CS04・RV08・MS07 など）。残りは、**実機の DAW と Web ビューでの確認（依頼者の実機待ち。`docs/real_host_checklist.md`）**、ホストのトラック名・SW Link の残り（済：EQ05 Match の参照元に UT03、LV05 の Key に別のインスタンス。LO03 の Bass 役が Kick 役の LO03 を鍵にする〔Role を登録簿の tag に〕。VO05 の Music from・LV29 の Interp from〔SW Link のチップから選ぶ。登録簿の版 5＝各インスタンスの出力ラウドネスとトラック名・種別〕。LV15・LV11 は `sw/link.hpp` の代用。残りは LV27・LV17 のシーン連動：受け取る側が何を呼び出すか〔プリセット番号の意味〕が決まっていない。README「SW Link の残り」に提案）。MT05 の 0 VU 基準の共有は済・OBS 連携（LV27）、RS02（学習済みモデルが要る・保留）。拡大縮小と Linux の画面は実機の DAW の確認待ち（`docs/real_host_checklist.md` の 1-8〜1-12）。
