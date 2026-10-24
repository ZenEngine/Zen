# 無人実行(Unattended mode)

テスト・CI・自動開発ループのように画面の前に人がいない実行で、**窓で止まらず、失敗は非ゼロ終了で返し、
原因を追える証拠(stderr のスタック・ダンプ)を残す**ための約束。

## 1. 有効化
- テスト exe は `main` の冒頭で `EnableUnattendedMode()`(`ZnCore/Misc/Unattended.h`)。Zen-Entry は `--unattended`。
- プロセス単位で、一度有効にしたら戻さない。デバッガ接続時の assert → Break は変えない(人が見ている)。
- CRT はバイナリごとに静的リンクなので、CRT の設定(`_set_abort_behavior`・`_CrtSetReportMode`)は各バイナリが
  `ZEN_IMPLEMENT_MODULE` / `ZEN_IMPLEMENT_APPLICATION` 経由で登録した関数が行う(手書きしない)。

## 2. 何がどうなるか
| 事象 | 窓 | 終了コード | stderr |
|---|---|---|---|
| `ZEN_CHECK` などの失敗 | なし | 3(abort) | 式・メッセージ・場所・解決済みスタック |
| `abort()` / スレッドから抜けた C++ 例外 | なし | 3 | (CRT のメッセージは出さない) |
| 未処理の SEH 例外(アクセス違反・スタックオーバーフロー等) | なし | 例外コード | 例外コード・アクセス先・生アドレス・解決済みスタック・ミニダンプの場所 |
| `__fastfail`(/GS・STL の検査・CRT の invalid parameter) | なし | 0xC0000409 | なし(フィルタを通らない) |
| `_ASSERTE`(Debug CRT) | なし | 続行 | CRT のメッセージ |
| DLL 不在などの OS のハードエラー | なし(`SetErrorMode`) | ローダーの失敗 | — |

## 3. 未処理例外ハンドラ(`WindowsCrashHandler.cpp`)
- 無人実行を有効にしたとき(デバッガ非接続)に `SetUnhandledExceptionFilter` で入れる。
- 報告は**起動時に作っておいた報告スレッド**が行い、落ちたスレッドは合図して待つだけ。スタックが尽きている
  (スタックオーバーフロー)・ローダーロックを持っている(新しいスレッドを作れない)場合に備える。待ちの上限は 120 秒。
- 出す順番: 例外コード → 生アドレス(ローダーロック・DbgHelp を使わない)→ ミニダンプ → シンボル解決したスタック。
  後段で止まっても前段は残る。落ちたスレッドがローダーロックを持っていると後段(モジュール名の解決)は待ちの上限まで止まる。
- 巻き戻しは落ちた時点の `CONTEXT` から `RtlVirtualUnwind`(DbgHelp 不要)。途中で壊れたスタックに当たっても取れた所までは出す。
- ミニダンプは起動引数 `--crash-dump-dir=<dir>` があるときだけ `<dir>\<exe名>-<pid>.dmp`(環境変数は使わない。AGENTS.md §7。プロセスの中から決めるときは `PlatformMisc::SetCrashDumpDirectory`)。
  - 例外ストリーム(例外コード・スレッド・CONTEXT)付きなので、デバッガの `.ecxr` で落ちた所が出る。
  - `MiniDumpWriteDump` は DbgHelp の共通ロック(`WindowsStackWalk::TryLockDbgHelp`)の下で呼ぶ。取れなければ諦めて理由を出す。
  - 要求されて書けなかったときは `[crash] ミニダンプを書けない: <理由>` を出す(未指定と区別する)。
- 同時に複数のスレッドが落ちたら、最初の 1 本だけ報告し、他は報告の終わりを待つ。
- **制限**: Tracy はプロファイラが接続した時点で自分のフィルタに差し替え、前のフィルタへ回さない。接続中のクラッシュは
  Tracy が受け、このハンドラは呼ばれない(無人実行で Tracy を繋ぐ運用はしない)。

## 4. 外側の監視(`Verify.ps1`・RenderCheck)
- `Verify.ps1` はテスト exe ごとに `--crash-dump-dir=Saved\Verify\<日時>\<exe名>.crash` を渡し、`CRASH(0x...)` のとき場所を出す。
  (death test の子が意図的に落ちて書くダンプもここに入るが、PASS なら見ない)
- タイムアウト(ハング)は `Verify.ps1` が cdb の非侵襲アタッチで全スレッドのスタックとミニダンプを取ってから落とす。
- RenderCheck は撮影ごとに `--crash-dump-dir` を渡し、Zen-Entry のクラッシュをダンプの場所付きで失敗にする。
- 自己検証: `.\Verify.ps1 -SelfTest`(`UnattendedDeathTest.*` とハング監視)。Zen-Entry では開発用コマンド `debug.crash av|abort|check`。
