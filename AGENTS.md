# Zen — エージェント共通ルール

Claude Code と Codex の両方がこのファイルを読む(Claude Code は `CLAUDE.md` から `@AGENTS.md` で取り込む)。
ここに書くのは「リポジトリの約束」だけ。個々の機能の設計の真実は `Docs/Design/*.md` にある。

## 0. 応答
- ユーザー向けの文章(進捗・報告・レビュー結果)は **日本語**。作業が長くなっても英語に切り替えない。
- コード中のコメントは周囲に合わせる(日本語)。

## 1. リポジトリの地図
| 場所 | 中身 |
|---|---|
| `Engine/Sources/<Module>/` | C++ ランタイム(Core / Rhi / RenderCore / Renderer / Engine / Entry …)。`Public/` と `Private/` |
| `Engine/Sources/<Module>Tests/` | GoogleTest のテスト exe(`Zen-<Module>Tests.exe`) |
| `Engine/Sources/Editor/` | エディタ(C# / .NET 10 / Avalonia / MVVM) |
| `Engine/Shaders/Private/` | Slang。`Passes/` = パスのエントリ、`ZnShaders/` = 共有モジュール(パス同士は import 不可) |
| `Engine/Plugins/` | プラグイン(`.zplugin`) |
| `.claude/skills/<name>/SKILL.md` | エージェント向けの手順書(正本。Claude Code はスキルとして読み、Codex はここを開く)。エディタ / ランタイムを外から操作して確かめるときは `zen-operations` を先に読む |
| `Docs/Design/` | **設計の真実**。挙動を変えるときは該当ドキュメントも更新する |
| `Samples/` | サンプルプロジェクト |

## 2. ビルドと検証(完了の定義)
- 一発検証: リポジトリルートで `.\Verify.ps1`(Sharpmake 再生成 → sln ビルド → 全テスト)。
  - `-SkipRegen` / `-SkipBuild` / `-SkipTests` / `-Filter <exe名の一部>` / `-Config Profile`
  - `-SelfTest`: 無人実行の自己検証(窓・クラッシュ・ハングで止まらないか)
  - `-TestTimeoutSec N`: テスト exe ごとの上限(既定 900 秒)。超過はスタック+ミニダンプを残して TIMEOUT
  - `-AllowGpuSkip`: GPU の無い環境だけ。既定はテスト exe へ `--require-gpu` を渡し「RHI デバイスが作れない」を失敗にする
  - 各テストの出力・ハング時の証拠は `Saved\Verify\<日時>\`
  - 先頭で **presubmit**(規約の機械チェック。差分の追加行だけ)が走る。`-PresubmitBase <rev>`(既定 HEAD)/ `-SkipPresubmit`。
    規則は `Engine/Tools/Presubmit/rules.toml`、設計は `Docs/Design/Presubmit.md`。違反を抑止するときは同じ行か直前の行の
    コメントに `presubmit-allow(<規則ID>): <理由>`(理由必須)。**規約を足したら、機械で拾えるものは rules.toml にも足す**(例も付ける)。
  - リポジトリの Python スクリプトは uv で動かす(`Engine\Thirdparty\uv\uv.exe run --script <file>`。uv は Setup が ZenDeps.json から配置)。
- `.cpp` / `.h` / `.slang` を**新規追加・移動**したら Sharpmake の再生成が必要(`Verify.ps1` は既定で行う)。
  単体で回すなら `Engine\Binaries\tools\Sharpmake.Application.exe "/sources('Engine/Zen.Main.sharpmake.cs')"`
  (`GenerateProjectFiles.bat` は末尾の `pause` で非対話だと止まる)。
- **完了 = ビルドが通り、関係するテストが通り、失敗が残るなら理由を報告できる状態**。テストが落ちたまま「完了」と言わない。
  既存の失敗と自分の変更による失敗を区別して報告する。
- **描画・ストリーミング・アセット読み込みを変えたら** `.\Verify.ps1 -SkipTests -RenderChecks` も回す(実アセットで撮影して比べる。
  `Docs/Design/RenderCheck.md`。GPU と cooked のある検証機のみ)。シナリオのしきい値や許可した警告(`allowedWarnings`)を
  緩めて通すのは禁止(緩める必要があるなら理由を書いてユーザーに確認)。将来の Golden 画像の更新も、差分画像を添えてユーザーの承認を得る。
- **計測用のテスト(数値を出すだけで合否判定が無いもの)は `DISABLED_` を付けて opt-in にする**(全テスト実行の時間を使わない)。
  動かすとき: `Zen-<Module>Tests.exe --gtest_also_run_disabled_tests --gtest_filter=<Suite>.*`。例: `OceanPerformance` / `AsyncComputeBenchmark` /
  `MeshletPerfBenchmark` / `CloudPerformance` / `CloudImageAb`。
- **GPU テストの検証レベル**: 既定は `ValidationLevel::DebugLayer`(デバッグレイヤだけ)。`Full`(+ GPU-based validation)は
  1 件あたり数秒増えるので、安いスイートと代表(例 `MeshletVisBufferGbvTest`)だけに付ける。本番構成の GBV は RenderCheck の
  `gpu-validation` シナリオが見る。Debug ビルドの検証設定はデバイスファクトリでデバイスごとに閉じている(同じ exe で Full の後に作った
  Disabled のデバイスへ漏れない。例外 = PIX 選択時・ファクトリや独立デバイスが使えない環境ではプロセス全体に残る。警告ログが出る)。
- **計測用のテストは合否のテストと分け、デバイスは `CreateBenchDevice()`(`RendererTests/Private/TestBenchDevice.h`。検証なし)で作る。**
  合否のテストの fixture(DebugLayer / Full)を計測に流用しない(GBV は髪で 1.3 倍・肌で 3〜7 倍遅く出る)。
- テスト exe は常に無人実行(`EnableUnattendedMode`)。assert/abort/クラッシュで窓を出さず、非ゼロ終了+stderr に診断
  (assert・未処理例外はスタック付き)を残す。窓で止まる・黙って SKIP する経路を作らない。
  未処理例外は起動引数 `--crash-dump-dir=<dir>` があればそこへミニダンプも書く(Verify.ps1 は `Saved\Verify\<日時>\<exe名>.crash\`、
  RenderCheck は撮影ごとに設定)。`__fastfail`(/GS・STL の検査)はフィルタを通らないので終了コード 0xC0000409 だけが残る。
  詳細は `Docs/Design/UnattendedMode.md`。

## 3. C++ の規約
- **素の `int` を使わない**。`int32_t` / `uint32_t` / `int64_t` などサイズ付き(ループ変数・テストも)。
- **エンジンランタイムで `std::function` を使わない**(heap)。`InplaceFunction<Sig, Cap>`(`ZnCore/Functional/InplaceFunction.h`)
  か `TDelegate`。テストの一時引数だけは可。
- 警告は `/WX`(W4)。サードパーティのヘッダは `ZEN_THIRD_PARTY_INCLUDES_START/END` で囲む。グローバル disable を増やさない。
- モジュールは `<Module>Module.cpp` に `ZEN_IMPLEMENT_MODULE(...)`、EXE は `Main.cpp` に `ZEN_IMPLEMENT_APPLICATION(...)` を**1 回**。
  メモリオーバーライド・静的リンクアンカー・無人実行の CRT 設定・D3D12 Agility SDK の宣言がここに乗っている(手書きしない)。
- 文字列は `char8_t`(`String` / `StringView` = UTF-8)。Win32 API は **W 版**(A 版は日本語が化ける)。
- stderr への出力は `PlatformMisc::WriteToStdErr`(コンソールでは UTF-16 で書くので CP932 でも化けない)。
- 時間: 経過時間は `PlatformInstant` + `Duration`、壁時計は `zen::DateTime`。`std::chrono::steady_clock` を使わない。
- 数学: 円周率・角度変換はローカル定義せず `zen::Math`(`MathUtility.h`)。正規化は `NormalizedUnsafe` / `NormalizedOr(fallback)` /
  `TryNormalized`。足りない基盤 API は回避策でデータ形式を曲げず、基盤に足してテストを書く。
- RHI のバリア API はリソース引数を取らない設計(グローバルバリア)。`Texture*`/`Buffer*` 引数を足す提案をしない。
  Fence/Queue に先回りの防御的 mutex を足さない(Submit/Fence 待ちは単一スレッドの運用)。
- RenderGraph: 同じ物理テクスチャを 1 つのグラフへ 2 回 `ImportTexture` しない(別リソース扱いになりバリアが出ない)。
  同じフレームで書いて読むなら同じ RG ハンドルを使う。
- **Entity を「作る」と部品の値を「読む / 書く」は別の部品で、それぞれ入口は 1 つ**(UE の `SpawnActor` + `FArchive` / Unity の
  `Instantiate` + SerializedFile と同じ形)。「組み立て」のような両方を束ねる層を作らない。呼び手(エディタ同期・cooked の実体化・
  World の複製・cook)が経路ごとに選ぶ変種(Create / Upsert / Prepare / Assemble …)を増やさない。経路で違ってよいのは
  「供給元」(どこから来たか・参照 id の対応表・完成を知る時点)だけ。値の形式も 1 つ(片方だけ直る事故 = #54)。

## 4. Slang の規約
- `DescriptorHandle<T>` は既定で wave 内一様とみなされる。**wave 内で値が変わりうる index**(画素・スレッドごとに選ぶ値、
  画素ごとの位置で読んだバッファの値 = クラスタのライト/プローブ一覧・VisBuffer のインスタンス、PS の per-instance/per-primitive 属性、
  RT のヒット)は参照の直前に **`nonuniform(...)`** を付ける。付け忘れは未定義動作(GPU-based validation の ERROR 1451)。
  バッファから読んでも読む位置が一様なもの(固定スロット・描画単位のパラメータ・スレッドグループ = 1 メッシュレットの値)は一様。
  描画を変えたら `.\Verify.ps1 -SkipTests -RenderChecks`(`gpu-validation` シナリオが GBV 付きで本番構成を描く)。
- nonuniform は**値の出どころで付ける**: レコードの資源 index は欄を非公開にしてアクセサで返す(`MeshletInstanceRecord::MeshletData()` /
  `Vertices()`、一様な所は `*GroupUniform()`、`RtShadeEntry::Vertices()` / `Indices()`、マテリアルは `ZenMaterial` の解決関数)。
  使う側で素の index をキャストしない。
- シェーダの最適化レベルは既定 **O3**。**O1 を既定にしない**: DXC -O1 は、同じ index のハンドルを分岐の中と合流後で作ると、
  ソースで全部に nonuniform を付けていても合流後の印を落とす。O1 はエントリ直前の `// zen-shader-optimization: O1 <理由>` で、
  index が一様と分かっているエントリだけ(今は雲ノイズ 2 本 = PSO 生成が O3 で 100 倍重い)。Zen-ShaderCompiler は DXIL を検査し、
  印の付いたハンドルと付いていないハンドルが同じ index に混在したらコンパイル失敗にする(近似の検査。通れば安全という保証ではない)。
- 共有の式は `ZnShaders/` の正典モジュール(`Core.Math` / `Core.Sampling` / `Core.Normal` / `Scene.ZenMaterial` …)に置き、
  ローカルに再定義しない(`PI` など)。静的サンプラの宣言は `ZenMaterial` の 1 か所だけ。

## 5. エディタ(C#)
- MVVM を守る。検証・自動操作でも View から VM を掘り出さない(`EditorTabWindow.Find(..).Document` 等は禁止)。
  正規の入口 = DI のサービス / Operations(CLI・MCP)/ コマンド。VM の振る舞いは UITests で確かめる。
- `[ObservableProperty]` は partial プロパティで書く(CommunityToolkit.Mvvm 8.4.2)。
- ツールの数値欄は手書き XAML にせず詳細パネルを流用する。

## 6. 作業の安全
- **未コミット変更のあるファイルに `git checkout --` / `reset --hard` / `clean` をしない**。先に `git status --porcelain <path>`。
  自分の編集を戻すときは、編集前に取ったバックアップから、かつ `diff` で自分の変更以外が無いことを確かめてから。
  並行セッションがあるので「バックアップ = 自分の編集前」とは限らない。
- バックアップからファイルを戻したら mtime が古くなり MSBuild が再コンパイルしない。戻したら touch してから再ビルド。
- 一括書き換えスクリプトは全出力を先に計算してから書く(`open('w')` は引数評価より先に truncate する)。
- PowerShell 5.1 の `Get-Content`/`Set-Content` でソースを書き換えない(CP932 扱いで日本語が壊れる)。
  Bash のヒアドキュメントに `\` を含むソース断片を通さない(潰れる)。ファイル編集はエディタツールか、ファイルに書いた Python で。
- エディタ(`ZenEditor.App` と子の `Zen-Entry`)が動いているとビルドが `LNK1104` で落ちる。勝手に終了させず、ユーザーに閉じてもらう。
- コミットはユーザーに頼まれたときだけ。

## 7. 書き方・判断の約束
- **確かめてから断定する**。設計書やヘッダのコメントは「こうしたい」であって実装済みの保証ではない。.cpp / 呼び出し側を読む。
  確認していないことは「未確認」と書く。設計上の選択と原理的な制約を混同しない。
- 構造を契約(子の数・スロット・カタログ)に格上げする前に、継承で漏れる API と配置が仕様と一致するか確かめる。
- 実行時に初めて分かるもの(初見 PSO・ロード時の大量生成・予算超過)を増やさない。cook/ビルドで確定・検出できる形を選ぶ。
- 地形などの見た目の機能は「見た目を先に固定 → 最適化は後」。
- **環境由来の固定パスを書かない**(コード・スクリプト・CI・テストのすべて)。Visual Studio / Windows Kits のインストール先、
  `C:\Program Files\...`、ユーザーのホームや `AppData`、特定のドライブ・作業フォルダ(`E:\Zen`、`D:\Projects\...`)を決め打ちしない。
  代わりに: リポジトリ相対(スクリプトは `$PSScriptRoot` / `%~dp0` から)・exe 相対・環境変数(`%ProgramFiles(x86)%` 等)・
  探索ツール(Visual Studio 系は `vswhere`)・PATH 上のコマンドで引く。見つからなければ黙って進まず、何が無いかを出して失敗する。
- **挙動の切り替え・場所の指定に独自の環境変数を使わない**(`ZEN_*` などを新設しない。読むのも、子プロセスへ渡すのも)。
  外から見えない状態で挙動が変わり、ログやコマンド行に残らないので再現できなくなる。代わりに: コマンドライン引数・CVar・設定ファイル・
  exe 相対 / リポジトリ相対の探索。OS やサードパーティが決めた変数(`%ProgramFiles(x86)%`、`%LOCALAPPDATA%`、Tracy の `TRACY_*` など)を
  読む / 立てるのは可(presubmit は `presubmit-allow(no-custom-env-var): <理由>` で通す)。既存の `ZEN_*` は順次なくす(増やさない)。
- **引用の禁止**: GPL プロジェクトのソース、Unreal Engine のソースを参照・引用しない。コードのコメントに「〜風」などの
  製品比較を書かない(機能を直接書く)。論文や設計出典の参照は可。
- **許諾のある外部コード(MIT 等)を参考にしたら**: 該当範囲を `// @thirdparty Begin - <名前>` 〜 `// @thirdparty End - <名前>` で囲み、
  直後に何を基にしたか・著作権表示・ライセンス名(全文の場所)を書く。同じフォルダに `<名前>.tps`(XML: Name / Location /
  Function / Files / License / Copyright / LicenseText)を置く。ファイル名・識別子には参考元の名前を入れない。

## 8. レビューの観点(Codex などレビュー役向け)
- 指摘は「再現条件 → 起きること → 根拠(ファイル:行)」で書く。推測は推測と明記する。
- 特に見るもの: 上の規約違反 / 未検証の断定 / テストが失敗を検出できるか(わざと壊すと落ちるか)/
  エラーを握りつぶして黙って成功・SKIP する経路 / スレッド・寿命(DLL アンロード・静的破棄順)/ D3D12 のバリアと nonuniform。
