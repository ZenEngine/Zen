# Zen Operations — CLI / JSON-RPC / MCP の統一入口

エディタが提供する「外から呼べる操作」の**単一の定義**と、それを露出する 3 つの入口(CLI・JSON-RPC・MCP)の正典。
Unity CLI の 3 層(①スタンドアロンバイナリ → ②実行中エディタのローカル API → ③ライブ C# 評価)と同形だが、
Zen では GUI も含めて **すべての入口が同じ operation 表を見る** ことを設計原則にする。

---

## 0. 原則

> エージェント(AI)向けの上位方針と拡張 API(応答 envelope の拡張・トランザクション・dryRun・差分観測・`ops.script`・実行方針・来歴・
> 証拠の束)は [AgentOperations.md](AgentOperations.md)。ランタイム側の境界(`game.*` / `input.*` / `playtest.*`)は
> [GameVerificationLoop.md](GameVerificationLoop.md)。本書は入口・宣言・トランスポートの正典のまま。

- **単一定義**: operation は `ZenEditor.Operations` の request/response record + `[Operation]` 属性で 1 回だけ宣言する。
  CLI の引数束縛・JSON Schema・MCP ツール定義はそこから導出し、手書きの対応表を持たない。
- **契約とハンドラの分離**: 契約(record)は依存ゼロのアセンブリに置き、ハンドラ `IOperationHandler<TReq,TRes>` は
  実行できる側(headless=`zen.exe` / エディタ=`ZenEditor.Operations.Editor`)が型で束縛して DI 登録する。
  これにより `zen.exe` はエディタ系アセンブリを参照せずに `--help` と argv 束縛ができる。
- **書き込み API を eval で代替しない**。eval は undo/validation/schema を迂回する trusted developer 向け escape hatch。
- **eval はセキュリティ境界ではない**。専用スレッドは UI 保護であって停止保証ではない。既定無効。
- **stdout 規律**: `--json` と `zen mcp` では stdout に JSON 以外を 1 文字も出さない(機械的に保証する。§3)。
- **フレーム上限は両側・両方向**で強制する(§5)。

## 1. 命名

operation 名は `group.name`(小文字・`.` 区切り、group なしも可)。この名前がそのまま全入口の名前になる。

| 入口 | 名前 | 例 |
|---|---|---|
| CLI | `zen <group> <name>` / group なしは `zen <name>` | `zen scene dump --depth 2`, `zen cook /Game/X` |
| JSON-RPC | method = operation 名 | `"method":"scene.dump"` |
| MCP | tool = `.` → `_` | `scene_dump` |

予約 method(operation ではない): `$/auth`, `$/cancelRequest`, `$/listOperations`。

アセンブリ:

| 名前 | 中身 | 依存 |
|---|---|---|
| `ZenEditor.Operations` | 属性・`IOperationRequest<T>`・`IOperationHandler<,>`・`OperationContext`・`OperationDescriptor`・`OperationCatalog`・`OperationSchema`・終了コード・生成 binding | BCL のみ |
| `ZenEditor.Operations.SourceGen` | `[Operation]` record から `IOperationBinding`(名前→値辞書 → record 構築、反射なし)を生成 | analyzer |
| `ZenEditor.Operations.Hosting` | `OperationInvoker`(DI からハンドラ解決・timeout・affinity・診断収集) | MS.DI.Abstractions |
| `ZenEditor.Operations.JsonRpc` | `OperationServer` / `OperationClient` / `OperationDiscovery` / `JsonRpcAdapter` | Hosting |
| `ZenEditor.Operations.Editor` | エディタ側ハンドラ群+サーバー起動 | Core |
| `ZenEditor.Operations.Eval` | editor eval(opt-in) | Editor |
| `ZenEditor.CLI`(`zen.exe`) | `CliAdapter`・`McpAdapter`・headless ハンドラ | 既存 |

## 2. 宣言

```csharp
[Operation("cook", Description = "Cook an asset to its runtime form",
           Target = OperationTarget.Headless, ReadOnly = false, Affinity = ThreadAffinity.Any, TimeoutSeconds = 600)]
public sealed record CookRequest : IOperationRequest<CookResponse>
{
    [Argument(Description = "Virtual path of the asset to cook")] public string AssetPath { get; init; } = "";
    [Option("out", Description = "Cook output directory")]         public string? Out { get; init; }
}
public sealed record CookResponse(string VirtualPath, string OutputFile, long Bytes) : IHasSummary
{
    public string Summary => $"Cooked: {VirtualPath} -> {OutputFile} ({Bytes} bytes)";
}

// 実行できる側(ここでは zen.exe)
sealed class CookHandler(IContentMount mount, IAssetTypeRegistry types) : IOperationHandler<CookRequest, CookResponse>
{
    public Task<CookResponse> HandleAsync(CookRequest request, OperationContext context) { … }
}
```

- `[Operation]`: `Name`(必須)、`Description`、`Target`(Headless / Editor / Runtime)、`ReadOnly`(既定 false)、
  `Affinity`(Any / Ui / Worker、既定 Any)、`TimeoutSeconds`(既定 30)、`Capabilities`(必要 capability、例 `"eval"`)。
- `[Argument]` は位置引数(既定で必須、`Optional = true` で省略可)、`[Option("name")]` は `--name`(既定で任意、`Required = true` で必須)。
  未指定の引数/オプションは record のプロパティ初期化子(既定値)を保つ(bool の既定 `true` も潰れない)。どちらも **CLI 固有の束縛情報**であり
  JSON Schema からは導けないため属性として残す。JSON-RPC/MCP ではプロパティ名(camelCase)で受ける。
- 対応する値型: `string`, `int`, `long`, `double`, `bool`, `string[]`, および nullable。それ以外は生成器診断 `ZENOP001` でビルドエラー。
- response は JSON 化できる record。`IHasSummary` を実装すると CLI の人間向け出力にその 1 行が使われる(未実装なら JSON を整形表示)。
- ハンドラは stdout/stderr に**書かない**。進捗・警告は `context.Info/Warning(...)` で診断として積む。失敗は `OperationException(message, exitCode)`。

## 3. CLI(`zen.exe`)

- グローバルオプション(コマンドツリー構築前に先取り): `--project <p>` / `--content <dir>`(既存)、`--json`。
- **人間向け**(既定): 診断 Info は stdout、Warning/Error は stderr(`warning: ` / `error: ` 接頭辞)。結果は `Summary` または整形 JSON。
- **`--json`**: stdout に次の envelope を **1 個だけ**出す。それ以外は 1 文字も出さない。
  ```json
  { "ok": true, "operation": "cook", "result": { … }, "diagnostics": [ { "level": "info", "message": "…" } ] }
  { "ok": false, "operation": "cook", "error": { "code": 1, "message": "…", "type": "OperationException" }, "diagnostics": [] }
  ```
- **機械的保証**: `Program` 冒頭で生の stdout `Stream` を退避し `Console.SetOut(Console.Error)` する。envelope と MCP トランスポートは
  退避したストリームにのみ書く。第三者コード(cooker・プラグイン)が `Console.WriteLine` しても stderr に落ちる。
- **終了コード**: 0 成功 / 1 失敗 / 2 引数エラー / 3 エディタ未接続 / 4 eval 例外 / 5 timeout。
- `Target=Headless` は in-process で実行(`CliComposition` の DI)。`Target=Editor` は発見ファイル(§4)経由で実行中エディタへ委譲。
  未接続なら 3。Headless 操作はエディタ起動中でも in-process で実行する(既知の未解決: 同じ ContentDatabase/出力を両者が触る)。
- 索引走査(`IContentStore.ScanAsync`)は Headless 操作の実行時のみ。`--help` と Editor 操作では走らない。

## 4. JSON-RPC(エディタ制御 API)

- トランスポート: loopback TCP、**行区切り JSON-RPC 2.0**(1 行 = 1 メッセージ、UTF-8、`\n` 終端)。
- **上限**: 1 メッセージ 16 MiB。超過は切断。1 接続あたり in-flight 要求 32、接続数 8。
- **認証**: 接続後の最初のメッセージは `{"jsonrpc":"2.0","id":0,"method":"$/auth","params":{"token":"…"}}`。不一致・未送信のまま
  他 method → 即切断。
- **要求**: `{"jsonrpc":"2.0","id":<number|string>,"method":"scene.dump","params":{…}}`。`params` は request record の JSON。
- **応答**: `{"jsonrpc":"2.0","id":…,"result":{…}}` または `{"jsonrpc":"2.0","id":…,"error":{"code":…,"message":"…","data":{…}}}`。
  `data` には `diagnostics[]` と(あれば)`exitCode`, `type` を入れる。
- **エラーコード**: -32700 parse error / -32600 invalid request(重複 id 含む)/ -32601 method not found / -32602 invalid params /
  -32000 operation failed / -32001 capability missing / -32002 session dead / -32003 timeout / -32004 cancelled。
- **同時実行**: 要求は並列に処理してよく、応答順序は保証しない(id で相関)。
- **timeout / cancel**: descriptor の `TimeoutSeconds` で打ち切り(-32003)。`{"method":"$/cancelRequest","params":{"id":…}}`(通知)で
  協調キャンセル(-32004)。ハンドラは `context.Cancellation` を見る義務がある。
- **`$/listOperations`** → `[{name, description, target, readOnly, capabilities, inputSchema, outputSchema}]`。MCP はこれをツール表にする。
- **発見ファイル** `<Project>/Saved/operations.<pid>.json`:
  ```json
  { "pid": 1234, "processStartTime": "2026-08-29T10:00:00.000Z", "port": 51300, "token": "…", "startedAt": "…", "projectPath": "…" }
  ```
  - temp ファイルへ書いて rename(atomic)。ユーザーのみ読み書きの ACL。エディタ終了時に削除。
  - クライアントは `pid` が生存し **かつ** `processStartTime` が一致するときだけ接続する(PID 再利用の検出)。不一致は stale として無視し、
    削除は所有者(エディタ)だけが行う。
  - 同一 project に複数エディタ → ファイルは並存。CLI は `--editor-pid` 指定、なければ `startedAt` が最新のもの。

## 5. EditorLink(editor ⇄ runtime)への追加規約

- フレーム `[i32 len][i32 typeKey][payload]` の `len` は **両側・両方向**で `0 ≤ len ≤ 16 MiB` を検証する。
  受信側は違反で切断、送信側は違反で送信を拒否してログ。
- 要求/応答型の operation を runtime へ委譲するメッセージは `requestId`(`uint64`, 0 = 応答不要)を持ち、応答メッセージが同じ id を返す。

## 6. eval(Step 7 で導入・opt-in)

- `editor.eval` は `Capabilities = ["eval"]`。capability はエディタ起動引数 `--allow-eval` または設定 `Operations.AllowEval=true` でのみ有効化される
  (クライアントから有効化する手段はない)。
- trusted local development 専用。**停止保証なし**: timeout 後もそのスレッド上で実行が残り得る(セッションは `dead` になり -32002)。
  放棄スレッドが 4 本を超えたら eval 全体を拒否し、エディタ再起動を要求する。
- 限定 `EditorApi` を globals として渡すが、これは sandbox ではない(C# 標準 API に到達できる)。停止保証が必要なら別プロセス実行。
- runtime eval(ZenManaged 内)は collectible ALC との衝突があるため別設計(`RuntimeEval.md`、未着手)。

## 6b. MCP(`zen mcp`)

- 公式 C# SDK `ModelContextProtocol`(1.2.0)。stdio。トランスポートは Program が退避した生 stdout に束縛し、`Console.Out` は stderr。
- ツール表 = 契約カタログ(`ZenEditor.Operations` の全 operation)+ 実行中エディタの `$/listOperations` にしか無い op(プラグイン由来、
  生 JSON-RPC で委譲)。名前は `group_name`、`inputSchema`/`outputSchema` は契約から、`annotations.readOnlyHint` = `ReadOnly`。
  capability 必須のツールは説明に明記(eval は「任意コード実行」警告付き)。エディタ未接続時は Editor 向けツールの説明に
  `[editor not running]` を付ける。
- **`tools/list_changed`**: 5 秒ごとに発見ファイル+`$/listOperations` を取り直し、表の署名(エディタ到達可否+追加 op 名)が
  変われば `notifications/tools/list_changed` を送る(実機: エディタ停止で通知→説明が更新)。
- 実行は CLI と同じ dispatcher(Headless=in-process / Editor=JSON-RPC)。結果は text(Summary or JSON)+ `structuredContent`(response JSON)、
  `IHasImage` の response は image content も付ける。失敗は `isError:true`(例外にしない)。
- 登録例: `claude mcp add zen -- <path>/zen.exe --project <path>.znproj mcp`

## 6c. コマンド / コンソール / スクリーンショット

- `CommandDescriptor.ExternallyInvocable`(既定 false)が true のコマンドだけ `command.invoke` できる。`CommandContext` は `Source="external"` +
  現在の選択。CanExecute=false は失敗として返す(理由付き)。初期公開: `File.SaveLevel`, `File.SaveAll`, `Scripts.Build`。
- `console.exec` は `ConsoleCommandMsg.requestId`(0=応答不要=従来の Output Log 入力)と `ConsoleCommandResultMsg{requestId, ok, text}` で相関。
- `viewport.screenshot` は `CaptureViewportMsg{requestId, sessionId(0=main), maxWidth, maxHeight}` → ランタイム `ViewportCaptureSubsystem`
  (キュー 4、同時 1、timeout 300 フレーム)→ `ViewportCaptureReadyMsg{requestId, ok, width, height, png, error}`。
  PNG は 8MiB 上限、寸法は 1920x1080 上限(整数倍ボックス縮小)。`--view N`: 0=メイン、1..3=シーンペイン
  (`SceneViewportSubsystem::FindViewport(sessionId)`。未オープンは失敗)。`viewport.list` で一覧、`viewport.split --on|--off` で分割。
  これは**ツール/検証用**(PNG をエディタへ返す・縮小あり)。開発中の撮影はランタイムのコンソールコマンド
  `TakeScreenShot [name]`(Retail 以外。F9 はランタイムの全体ショートカット=編集/Play/スタンドアロン共通)で、
  原寸・UI 込みの合成結果をランタイム自身が `Saved/ScreenShots` へ書き、完了を `NotificationMsg` でエディタへ通知する
  (トースト+「開く」)。エディタのツールバーのカメラボタン / F9(`Viewport.Screenshot`)はこのコマンドを送るだけ。
  ランタイム側の capture は **窓に描かれた viewport を再描画しない**(UiRenderer の draw item ループで描画済み sceneColor から
  readback する)。capture pass は `RenderGraphBuilder::ReadWrite(srv, CopySrc)` で新しい版を切る: 同じ版を Composite が SRV で
  読むと RG の readUnion で 1 遷移に合成され、COPY_SOURCE アクセス × SHADER_RESOURCE レイアウトの不整合でデバイスロストする
  (`--gpuvalidation` + `<Saved>/D3D12DebugMessages.txt` で特定)。
- `IHasImage.ImageBytes` は JSON に載らないため、JSON-RPC 越しの MCP は `ImagePath`(同一マシン)から読んで image content にする。

## 6d. ランタイムの起動・宛先・エディタ無しの一括実行(`runtime.*`・2026-09-27)

ランタイム向け operation(`console.exec` / `viewport.screenshot` / `game.*` / `playtest.*`)の宛先は**操作対象**
(RuntimeTargets.md §8。シェルフの選択と同じ 1 つの状態 = `RuntimeChannel.ActiveTarget`)。呼び出しごとの `--target` は
**持たない**(UI とエージェントで宛先が食い違わない・「勝手に宛先を変えない」を守る)。

| op | 役割 |
|---|---|
| `runtime.targets` | 接続中のランタイム(編集ビューポート+ゲーム)と操作対象。`*` が宛先 |
| `runtime.select <name|pid|session|instanceId|editor>` | 操作対象を選ぶ。複数一致は候補列挙で失敗 |
| `runtime.launch [--level path] [--wait] [--timeout-seconds]` | Standalone Game を cook→起動(シェルフと同じサービス)。LaunchId で名乗る接続を待ち、自動で操作対象になる |
| `runtime.run <level> [--frames N] [--screenshot-frame N] [--at "frame:line;line" …]` | **Headless**: エディタ無しで cook→Zen-Entry 起動→撮影→終了。スクリーンショット・ログ末尾(警告/エラー)・終了コードを返す(MCP は画像も)。撮影フレーム既定 = frames-10、ただし `--at` の app.quit がそれより早ければ quit と同じフレーム |

- ランタイムのコンソールに `app.quit`(次フレームで終了)を追加。`console exec app.quit` / `--exec-at=140:app.quit` で止められる。
- ランタイムの起動時コンソールは `--exec-at=<frame>:<line;line…>`(複数指定可)の 1 種類。旧 `--exec`(1 フレーム目)と
  `--exec2`/`--exec2-frame` は削除(「2 個目」に意味がなく 3 個目で破綻する)。実行結果(「不明なコマンド/変数: …」含む)は
  必ず LogEngineLoop へ出す(2026-09-27 まで戻り値を捨てていて、存在しないコマンドが無音だった)。
  これはランタイムの起動引数であってエージェントの入口ではない: エディタ無し(`runtime.run`)では EditorLink が無く
  実行中に `console.exec` を送れないため、runtime.run が内部で組み立てる。エディタありは MCP の `console_exec` を使う。
- 典型のエージェント手順: `runtime launch` → `viewport screenshot` / `console exec …` / `game …` → `console exec app.quit`。
  エディタを立てたくない/CI は `runtime run` 1 発。

## 7. テスト

各 operation は 3 層で検証する:
1. **直接 handler テスト**(request → handler → response、DI はテスト内で最小構成)
2. **JSON-RPC 往復テスト**(in-process `OperationServer` に接続し、auth/timeout/cancel/上限/エラーコードを検証)
3. **MCP 経由 dogfood**(`claude mcp add zen -- zen mcp --project …` で実際にエージェントから叩く)

## 8. 実装状況

- [x] Step 1: 契約・source-gen・`OperationInvoker`・`CliAdapter`(`--json`/終了コード/stdout 規律)・既存 3 コマンド移植・EditorLink 上限両側
- [ ] Step 2: `OperationServer` + `editor.status`
- [x] Step 3: `log.tail` / `assets.find` / `scene.dump`(`--components` で値 JSON)/ `selection.get`(実機確認済)
- [x] 2026-09-06: headless `assets.create <Type> <Folder> [--name]`(New Asset の CLI 版。IAssetTools)/ `assets.import <Folder> <File>`(IAssetImportService.ImportIntoAsync。**FBX/glTF はシーン合成パイプライン(App 提供)が必要なため headless では失敗する** = エディタ内インポートを使う)/ `terrain.import-heightmap --height-scale/--height-offset`。
- [x] Step 4: `zen mcp`(公式 ModelContextProtocol 1.2.0、stdio、ツール表=契約カタログ固定、image content 対応)
- [x] Step 5: `command.list` / `command.invoke`(`ExternallyInvocable` 限定: File.SaveLevel / File.SaveAll / Scripts.Build)+ `console.exec`(`ConsoleCommandMsg.requestId` → `ConsoleCommandResultMsg`)
- [x] Step 6b: ペイン screenshot(`--view 1..3`)+ `viewport.list` / `viewport.split`、MCP `tools/list_changed` + プラグイン op の動的ツール化
- [x] Step 6: `viewport.screenshot`(`CaptureViewportMsg` → `ViewportCaptureSubsystem`(メイン viewport のみ)→ CPU ダウンスケール ≤1920x1080 → stb PNG ≤8MiB → `ViewportCaptureReadyMsg`)
- [x] 2026-09-27: `runtime.targets` / `runtime.select` / `runtime.launch`(Editor)+ `runtime.run`(Headless)+ ランタイム `app.quit`(§6d)。
  実機: `zen editor start` → `runtime launch --level /Game/Sponza/PL_Sponza` → `viewport screenshot`(Standalone から取れる)→ `console exec app.quit` → `runtime select editor` → `editor stop`、および `zen runtime run /Game/Sponza/PL_Sponza.znasset --at 140:app.quit`。
- [x] Step 7: `editor.eval`(`ZenEditor.Operations.Eval`、Roslyn Scripting、セッション別スレッド、`--allow-eval` 必須、dead セッションは同名再生成不可)
- [x] 2026-09-27: 地形 op 群 `terrain.attributes` / `terrain.paint` / `terrain.layers` / `terrain.sample`(headless。書きは EditorOwnsWrites でエディタへ委譲)+ `terrain.spline`(Editor)。真実 = ProceduralLandscape.md §13.12。
- [x] 2026-09-27: `editor.eval` の `Api.Services`(IServiceProvider)= 登録済みサービスを `Api.Services.GetService(typeof(T))` で引く正規の入口(View / private をリフレクションで掘らないための口。例: `ViewportService.SetTerrainBrush`)。
- [x] 2026-10-02: マテリアルの組み立て(headless。取り込んだシーンのマテリアルをマスター+インスタンスへ組み替える用途)。
  - `material.create <Path> --graph <json> | --graph-file <path> [--replace]`: JSON(`nodes` / `links` / `defaults` / `output`)からグラフを作る。
    形式は `ZenEditor.Material.Authoring.MaterialGraphSpec`。テクスチャのパラメータは TextureSample ノード(`ParameterName`)。`--replace` は AssetId を保つ。
  - `material.instance <Path> [--parent] [--textures|--scalars|--vectors <json>]`: パラメータ**名**で override を書く(根のグラフで Guid へ引き直す)。null で削除。
  - `mesh.set-materials <Mesh> --slots <json> | --list`: StaticMesh の slot(ImportedName か index)へマテリアル/インスタンスを割り当てる。
    slot の静的型は MaterialAsset だが、インスタンスの cook 産物も同じ 'MATL' なのでランタイムは区別しない。
  - `texture.set <Path> --values <json>`: テクスチャの詳細パネル項目(`Compression` 等)。取り込みの自動判定(色/法線)を用途に直す。
  - 値の書き方(enum は名前・参照は仮想パス・色は配列)は `ZenEditor.Core.Assets.JsonPropertyWriter` に共通化。
  - いずれも EditorOwnsWrites ではない(エディタが同じアセットを開いていると、エディタの保存で上書きされうる)。
  - CLI は `ILogService` の Warning 以上を stderr へ流す(取り込みの「テクスチャが見つからない」等が CLI では誰にも見えなかった)。
