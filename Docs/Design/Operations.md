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
| `ZenEditor.Operations.Headless` | Target=Headless の op のハンドラ群(**zen.exe とエディタが同じものを登録する** = 1 操作 1 本)・アセットを書く op の入口 `AssetEditing`(保護・後始末)・実行方針の設定(`Config/Operations.toml`)・MCP クライアント設定の文面 | Core・各ドメイン・Settings |
| `ZenEditor.Operations.Editor` | 編集セッション / ランタイムを触る op(Target=Editor)のハンドラ群+サーバー起動 | Core |
| `ZenEditor.Operations.Eval` | editor eval(opt-in) | Editor |
| `ZenEditor.CLI`(`zen.exe`) | 入口(`CliAdapter`・`McpAdapter`)+ 振り分け(`OperationRouter`)+ プロセスに縛られる op のハンドラ(計測・エディタ / ランタイムの起動・`mcp.config`)。ヘッドレス用ホストを組み立てるだけの薄い exe(§3.1) | Headless・JsonRpc |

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
  `Affinity`(Any / Main / Worker、既定 Any。Main = エディタの状態を持つ 1 本のスレッド: エディタでは UI スレッド、zen.exe では専用スレッド)、`TimeoutSeconds`(既定 30)、`Capabilities`(必要 capability、例 `"eval"`)、
  `WritesAssets`(既定 true。false = アセットの正本を書かない: cook 産物・画像・プロセスの起動だけ)、
  `RunsInCallerProcess`(既定 false。true = アセットを書くが呼び出したプロセスで実行する: 一括の書き換え・取り込み)。後ろの 2 つは振り分け(§3.1)が使う。
- `[Argument]` は位置引数(既定で必須、`Optional = true` で省略可)、`[Option("name")]` は `--name`(既定で任意、`Required = true` で必須)。
  未指定の引数/オプションは record のプロパティ初期化子(既定値)を保つ(bool の既定 `true` も潰れない)。どちらも **CLI 固有の束縛情報**であり
  JSON Schema からは導けないため属性として残す。JSON-RPC/MCP ではプロパティ名(camelCase)で受ける。
- 省略可能な位置引数の**後に**必須の位置引数が続く形(`world find-entity [asset] <query>`。§6f.4 の `[asset]` 省略 = 開いている World)は、
  CLI が値を**必須のものから**埋める: 省略可能な位置は、残りの値が残りの必須の数より多いときだけ取る(1 個なら `query`、2 個なら `asset` と `query`)。
  この形は文字列の位置引数に限る(`CliAdapter.RefillPositionals`)。JSON-RPC/MCP は名前で受けるので関係ない。
- 対応する値型: `string`, `int`, `long`, `double`, `bool`, `string[]`, `int[]`, `double[]`, `double[][]`, および nullable。それ以外は生成器診断 `ZENOP001` でビルドエラー。
- **構造のある値(座標・矩形・点列)は数値の配列で持つ**(`int[]` / `double[]` / `double[][]`)。JSON-RPC / MCP は JSON の配列のまま受け、
  入力スキーマも配列になる(AI が文字列の書式を覚えなくてよい)。**文字列からの変換は CLI の入口だけ**(`CliValueParser`):
  `--rect 0,0,64,64` / `--points "0,0,0;10,0,5"`(JSON の配列でも可)。書式違いは終了コード 2。ハンドラは文字列を分解しない(要素数の検査だけ)。
- response は JSON 化できる record。`IHasSummary` を実装すると CLI の人間向け出力にその 1 行が使われる(未実装なら JSON を整形表示)。
- ハンドラは stdout/stderr に**書かない**。進捗・警告は `context.Info/Warning(...)` で診断として積む。失敗は `OperationException(message, exitCode)`。

## 3. CLI(`zen.exe`)

- グローバルオプション(コマンドツリー構築前に先取り): `--project <p>` / `--content <dir>`(既存)、`--json`、`--editor-pid <pid>`、
  実行方針を厳しくする `--read-only` / `--deny <a,b>`(AgentOperations.md §8。設定の禁止を外すことはできない)、
  cook 用ツールの構成 `--cook-tools-config debug|profile` と cook のキャッシュ置き場 `--cook-cache-dir <dir>`(EditorPerfMeasurement.md §9。
  エディタやベンチの親が子の zen.exe へ渡す。環境変数では渡さない)、メッシュレット cook の変種 `--meshlet-variant <印>`(実験用。印の解釈は
  C++ の `ApplyMeshletBuildVariant` = MeshletCookQuality.md §51.12。StaticMesh の cook のキーに足すので変種ごとに別の product。運用中の Cooked と
  混ぜないよう `--cook-cache-dir` と一緒に使う。`cook --runtime` は cooked ディレクトリに `CookRun.json`(条件とビルド情報)を書く)。ベンチの親が子に付ける `--bench-child` / `--bench-cold-cache <dir>` は内部用。
  プロジェクト無しのコンテンツルートは `--content` で明示したときだけ(暗黙の既定は無い)。
- **人間向け**(既定): 診断 Info は stdout、Warning/Error は stderr(`warning: ` / `error: ` 接頭辞)。結果は `Summary` または整形 JSON。
- **`--json`**: stdout に次の envelope を **1 個だけ**出す。それ以外は 1 文字も出さない。
  ```json
  { "ok": true, "operation": "cook", "host": "headless", "result": { … }, "diagnostics": [ { "level": "info", "message": "…" } ] }
  { "ok": false, "operation": "cook", "host": "headless", "error": { "code": 1, "message": "…", "type": "OperationException" }, "diagnostics": [] }
  ```
  `host` = 実行したホスト(`headless` = この zen.exe / `editor` = 実行中のエディタ。§3.1)。同じ op でもエディタの有無で実行者が変わるので必ず載せる。
- **機械的保証**: `Program` 冒頭で生の stdout `Stream` を退避し `Console.SetOut(Console.Error)` する。envelope と MCP トランスポートは
  退避したストリームにのみ書く。第三者コード(cooker・プラグイン)が `Console.WriteLine` しても stderr に落ちる。
- **終了コード**: 0 成功 / 1 失敗 / 2 引数エラー / 3 エディタ未接続 / 4 eval 例外 / 5 timeout / 6 実行方針で拒否。
- どこで実行するかは振り分け(§3.1)が決める。`Target=Editor` は発見ファイル(§4)経由で実行中エディタへ。未接続なら 3。
- 索引走査(`IContentStore.ScanAsync`)は、この zen.exe で実行するときだけ。`--help` とエディタへ送る op では走らない。

### 3.1 実行ホストと振り分け(2026-10-04)

入口・振り分け・実行ホストの 3 層に分ける。**MCP と CLI は入口**であって、どこで実行するかを知らない。

```
入口        CLI | MCP(stdio)                                  ← zen.exe(CliAdapter / McpAdapter)
振り分け    状態の持ち主で宛先を決める                         ← zen.exe(OperationRouter)
実行ホスト  エディタコア(エディタ = UI あり | zen.exe = UI 無し) | ランタイム(エディタ経由)
```

**プロセスの役割**: エディタ = 編集セッション(未保存の状態・Undo・表示)の唯一の持ち主。zen.exe = 入口と振り分けを持つ exe で、
エディタが無いときは**UI の無いエディタコア**として同じ処理を自分で実行する(§6f.3。2026-10-25 まではファイルを直接読み書きする別の実行ホストだった)。
実行ホストの中身は 1 つ(`ZenEditor.Core` の `ContentModule` + `EditorServicesModule`: `IAssetManager` / `ISceneService` / Undo / メインスレッド)で、
違いは UI があるかと、応答の `host` だけ。エディタ自身の GUI 操作は zen.exe を通らない(向きは zen.exe → エディタの一方通行)。
MCP をエディタへ埋め込まない理由: stdio のセッションを zen.exe が持つのでエディタの再起動をまたげる・エディタ無しでも同じ入口で cook 等が動く・
接続先を発見ファイルから引くのでポート設定が要らない。

**振り分けの規則**(`OperationRouter`。宛先 = その op が触る状態の持ち主):

| op | 条件 | 実行先 |
|---|---|---|
| 編集セッション / ランタイムの状態を触る | `Target = Editor`(選択・開いている文書・`game.*`・`viewport.*` …) | エディタ(無ければ未接続 = 3) |
| アセットを書く | `Target = Headless`・`ReadOnly = false`・`WritesAssets = true`・`RunsInCallerProcess = false`(= `OperationDescriptor.EditorOwnsWrites`) | エディタが生きていればエディタ、無ければ zen.exe |
| アセットを書くが呼び出しプロセス固定 | `RunsInCallerProcess = true`(一括の書き換え・取り込み: `resave-assets` / `migrate-*` / `assets.import` / `level.import-scene` / `reimport-scene` / `bake-placement` / `placement.override`) | zen.exe。エディタが生きていれば注意を診断に足す(下) |
| アセットを書かない | `WritesAssets = false`(`cook` / `bench.*` / `runtime.run` / `editor.start` / `cas.gc` / `placement.heatmap` / `assets.verify-hashes`) | zen.exe |
| 読み取り | `Target = Headless`・`ReadOnly = true` | zen.exe(**保存済みのファイル**を読む。エディタの未保存の変更は含まない。レベルの一覧は zen.exe の中でそのレベルを開いて読む) |

- **書き込みを委譲する理由**: エディタは外部からのファイルの上書きを検知して読み直さない(`ContentDatabase` の監視は作成・削除・改名だけ)。
  ロード済みの実体を使い回して保存するので、エディタが開いているアセットを zen.exe が直接書くと、次の保存で古い内容に戻る。
  委譲すればエディタが開いている実体へ当たり、dirty・Undo・表示が GUI の編集と同じ経路に乗る。
- **呼び出しプロセス固定の op の注意**: エディタが生きている間に走ると、エディタがロード済みのアセットは読み直されない。振り分けが
  応答の診断に Warning を足す(開き直す / エディタを再起動する)。自分を子プロセスで起動する計測(`bench.*`)は `WritesAssets = false` で、
  エディタのプロセス内では走らせない。
- **新しい op を足すとき**: アセットを書く op は既定で委譲される。ハンドラを `ZenEditor.Operations.Headless` に置いて
  `AddHeadlessOperationHandlers` へ登録する(無いと、エディタ起動中だけ「ハンドラが無い」で落ちる。テスト
  `OperationRoutingTests.EveryDelegatedOperation_HasASharedHandler` が検出する)。委譲できないものは上の 2 つの属性で宣言する。
- **スレッド**: アセットを書く op はメインスレッドで走る(`EditorOwnsWrites` の op は `Affinity = Any` を `Main` として扱う。エディタでは UI スレッド)。
  AssetManager・Undo の履歴・ブラシと同じスレッドで直列になる。zen.exe では**メインスレッド**(`MainThreadInvoker`。UI スレッドの代役の専用スレッド 1 本。
  §6f.3)がその役で、同じ op は zen.exe でもこのスレッドで走り、await の継続も戻る(2026-10-25。それまでは呼び出しスレッドのままだった)。
  加えて、アセットを書く op は**ホストの中で 1 つずつ**実行する(`OperationInvoker` が直列化する)。ハンドラは途中で await する
  (ロード待ち・保存)ので、UI スレッドで走るだけでは要求どうしが交互に進み、同じアセットへの部分更新が後勝ちで消える。読み取りは並行のまま。
- **実行方針**: 委譲する op は zen.exe の `OperationInvoker` を通らないので、振り分けの手前でも判定する(呼び出し側の `--read-only` / `--deny` が
  委譲で外れない)。エディタ側は自分の方針で重ねて判定する = 厳しい方が勝つ(AgentOperations.md §8)。
  契約が手元に無い op(エディタだけが公開するプラグインの op)は MCP が生の JSON-RPC で送り、振り分けを通らないので、送る前に
  `OperationRouter.CheckRemote`(名前・readOnly・capability で判定 = `IRemoteOperationPolicy`)を通す。
- **ローカルファイルの引数**: 呼び出し側のファイルシステムのパスを取る引数(`--graph-file` / `--image` / heightmap / TOML)には契約で
  `[LocalFile]` を付ける。振り分けはエディタへ送る前に、zen.exe の作業ディレクトリで絶対パスにする(エディタの作業ディレクトリは exe の場所なので、
  相対パスのままだと見つからないか別のファイルを読む)。仮想アセットパスには付けない。

**アセットを書く op の入口**(`AssetEditing`。`ZenEditor.Operations.Headless`。2026-10-25、#89 段 1-c): zen.exe とエディタで**同じ 1 つ**。
`IAssetManager` がロードした共有実体を開き(`OpenAsync<T>`)、保護(`AssetEditGuard`)を通し、後始末(`AssetEditCommitter`: dirty → 表示へ通知
`IAssetEditObserver` → Undo 1 段 → 保存)で確定する。実体を作り直す op は `ReplaceAsync`(ロード済みの実体も差し替える。タブが開いている・
未保存の変更がある・ストローク中は拒否)。応答の `host` は合成ルートが登録する `OperationHostName`(zen.exe = headless / エディタ = editor)。
それまでの「確定の窓口」(`IAssetEditHost` の実装 2 組: ヘッドレス = ファイル直書き / エディタ = 共有実体)は廃止(§6f.3)。zen.exe でも
Undo の履歴は積まれる(誰も使わないだけ)。GUI のセッションが無いアセットの保存は、保存の間だけ一時セッションを登録して開いたときの
ヘッダの編集用メタ(取り込みの記録)を焼き直す。

- 開いてから確定までの間に await しない(メインスレッドの 1 区間で「検査 → 書き換え → 確定」を済ませ、他の編集と直列にする)。
- Undo の中身は分野が作る(地形 = `TerrainStackSnapshot` で行 / 層 / bulk の前後を写す)。積む先だけが共通。
  bulk はファイルの位置を指す遅延読みなので、変更で地形から外れる bulk(消した行 / 層・差し替えた手描き)は**確定(保存)の前に**読み込む
  (`PinBulksNotIn`)。保存でファイルから消えた後では Undo が中身を戻せない。
- `ReplaceAsync`(エディタ)は先にそのアセットのロードを済ませる(進行中のロードへ合流する)。ロードの途中でファイルを書き換えると、
  置換前の実体が後から登録され、その保存で置換が戻るため。
- **編集タブ(セッション)が開いているアセット**も書く(2026-10-25、#89 段 1-b。それまでは型ごとの `AllowOpenSession` で拒否していた)。
  op はエディタと同じ共有実体を書き、開いているタブはそれに追従するのが規則(§6f.3)。実体を作り直す置き換えだけはタブが開いていれば拒否する。
- **ストローク中のアセット**は拒否する(`AssetEditLocks`)。Field の手描きのブラシは開始時に行の bulk を写し、終了で丸ごと差し替えるので、
  その間に op が書くと変更が消える。バッチが 2 秒来ていないストローク(終了通知の取りこぼし)は、op が来た時点で確定して占有を解く。
  高さのブラシ(`TerrainEditContribution`)は占有していない(未対応)。
- 対話的な道具(ブラシのストローク進行・途中表示)はエディタ専用のまま。計算(`TerrainPaintBrush`)は分野ライブラリで共有済み。

**レベルを読み書きする op の入口**(`LevelEditing`。`ZenEditor.Operations.Headless`。2026-10-25、#89 段 1-d): こちらも zen.exe とエディタで**同じ 1 つ**。
対象は**常に `ISceneService` が開いている文書**(GUI と同じ Undo・dirty・拡張 = Prefab の配置)。開いていなければ開く(= エディタでは表示中のレベルを切り替える。
UE / Unity の LoadLevel と同じ)。ファイルから組んだ別の文書は作らない(ユーザー決定 2026-10-25)。真実 = SceneEditModel.md §4・§5。
- 開いているレベルに**未保存の変更がある・操作の途中**(ドラッグ)なら切り替えを拒否する(GUI は保存を聞くが、op は聞けない)。検査は読み込みの**前と後**
  (`PrepareSceneAsync` → 再検査 → `ActivateScene`。読み込みを待つ間に GUI が編集しうる)。後の検査で拒否したら組んだ文書は `EntityDocument.Discard()` で捨てる。
- 同じレベルを並行して開く(読む op は直列化されない)と、後の方は開いている文書に合流する(組み直すと共有実体の派生個体を剥がす)。
- `--no-save` は開いている文書に未保存の変更として残る(GUI で編集して保存しないのと同じ。zen.exe ではプロセスが終わるので消える)。
- 読み取り(一覧)も同じ入口で開くが、操作の途中でも拒否しない(何も当てないので Undo の単位に混ざらない)。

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
- **エディタのカタログ** = 編集セッション / ランタイムを触る op(Target = Editor)+ アセットを書く op(委譲されてくるもの。§3.1)。
  契約は本体(`ZenEditor.Operations`)+ プラグインのアセンブリ(`PluginManager` が `OperationContractAssembly` として DI に登録する)。
- **待ち受けの有効 / 無効**: ユーザー設定 `OperationsUserSettings.Enabled`(Preferences > 外部からの操作。既定オン)。オフでも
  `zen editor start` で起動したエディタは待ち受ける(起動引数 `--operations`)。127.0.0.1 のみ・認証トークン必須は変わらない。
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
- 書き込みの結果には `host: editor|headless` の行を付ける(§3.1)。
- 登録例: `claude mcp add zen -- <path>/zen.exe --project <path>.znproj mcp`
- **クライアント設定の生成**: `zen --project <p> mcp config`(op `mcp.config`)が `{"mcpServers": {"zen": {"command", "args"}}}` を出す。
  エディタのメニュー Help > Copy MCP Client Config も同じ文面をクリップボードへ入れ、制御 API の状態(待ち受け中のポート / 止まっている)を
  知らせる。ポートは書かない(エディタの接続先は発見ファイルから引く = エディタの再起動で設定が古くならない)。
  引数なしの `zen mcp` だけがサーバーで、`zen mcp <下位コマンド>` は通常の op。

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
| ~~`level entity create / set / component add …`(headless)は Prefab 資産にも効く~~ → 2026-10-27 の main 取り込みで**無し**(レベルの op は開いている文書へ当てる形になり、ファイルから組む `LevelEditFiles` が消えた。#89 段 1-d)。Prefab を op で組む口は、Prefab をエディタコアの文書として開けるようにしてから足す | 2026-10-26 |
| `runtime.run <level> [--frames N] [--screenshot-frame N] [--at "frame:line;line" …] [--experience path\|guid\|none]` | **Headless**: エディタ無しで cook→Zen-Entry 起動→撮影→終了。スクリーンショット・ログ末尾(警告/エラー)・終了コードを返す(MCP は画像も)。撮影フレーム既定 = frames-10、ただし `--at` の app.quit がそれより早ければ quit と同じフレーム。`--experience` は起動構成の差し替え(ランタイムの `--experience`。無人検証用の構成を既定の資産に焼き込まず引数で選ぶ。仮想パスなら cook の閉包にも入れる) |

- ランタイムのコンソールに `app.quit`(次フレームで終了)を追加。`console exec app.quit` / `--exec-at=140:app.quit` で止められる。
- ランタイムの起動時コンソールは `--exec-at=<frame>:<line;line…>`(複数指定可)の 1 種類。旧 `--exec`(1 フレーム目)と
  `--exec2`/`--exec2-frame` は削除(「2 個目」に意味がなく 3 個目で破綻する)。実行結果(「不明なコマンド/変数: …」含む)は
  必ず LogEngineLoop へ出す(2026-09-27 まで戻り値を捨てていて、存在しないコマンドが無音だった)。
  これはランタイムの起動引数であってエージェントの入口ではない: エディタ無し(`runtime.run`)では EditorLink が無く
  実行中に `console.exec` を送れないため、runtime.run が内部で組み立てる。エディタありは MCP の `console_exec` を使う。
- 典型のエージェント手順: `runtime launch` → `viewport screenshot` / `console exec …` / `game …` → `console exec app.quit`。
  エディタを立てたくない/CI は `runtime run` 1 発。

## 6e. ランタイムへの直結(未実装・2026-10-04 の調査)

ランタイム宛ての op(`game.*` / `console.exec` / `viewport.screenshot` / `input.inject`)は、エディタが要求をパケットにして転送しているだけで
(`RuntimeRequestBridge` → `RuntimeChannel`)、状態の持ち主はランタイム。エディタ無しでも原理的に実行できる。確かめたこと:

- `ZenEditor.Ipc`(`RuntimeChannel`)は Avalonia を参照しない(依存 = Mathematics / Primitives)。ハンドラも App ではなく
  `ZenEditor.Operations.Editor` にあり、依存は `RuntimeChannel` だけ。
- 接続の向き: エディタ側が listen し、ランタイムが `--editorlink=<port> --launch=<id>` で繋ぎに来る。Standalone Game は
  `--project --level --play` で cook 済みのレベルを自分で読み、同じリンクで `game.*` に応える(RuntimeTargets.md §8 で実機確認済み)。

実装するなら: zen.exe が `RuntimeChannel` を持ち、cook → `Zen-Entry --editorlink` 起動 → 既存のランタイム宛てハンドラを自分のホストに登録する。
決めること: (1) 接続を持ち続ける常駐プロセスが要る(`zen mcp` のセッション、または専用の常駐。1 回で終わる CLI 呼び出しでは持てない)、
(2) ランタイムのリンク先は 1 つ = エディタと zen.exe が同じランタイムを同時には持てない(エディタ起動中はエディタ経由のまま)、
(3) 振り分けに「ランタイムの状態 → エディタが無く、自分がランタイムを持っていれば自分」の規則を足す(今は Target = Editor で常にエディタ)。

## 6f. アセットの中身を型を問わず読み書きする操作(値の編集 `assets.*` / 木の構造編集 `world.*`・`entity.*` = C# API と同じ語彙)(設計・2026-10-25、#89)

### 6f.1 なぜ
今の書き込みは「アセットの型 × 作業」ごとにハンドラがある(`level.set` / `level.entity.*` / `level.component.*` はレベル限定、
`assets.describe/get/set` は ScriptData 限定、`material.*` / `texture.set` / `terrain.*` は型ごと)。ハンドラの無いものは外から触れない。
Prefab はレベルと同じ `EntityAsset` に乗るのに、入口が `LevelAsset` 限定(`LevelEditFiles.Open`)で「not a Level asset」になり、CLI / MCP から中身を
作れなかった(RPG サンプルで敵の Prefab が作れなかった)。継ぎ足しではなく、**型を問わない汎用の読み書き 1 組**に作り直す(ユーザー決定 2026-10-24)。
他ツールも同じ形(UE の `ObjectTools` = 任意オブジェクトの get/set、DCC の `setParms` = 名前で値を置く。領域ごとのツールは「処理」だけ)。

群は**作業の種類**で分ける(ユーザー決定 2026-10-25): **値の編集**(詳細パネルの項目を書き換える。ScriptData もテクスチャもレベルのコンポーネントも同じ操作)は
`assets.*`、**World の木の構造編集**(エンティティを作る・消す・親を付け替える、コンポーネントを足す/外す、Prefab を置く。Undo の単位・選択との連動・
配置された Prefab の派生個体・requires の解決など、値の編集に無い規則が全部ここにある)は `world.*` / `entity.*`(C# API と同じ語彙。§6f.4)。Prefab を作るのも同じ規則の中(空 = `assets.create Prefab`、部分木から = `entity.to-prefab`)。
`world` = エディタで開いている World(`EditorWorld`。文書はその authoring で、SceneSync がそこへ流す)か、`<asset>` で指したレベル / Prefab の文書
(Prefab は World の断片のテンプレート)。実行中のゲームの世界は今までどおり `game.*`(GameVerificationLoop.md)で、`world.*` は触らない。
既存の `scene.dump` / `scene.snapshot` / `scene.diff` / `scene.summary`(開いている World の読み取り)も `world.*` に寄せる(段 5 で別名に)。

### 6f.2 対象の指し方(1 つの参照の形)
`asset`(仮想パス。今と同じ)+ `object`(アセットの中の場所。`/` 区切りの文字列)。

**正規形(明示の形)。** セグメントは `/` 区切りで、先頭の語で種類が決まる。応答・`change` はこの形で返す。

| `object` | 指すもの |
|---|---|
| (省略・空) | アセット本体(ScriptData の値、`EntityAsset` の `Name`、Texture の `Compression` … = 詳細パネルに出る項目) |
| `e12` | エンティティ(永続 id)。セグメント**全体**が `e[0-9]+` のときだけ id。`EntityAsset` だけ |
| `e12/c3` | そのコンポーネント(永続 id。セグメント全体が `c[0-9]+`) |
| `e12/type/TransformComponent` | 型名で指すコンポーネント。そのエンティティに **1 個だけ**のときに限る(複数なら失敗 + `c<n>` を hint)。今の `level set` と同じ規則 |
| `e12/c3/fields/_rotation/_x` | コンポーネントの中のフィールド。構造体は `/` で中へ、配列の要素は `items[0]`(添字はセグメントの末尾に付ける) |
| `fields/_acceleration` | アセット本体のフィールド |
| `names/Root/Turret/Barrel` | **名前の経路**(ルートからのエンティティ名)。各段で 1 件に解決できるときだけ(重複は失敗 + `e<n>` を hint)。名前に `/` を含むエンティティはこの形では指せない(id を使う) |
| `e12/names/Barrel` | エンティティからの相対の名前の経路 |

**予約語と使えない名前(明示の形の衝突を無くす規則)。**
- `type` / `fields` / `names` と、id の形(`e[0-9]+` / `c[0-9]+`)は**予約語**。エンティティ・コンポーネントを指す位置では常にその意味で読み、
  名前として解釈しない。予約語と同じ名前のエンティティは名前の経路では指せない(id で指す。`entity list` が id を出す)。
  **`fields/` 以降は予約語を判定しない**(全部をフィールド名と添字として読む。`fields/type` / `fields/e12` はその名前のフィールド)。
  フィールドの経路は `object` の終端なので、その後に別の種類が続くことはない。
- `names/` は**それ以降を名前として読む**。名前の経路の途中で予約語が出たら、そこで名前の経路が終わり、予約語の意味に切り替わる
  (`names/Root/Turret/type/LightComponent` = `Turret` のコンポーネント)。名前の経路の終端はエンティティであり、その後に `c<n>` / `type/` / `fields/` /
  `names/` を続けられる。
- フィールド名は識別子(英数字と `_`。C++ / C# の宣言名)なので `[` と `/` を含まない。よって `items[0]` の `[0]` は常に配列の添字。
  セグメントの末尾の `[n]` は添字、それ以外の `[` は引数エラー。

**省略形。** 人と AI が書きやすいように、`type/` と `fields/` と `names/` は省ける: エンティティの後の語は「コンポーネントの型名 → 子の名前」の順に試し、
本体直下の語は「フィールド名 → ルートのエンティティ名」の順に試す。**2 つ以上に解釈できるときは失敗**し、明示の形を hint で返す(例: 子の名前と型名が
同じ `Light`、フィールド名と同じ名前のルート)。黙ってどちらかに倒さない。予約語の形の語(`e12`)は省略形でも常に予約語として読む
(= 明示の形を返した値は、そのまま入れ直しても同じ対象に解決する)。

- id の形 `e<n>` / `c<n>` は `world entity list` が出す値。応答は常に明示の形で返す(`object` の正規形 = id + 明示の語)。
- 値の中の参照は今の形のまま: アセット参照 = GUID 文字列(`""` = なし)、シーンのオブジェクト参照 = `SceneObjectRef` の文字列。
  §6f.4 の `assets.set` では加えて **`{"path": "/Game/..."}`(アセット)/ `{"id": 12}`(同じ文書のエンティティ)** を受け、ハンドラが解決して
  今の形へ直す(AgentOperations.md §6 の `x-ref` に「受ける形」として載せる)。名前での参照(`{"name": …}`)は 1 件に解決できるときだけ。
- 応答の `change.affected[]` は **`{ kind, asset, object, fields }`** を共通の契約にする(AgentOperations.md §1 の envelope も同じ)。
  `asset` を別の欄に持つので、`txn` が複数のアセットの差分を合成しても、どのアセットの `e12/c3` かが残る。本体への変更は `object` が空。
  `OperationChangeEntry(Kind, Asset, Object, Fields)`(段 3-a、2026-10-26。旧 `Path`(`<asset>:<name>#<id>/<Type>#<id>`)は無い)。
  `fields` の鍵は項目の経路(`_rotation._x`、配列の中は `items[2]`)。

### 6f.3 実行ホストは 1 つ(エディタコア)— 確定の窓口を無くす(ユーザー決定 2026-10-25)
2026-10-25 までは実行ホストが 2 つ(zen.exe = ファイルを直接読み書き / エディタ = 開いている実体・文書)あり、その差を**確定の窓口**
(`IAssetEditHost` / `ILevelEditHost`)の実装 2 組が吸収していた。この層は Zen 固有で、UE(コマンドレットも UI 無しでエディタ本体を起こす)にも
Unity(`-batchmode` もエディタのコードそのまま)にも無い。両者は**エディタのプロセスが唯一の実行ホスト**なので、ホストの差を隠す層が要らない。
Zen も同じ形にした(段 1。1-a〜1-d、2026-10-25):

- **zen.exe のヘッドレスは「UI の無いエディタコア」**。`ZenEditor.Core` の `ContentModule`(`IAssetManager` / `IAssetTools` / 取り込み)と
  `EditorServicesModule`(`ISceneService` / `IAssetSessionRegistry` / Undo)は、zen.exe も元から登録していた(`CliComposition` → `DataModules.Create()`。
  `ContentDatabase` の監視も zen.exe に居る。Core は Avalonia を参照していない)。変えたのは**編集の処理がそのサービスを使う**ことで、登録を増やしたのではない。
  ファイルを直接読み書きする経路(`HeadlessAssetEditHost` / `HeadlessLevelEditHost` / `LevelEditFiles`)は無い。
- ハンドラは **`IAssetManager`(ロード・保存)と `EntityDocument` / リフレクション(`PropertyValuePatch` / `JsonPropertyWriter`)を直接使う**。
  「開いていれば文書、開いていなければファイルから組んで差し替える」という分岐は無い: 文書は常に `IAssetManager` がロードした
  共有実体から作り、GUI のセッションが付いているかどうかはセッション台帳(`IAssetSessionRegistry`)が知っている。
- **消したもの**: `IAssetEditHost` / `ILevelEditHost` と実装 4 つ(`Headless*` / `Editor*`)、`AllowOpenSession` / `OpenSessionHint`、
  `LevelEditFiles`(ファイルから文書を組む)、`HasUnloadedExtensions` の拒否。**残した名前**: `LevelEdit` / `LevelView` は `LevelEditing` が返す
  「開いた文書 + 経路 + 切り替えたか」の型として残っている(窓口ではない)。実体を作り直す op の `ReplaceAsync` は `AssetEditing` にある(下の「置き換え」)。
- **残すもの**: 振り分け(§3.1。状態の持ち主がエディタなら zen.exe はエディタへ委譲する = UE / Unity の「実行中のエディタに頼む」と同じ構図)、
  ストローク中の拒否(`AssetEditLocks`)、UI スレッドでの直列実行(エディタの中)、応答の `host`。
- **Prefab の編集タブ**: Prefab エディタも `EntityDocument` を編集入口にしているので、開いている文書へ当てれば GUI と同じ Undo・dirty・表示の追従に乗る。
  そのための下回り = 開いている `EntityDocument` を**アセット id から引く口**(今あるのは `ISceneService.ActiveDocument`(レベル 1 つ)と
  `EntityDocument.FindOwning(entity)`(個体から。弱参照の表で、一時的な文書も混ざり、閉じたことを管理しない)だけ)。
  Core の DI サービス **`IEntityDocumentRegistry`**(アセット id → 開いている文書。`IAssetSessionRegistry` と寿命をそろえる)を足し、Prefab エディタの
  Integration が文書を作るときに登録・`Detach` で外す。レベルは `ISceneService` が同じ台帳へ登録する(開く・閉じる・**文書の切り替え**・
  **初回保存で id が決まったときの登録し直し**)。View から ViewModel を探らない。プロセスが落ちれば台帳もメモリごと消える。
- **段 1 の最初に確かめたこと(2026-10-25 計測、RPG の `PL_Town`、25 エンティティ / 59 コンポーネント、Debug)**: 今のファイル直読み経路は
  `level entity list` 0.31 s / `level set --dry-run` 0.33 s(起動 0.25 s を含む = 処理 60〜80 ms)。エディタコア経路(`bench level-open --warm` の内訳)は
  `Level.Open` 36 ms = `Asset.Read` 3.5 + `Hydrate` 5.3 + `Extension` 3.5 + `BuildDocument` 8.5 + `SceneSync.Snapshot` 11(op には不要)。
  = `IAssetManager` でロードしても遅くならない(同等か速い)。cook-on-resolve(1.3〜3.2 s)は SceneSync が引き起こすもので、op の経路には乗らない。
  注意: ビルドしたての `zen.exe`(apphost)は AV の検査で起動に 22 s かかる。計測は `dotnet zen.dll` で。

**段 1 の契約(窓口を消しても保つもの)。** 窓口やオプションの名前は残さないが、その保護は Core の 1 つの入口(仮に `AssetEditGuard`)へ移す。
**検査の順序は今のまま**: ロードを待ってから(進行中のロードには合流)検査し、**検査 → 書き換え → 確定の間に await を挟まない**(メインスレッドでも
`await` 中にタブが開く・ストロークが始まる割り込みは防げないため。今の `EditorAssetEditHost.OpenAsync` の順序)。Guard は**書き込みだけ**に掛ける
(一覧などの読み取りは、ドラッグ・ストローク中でも拒否せず、開いている未保存の文書を読む。今の `ReadAsync` と同じ):
- **メインスレッド**: Undo の履歴は作ったスレッド以外からの変更を拒否し(`UndoRedoHistory.EnsureMutable`)、`AssetManager` はロードの呼び出し・継続とも
  UI スレッド前提。エディタでは UI スレッドがこれ。**zen.exe にもメインスレッド 1 本と、その上で継続を走らせる `SynchronizationContext` を設ける**
  (サービスの生成・ロード後の編集・保存後処理をそこで行う。MCP のセッションで要求が別スレッドから来ても、書き込みはこのスレッドへ投げる)。
  読み取り op は並行のまま(§3.1)だが、文書を読むものは同じスレッドで読む(編集中の木を別スレッドから覗かない)。
- **編集タブが開いていても書く**(ユーザー決定 2026-10-25): UE / Unity と同じく実体は 1 つで、op はエディタと同じ共有実体
  (`IAssetManager` がロードしたもの。各エディタも `LoadAssetAsync` で同じ実体を得ている)を書き、**開いているエディタはその実体に追従しなければならない**。
  追従しないエディタがあれば、それはそのエディタの不具合として Issue にして直す(op 側で拒否して隠さない。型ごとの `AllowOpenSession` は廃止)。
  Guard(`AssetEditGuard`)に残す条件は UE にも相当物があるものだけ: **操作の途中**(ストロークの占有 `AssetEditLocks`、文書の `Undo.IsComposing`)と、
  下の置き換えの未保存の変更。
- **置き換え(中身を作り直す op)の保護**: `material.create --replace` のように実体を作り直す op は、タブが開いている(タブは古い実体を持ち続け、
  その保存で置き換えが戻る)・未保存の変更がある(捨ててしまう)・ロードが進行中なら拒否する。進行中のロードには合流し、終わってから再検査する。
  書き出しと実体の差し替えは `IAssetManager.Replace`(Core。同期 = 検査から差し替えまで await を挟まない)。
- **`--no-save` の後の状態**(1-d で型ごとの不揃いは解消): どの型も **変更・dirty・Undo をメモリに残して保存だけ省く**(GUI で編集して保存しないのと同じ)。
  レベルは `ISceneService` が開いている文書に残る(1-d。ユーザー決定: ファイルから組んだ一時文書は作らない)。共有実体を直接書く型(地形・ScriptData・
  マテリアルの値など)も同じ(`AssetEditingTests` が検証)。zen.exe ではプロセスが終わるので、残っても誰も見ない。
  GUI のセッションが無いアセットの保存は、保存の間だけ一時セッションを登録する(`AssetManager.SaveAsync` が `PrepareForSave` を呼ぶのは登録済みセッションだけ)。
  ヘッダの編集用メタ(取り込みの記録)は `SaveAsync` がセッションに無ければ今のファイルから引き継ぐ。
- **受け入れ条件(今の実装が持つ振る舞い)**: 地形の `PinBulksNotIn`(確定前に bulk を読み込む)/ 確定・Undo・Redo で dirty と `IAssetEditObserver` の
  通知が飛ぶ / `Undo.IsComposing`(ドラッグ中)とストローク中の拒否 / 削除で選択から外す(`EntityEdits.Apply` に選択サービスを渡す。
  `EntityDocument` だけでは起きない)/ レベルは `ISceneService.ActiveDocument` の文書を使う(台帳 `IEntityDocumentRegistry` は段 3)。
  旧「拡張のデータを読み込んでいない文書では削除を拒否」(`HasUnloadedExtensions`)は、文書が常に拡張を載せて開くので不要になり消した(1-d)。
  参照先の Prefab が読めない配置が木に無い問題は別(#136: Unity の Missing Prefab と同じくプレースホルダとして木に実体化する)。
- **テスト**: 共通実装になっても「GUI のセッションあり / なし」の両方の条件を残す(統合して消さない)。
- #90(`EntityAsset.Persisted` の getter の副作用)は別 Issue のまま(この設計では `IAssetManager` のロード・保存に乗るので、#90 の
  「シリアライザとの接点をどこに置くか」は `AssetManager` の前後に決まる)。

### 6f.4 操作の表(実装は段ごと。段 1 はホストの統一(§6f.3)。既存の op は段 5 で別名にする)
**名前の規則(ユーザー決定 2026-10-25)**: 操作 API の語彙は **Zen の C# API の語彙と同じ**にする(Unity の MCP が `GameObject.Find` / `AddComponent` /
`Instantiate` を、UE の公式 MCP が `UFUNCTION(AICallable)` の関数を、DCC の MCP が `hou` / `cmds` / `bpy` をそのままツールにしているのと同じ理由:
スクリプト API を知っていれば迷わない)。群は C# の型(`World` / `Entity`)、名前はメソッド名の kebab-case(`World.CreateEntity` → `world.create-entity`、
`Entity.AddComponent` → `entity.add-component`)。既存の `level.import-scene` / `bake-placement` と同じ 2 段の形。
**C# に無い操作を足すときは、先に C# の名前を決めてから op にする**(逆向きにも効く: #111 の型・タグで探す口、#113 の名前・親・子は、この表の名前で C# に足す)。
編集専用で C# に相当が無いもの(`duplicate` / `to-prefab` / `open` / `new` / `save` / `build`)もこの形に乗せる。CLI は `zen world find-entity`、MCP は `world_find_entity`。

| 段 | op | C# | 中身 | 置き換える今の op |
|---|---|---|---|---|
| 2 | `assets.describe <asset> [object]` | — | 型・フィールド(型・制約・既定値・今の値)。対象がエンティティなら名前・親・子・コンポーネントも(= `entity.describe`)。今の op を全アセット型に広げる。応答に `object`(正規形)と `kind`(asset / field / entity / component) | `assets.describe`(ScriptData 限定) |
| 2 | `assets.get <asset> [object]` | プロパティの読み(`c.Rate`) | 今の値(JSON。`world list-entities --components` / `assets set` と同じ形)。項目は `object` の `fields/Rate`(省略形 `Rate`)で指す(`--field` は作らない: 指し方は 1 本の経路。Unity の `SerializedObject.FindProperty(path)` / UE の `PropertyPathHelpers` と同じ) | `assets.get`(ScriptData 限定) |
| 2 | `world.find-entity [asset] <query> [--type T] [--in <object>] [--max N]` | `World.Find(name)` + #111(`Find<T>` / タグ) | 名前(部分一致 / glob)・型(派生を含む)・部分木で探し、**一致した個体の id・名前・名前の経路・コンポーネント型だけ**を返す(軽い。`object` にそのまま使える)。`assets.find` の World 版 | なし(`level.entity.list --name` で代用していた) |
| 2 | `world.list-entities [asset] [--entity <object>] [--depth] [--name] [--type] [--components] [--max-entities]` | #113(`Entity.Children`) | 木を読む(階層・コンポーネント・値。再帰・派生型・件数の上限と打ち切り・未展開の Prefab の通知)。引数と応答は `level.entity.list` を引き継ぐ | `level.entity.list` |
| 2 | `entity.describe [asset] <object>` | #113(`Name` / `Parent` / `Children` / `GetComponent`) | 名前・親・子・コンポーネント(型と id)。`assets.describe` の対象がエンティティのときと同じ中身の別名 | なし |
| 3 | `assets.set <asset> [object] <json> [--no-save] [--dry-run] [--txn]` | プロパティの書き(`c.Rate = x`) | 書いたフィールドだけ(今の op を全アセット型 + `object` に広げる)。`object` が本体・コンポーネントなら JSON オブジェクト(部分書き)、1 項目(`fields/Rate` / `e1/c2/fields/_radius`)ならその値(配列の要素は指せない = 配列は丸ごと)。検証(名前・型・範囲・参照)→ 成功したときだけ適用 → 確定。面は読み(describe / get)と同じ、検証と変更の計算は `PropertyValuePatch` 1 つ(ScriptData も)、書き戻しだけ型ごと(ScriptData = エンコード、CLR = `ConfigReflector.WriteValues` で書いた項目だけ、コンポーネント = 文書の `SetComponentValuesChange`)。レベル / Prefab の本体(`Name`)は書けない(引数エラー。文書の Undo に乗らないため)。応答の段階は `assets.set` の全部を持つ: `validated / applied / undo / saved / reloadedEditor / reloadedRuntime / host / change`(対象に無い段階は `n/a`)。変更が無ければ適用も保存もしない | `level.set` / `assets.set` / `texture.set` |
| 3 | `assets.save <asset>` / `assets.save --all` | — | dirty なアセットを保存(エディタ = セッションの保存と同じ経路)。保存した一覧と保存できなかったもの(ロック・読み取り専用)を返す。**保存のように状態に意味のある操作は一級の op にする**(GUI のメニューを名前で叩く `command.invoke File.SaveLevel` は Unity の `execute_menu_item` と同じ逃げ道で、退役させる) | `command.invoke File.SaveLevel` / `File.SaveAll` |
| 3 | `world.create-entity [asset] [--name] [--parent <object>] [--index] [--components A B]` | `World.CreateEntity(name)` | 組み立てと検証は GUI と共通の `EntityEdits`(requires の解決。SceneEditModel.md §5) | `level.entity.create` |
| 3 | `world.spawn-prefab [asset] <prefab> [--parent <object>] [--position …]` | `World.SpawnPrefab(prefab, parent)` | World に Prefab の個体を置く(編集時 = 配置: 参照 + 疎な上書き。`PlaceInLevelCommand` と同じ。違いは実行ホストで、語彙ではない) | なし |
| 3 | `world.open <asset>`(Target = Editor)/ `world.new <path>` | — | エディタでレベル / Prefab のタブを開く(開いている World を切り替える)/ 新しいレベルを作って開く | なし(`editor.eval` 頼み)/ `assets.create Level` + 手で開く |
| 3 | `entity.add-component [asset] <object> <型名>` / `entity.remove-component [asset] <object>` | `Entity.AddComponent<T>()` / `RemoveComponent(c)` | requires の解決・1 個だけの型の拒否・Prefab 個体の上書きの記録は今の `level.component.*` と同じ | `level.component.add / remove` |
| 3 | `entity.set-parent [asset] <object> [--parent <object>] [--index]` | `Entity.SetParent(parent)` | 自分や子孫の下へは付けられない(GUI のドラッグと同じ検査) | `level.entity.reparent` |
| 3 | `entity.destroy [asset] <object>` | `Entity.Destroy()` | 子孫ごと消す(配置された Prefab のルートなら配置ごと) | `level.entity.delete` |
| 3 | `entity.duplicate [asset] <object> [--name] [--parent <object>]` | — | 部分木を複製(配置された Prefab のルートなら配置ごと)。GUI の複製と同じ組み立て | なし |
| 3 | `entity.to-prefab [asset] <object> <path>` | — | 部分木を Prefab アセットに書き出し、元の場所をその配置に置き換える(GUI の「エンティティをコンテンツブラウザへドラッグ」= `PrefabConversion`)。空の Prefab は既存の `assets.create Prefab <Folder>` | なし(作れなかった原因) |
| 3 | `scripts.build` | — | ゲームのアセンブリをビルドする(結果の診断を応答に) | `command.invoke Scripts.Build` |
| 4 | `--txn <id>` | — | 書く op は txn を受ける。AgentOperations.md §2 のタグ方式のとおり: 1 Undo に畳むのは **txn のエントリが履歴の末尾で連続しているときだけ**、rollback は逆順に戻して他の編集と重なった所で止まる、ヘッドレスはファイル単位のステージング(設計済み・未実装) | — |
| 5 | 別名 | — | `level.set` / `texture.set` → `assets.set`、`level.entity.list` → `world.list-entities`、`level.entity.create` → `world.create-entity`、`level.entity.delete` → `entity.destroy`、`level.entity.reparent` → `entity.set-parent`、`level.component.add / remove` → `entity.add-component / remove-component`、`scene.dump` / `scene.snapshot` / `scene.diff` / `scene.summary` → `world.dump` / `world.snapshot` / `world.diff` / `world.summary`、`command.invoke` の `ExternallyInvocable` 3 つ → `assets.save` / `assets.save --all` / `scripts.build`(`command.invoke` は状態に意味を持たない純粋な UI の命令だけに残す)。旧名は別名として残し、`.claude/skills/zen-operations/SKILL.md` の表を更新。取り込み・焼き込み・cook のような「処理」の op は残す | — |

- 書く op はすべて `--no-save` / `--dry-run` を持つ(今の構造編集 5 op と同じ)。`--dry-run` は検証と差分の計算までで何も書かない。

- 名前の規則は §1 のまま(`group.name`。上の「名前の規則」のとおり C# の型 . メソッド名)。群は `assets`(既存)/ `world` / `entity` / `scripts`(新設)。`[OperationGroup]` の説明を付ける(AgentOperations.md §9)。
- `world.*` / `entity.*` の `[asset]`: 省くとエディタで開いている World(`ISceneService.ActiveDocument`。エディタ無しなら「開いている World が無い」で失敗 + hint)。指せば
  そのレベル / Prefab の文書(タブで開いていればその文書。§6f.3)。`assets.*` の `<asset>` は省けない。
- `Target = Headless`・`WritesAssets = true`(書く op)= エディタが生きていればエディタへ委譲(§3.1)。読む op は `ReadOnly = true`。
- 失敗は `OperationException` + hint(無い id・型違い・型名が複数・名前の経路の重複・参照の未解決・編集中で触れない)。黙って何もしない経路を作らない。
- `batch`(Unity 風の「まとめて実行・巻き戻しなし」)は作らない。複数の変更は `txn`。
- 公開の形(全 op を MCP のツールにするか、UE 風の「発見 + 呼び出し」のメタツールにするか)は AgentOperations.md §9 のとおり**計測してから**。
  この節の op はどちらでも同じ契約。

### 6f.5 テスト(各段)
- 3 層(§7): ハンドラ直接 / JSON-RPC 往復 / MCP 経由。ヘッドレスとエディタの両ホストで同じ応答(`host` 以外)。
- `object` の解決: id / 型名(1 個・複数)/ 名前の経路(1 件・重複・無い・`/` を含む名前)/ フィールドの経路(構造体・配列の添字・無い名前)/
  省略形が 2 つ以上に解釈できる入力(`e12` という名前、型名と同じ子の名前、フィールド名と同じルートの名前)が、成功と失敗(hint に明示の形)の両方で
  期待どおりになること。
- `change.affected[]` に `asset` が入り、複数のアセットを 1 つの `txn` で変えたときに合成した差分から区別できること(段 4)。
- Prefab: 閉じているファイル・エディタで開いているタブ、の両方で `assets.set` / `world.create-entity` が同じ結果になること(段 3)。
- 段 1(ホストを 1 つに)は振る舞いを変えないので、既存のテスト(`LevelSet*` / `LevelStructure*` / `EditorAssetEditHost*` / 地形の op)がそのまま通ること
  (§6f.3 の受け入れ条件)。「GUI のセッションあり / なし」の条件は残す。`--no-save` の後の状態を確かめる(どの型も変更・dirty・Undo が残り、保存だけ省く。
  レベルは開いている文書に残る)。zen.exe 側でも同じ。
  加えて `zen level set` / `terrain paint` をエディタあり(委譲)・なし(ヘッドレス)の両方で実機。

### 6f.6 実装状況
- [x] 2026-10-25: 段 0(本節。#89。実装の変更なし)
- [x] 段 1 実行ホストを 1 つに(§6f.3。zen.exe をエディタコアで組み、確定の窓口と `LevelEditFiles` を消す。振る舞いは変えない)
  - [x] 1-a(2026-10-25、#128): zen.exe のメインスレッド(`MainThreadInvoker`)、`ThreadAffinity.Ui` → `Main`。計測は上。
  - [x] 1-b(2026-10-25): `AssetEditGuard` / `AssetEditCommitter`(Headless。zen.exe とエディタで共通)、`IAssetManager.ReplaceAsync`、
    `AssetEditLocks` を Headless へ。`AllowOpenSession` を廃止(タブが開いていても同じ共有実体を書く)。窓口 2 つはまだ残る(1-c / 1-d で消す)。
  - [x] 1-c(2026-10-25): `IAssetEditHost` と実装 2 つを削除し、`AssetEditing`(1 つ)に。地形 / ScriptData / エフェクト / マテリアルの op は
    zen.exe でも `IAssetManager` の共有実体を書く。GUI のセッションが無いアセットの保存は一時セッションで編集用メタを保つ。
  - [x] 1-d(2026-10-25): `ILevelEditHost` と実装 2 つ・`LevelEditFiles` を削除し、`LevelEditing`(1 つ)に。レベルは **常に `ISceneService` が開いている文書**
    (開いていなければ `OpenSceneAsync` で開く = 切り替える。開いているレベルに未保存の変更があれば拒否。ユーザー決定: ファイルから組んだ別の文書は作らない)。
    `--no-save` は開いている文書に未保存の変更が残る(型ごとの不揃いは解消)。拡張未ロードの拒否(`HasUnloadedExtensions`)は不要になり削除。
  - [x] 1-e(2026-10-25): 設計書の整合(§3.1 の旧記述の整理。`assets.describe` / `assets.get` がまだファイルを直接読む(`AssetsValueFiles`)のは段 2 で `IAssetManager` に乗せる)
- [x] 段 2(2026-10-25)`assets.describe` / `assets.get`(全アセット型 + `[object]`)/ `world.find-entity` / `world.list-entities` / `entity.describe`
  - [x] 2-a(2026-10-25): `object` の解決 `ObjectPath.Resolve`(`ZenEditor.Operations.Headless`。§6f.2 の明示の形・省略形・予約語・正規形。
    結果は `ObjectTarget`: 本体 / 本体のフィールドの経路(型ごとの読み手が解決)/ エンティティ / コンポーネント / コンポーネントのフィールド
    (`.` 区切りの経路・葉の宣言・型・今の値)。曖昧な省略形は失敗 + 明示の形を hint。op はまだ使っていない(2-b / 2-c で)
  - [x] 2-b(2026-10-25): `world.list-entities` / `world.find-entity`(レベル。`[asset]` 省略 = 開いている World(`LevelEditing.ReadAsync(null)`。
    何も開いていなければ引数エラー)。`--entity` / `--in` は `object`(`ObjectPath`)。走査は `EntityListing` で旧 `level.entity.list` と共通。
    `find-entity` は名前の部分一致 / glob(`*` `?`)・型(派生を含む)・部分木で絞り、`e<id>`・名前・経路・コンポーネント型だけを返す
    (`total` は上限を超えた分も数える)。CLI の `[asset] <query>` は §2 の詰め直し。Prefab は段 3 の台帳と一緒に)
  - [x] 2-c(2026-10-25): `assets.describe` / `assets.get` の一般化 + `entity.describe`。読み口は `AssetReading`(レベルは `LevelEditing.ReadAsync` = 開いている文書、
    他は `IAssetManager` の共有実体。ファイル直読みの `AssetsValueFiles.Read` は削除)。本体の「読める面」は型ごと: ScriptData = スクリプトのスキーマ、
    それ以外 = `ConfigReflector`(詳細パネルと同じ集合: public 読み書き・`[Browsable(false)]` 除外・`[ReadOnly]`・`[Min]/[Max]`・アセット参照は GUID 文字列。
    別の読み手を作らない)。`EntityAsset.Extensions` は不透明なブロブなので `[Browsable(false)]` にした(本体 = `Name`)。項目の説明(型・制約・既定値・今の値)は
    `PropertyDescriptions`(Reflection)1 つで、ScriptData・コンポーネント・CLR が共用。`object` の `fields/…` は本体でもコンポーネントでも `ObjectPath.ResolveFields`
    (構造体の中・`items[n]`)。木の無いアセットでは語をフィールド名として解決する(無ければ `unknown field (known: …)`)。応答の `type` = 型台帳の表示名。
    Prefab は本体だけ(中は 3-b で台帳 `IEntityDocumentRegistry` と一緒に)
- [ ] 段 3 `assets.set`(全アセット型)・`assets.save`・`world.create-entity` / `spawn-prefab` / `open` / `new`・`entity.add-component` / `remove-component` / `set-parent` / `destroy` / `duplicate` / `to-prefab`・`scripts.build`(+ `IEntityDocumentRegistry` で開いている Prefab のタブの文書へ当てる。`change.affected` を新契約に)
  - [x] 3-a(2026-10-26): `change.affected[]` を `{ kind, asset, object, fields }` に(生成側 3 ハンドラ・要約・テスト)。`assets.set <asset> [object] <json>` の一般化:
    書き口 `AssetWriting`(レベル = `LevelEditing.OpenAsync`、他 = `AssetEditing.OpenAsync`)、面は `AssetObjects`(読みと同じ)、検証は `PropertyValuePatch`
    (`ScriptDataValueOperations.Apply` もこれに乗せ、独自の検証を削除)。参照の受ける形(`{"path"}` / `{"id"}` / `{"name"}`)は `PropertyValuePatch.IReferenceForms`
    で解決(アセットは `<asset>` と同じ解決 = 拡張子の省略可・ヘッダから id、エンティティはその文書)。旧 `level.set` / `texture.set` は段 5 まで残す。
    Prefab の中は 3-b で。CLR の書き戻しは配列の要素を値から作り直すので、要素が abstract / 既定コンストラクタ無し /
    `[Browsable(false)]` の状態を持つ列(マテリアルのノード・配置のレイヤー)は書く前に引数エラー(`ConfigReflector.WriteBackProblem`。
    その型の専用の op で扱う)。レベル・Prefab の本体(`Name`)も引数エラー
  - [x] 3-b(2026-10-27): `IEntityDocumentRegistry`(Core。`SceneService` が開く・閉じる・切り替え・SaveAs の id 確定で登録し直し、`PrefabEditorViewModel` が
    作成時に登録・`Detach` で外す)。`LevelEditing.OpenWorldAsync` / `ReadAsync` が World(レベル / Prefab)の 1 つの入口: `[asset]` 省略 = `ActiveDocument`、
    レベル = 今までどおり開く、Prefab = 台帳のタブの文書(`WorldDocumentSource.Tab`。Undo はそのタブの履歴、保存は Prefab エディタと同じ手順)、無ければ
    共有実体から Hydrate + 拡張で組んだ文書(`Shared`。Undo 無し。保存の間だけセッションを台帳に登録。`--no-save` は登録せず、拡張の状態を退避(`PrepareForSave`)して id に dirty を立て、文書を持ち回る。タブが開いたとき・保存されたときは捨てて組み直し、ネストした Prefab の更新は `PrefabInstanceService` の伝播で受ける)。
    `assets.describe` / `get` / `set` と `world.list-entities` / `find-entity` / `entity.describe` も Prefab の中を指せるようになった。
    構造編集 5 本 `world.create-entity` / `entity.add-component` / `remove-component` / `set-parent` / `destroy`(対象・`--parent` は `object`。応答
    `WorldStructureResponse` は `entity` / `parent` / `entities[]` を `object` の正規形で、`openInEditor` = Shared でない)。旧 `level.entity.*` /
    `level.component.*` は段 5 まで残す。未確認: SaveAs 後の登録し直し(IAssetTools が要るのでテスト無し)、タブを開いたまま別経路で共有実体を書いたときの追従
  - [ ] 3-c `world.spawn-prefab` / `entity.duplicate` / `entity.to-prefab`(Prefab 化のファイル書き出しを UI から `ZenEditor.Prefab` へ切り出す)
  - [ ] 3-d `assets.save` / `world.open` / `world.new` / `scripts.build`(ビルドの処理を UI の無いアセンブリへ)
- [ ] 段 4 `--txn`
- [ ] 段 5 別名化と SKILL.md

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
- [x] Step 6b: ペイン screenshot(`--view 1..3`)+ `viewport.list` / `viewport.split`、MCP `tools/list_changed` + プラグイン op の動的ツール化(MCP 側の取り込み。エディタのカタログへプラグインの契約を載せる経路は 2026-10-04 に追加。プラグインの op を実エディタから呼ぶ確認は未実施)
- [x] Step 6: `viewport.screenshot`(`CaptureViewportMsg` → `ViewportCaptureSubsystem`(メイン viewport のみ)→ CPU ダウンスケール ≤1920x1080 → stb PNG ≤8MiB → `ViewportCaptureReadyMsg`)
- [x] 2026-09-27: `runtime.targets` / `runtime.select` / `runtime.launch`(Editor)+ `runtime.run`(Headless)+ ランタイム `app.quit`(§6d)。
  実機: `zen editor start` → `runtime launch --level /Game/Sponza/PL_Sponza` → `viewport screenshot`(Standalone から取れる)→ `console exec app.quit` → `runtime select editor` → `editor stop`、および `zen runtime run /Game/Sponza/PL_Sponza.znasset --at 140:app.quit`。
- [x] Step 7: `editor.eval`(`ZenEditor.Operations.Eval`、Roslyn Scripting、セッション別スレッド、`--allow-eval` 必須、dead セッションは同名再生成不可)
- [x] 2026-09-27: 地形 op 群 `terrain.attributes` / `terrain.paint` / `terrain.layers` / `terrain.sample`(headless。書きはエディタが生きていれば委譲 = §3.1)+ `terrain.spline`(Editor)。真実 = ProceduralLandscape.md §13.12。
- [x] 2026-09-27: `editor.eval` の `Api.Services`(IServiceProvider)= 登録済みサービスを `Api.Services.GetService(typeof(T))` で引く正規の入口(View / private をリフレクションで掘らないための口。例: `ViewportService.SetTerrainBrush`)。
- [x] 2026-10-02: マテリアルの組み立て(headless。取り込んだシーンのマテリアルをマスター+インスタンスへ組み替える用途)。
  - `material.create <Path> --graph <json> | --graph-file <path> [--replace]`: JSON(`nodes` / `links` / `defaults` / `output`)からグラフを作る。
    形式は `ZenEditor.Material.Authoring.MaterialGraphSpec`。テクスチャのパラメータは TextureSample ノード(`ParameterName`)。`--replace` は AssetId を保つ。
  - `material.instance <Path> [--parent] [--textures|--scalars|--vectors <json>]`: パラメータ**名**で override を書く(根のグラフで Guid へ引き直す)。null で削除。
  - `mesh.set-materials <Mesh> --slots <json> | --list`: StaticMesh の slot(ImportedName か index)へマテリアル/インスタンスを割り当てる。
    slot の静的型は MaterialAsset だが、インスタンスの cook 産物も同じ 'MATL' なのでランタイムは区別しない。
  - `texture.set <Path> --values <json>`: テクスチャの詳細パネル項目(`Compression` 等)。取り込みの自動判定(色/法線)を用途に直す。
  - 値の書き方(enum は名前・参照は仮想パス・色は配列)は `ZenEditor.Core.Assets.JsonPropertyWriter` に共通化。
  - 2026-10-04 から、エディタが生きていればエディタへ委譲される(§3.1。それまではファイルへ直接書き、エディタの保存で上書きされえた)。
  - CLI は `ILogService` の Warning 以上を stderr へ流す(取り込みの「テクスチャが見つからない」等が CLI では誰にも見えなかった)。
- [x] 2026-10-04: 実行ホストと振り分けの整理(§3.1)。
  - ハンドラを `ZenEditor.CLI/Handlers` から `ZenEditor.Operations.Headless` へ移し、zen.exe とエディタが同じものを登録(1 操作 1 本。
    地形 5 op と `assets.set` のエディタ版の二重実装を削除)。確定の窓口 `IAssetEditHost`(ヘッドレス = ファイル / エディタ = 開いている実体・
    dirty・Undo・通知・保存)。地形の op と `assets.set` は Undo に乗る。
  - 書き込みの委譲を既定に(`WritesAssets` / `RunsInCallerProcess` で例外を宣言)。エディタの中では UI スレッド。ストローク中は拒否。
  - 振り分けを `OperationRouter` へ(方針を委譲の手前でも判定・応答に `host`)。プラグインの契約をエディタのカタログへ。
  - 実行方針の結線(AgentOperations.md §8): `Config/Operations.toml`(Project Settings > 外部からの操作)+ `zen --read-only/--deny` +
    エディタの `--ops-read-only/--ops-deny`。待ち受けのオン / オフ(Preferences)。`mcp.config` と Help > Copy MCP Client Config。
  - 構造のある引数を数値の配列へ(§2。`terrain.paint --rect` / `terrain.sample` / `terrain.spline --points` / `terrain.volume --center` /
    `bake-placement --region` / `placement.override --near/--to`)。CLI の文字列の書き方は変わらない。
  - 実機: `zen editor start` → `assets create Terrain` / `terrain import-heightmap` / `terrain paint`(保存あり・なし)/ `terrain field-rows` /
    `terrain layers --add-paint` / `material create`(新規・`--replace`)/ `material instance` / `effect preset` / `effect apply` がすべて
    `host: editor` で成功、`terrain sample` は `host: headless`、`--read-only` は委譲の手前で拒否、エディタのログに警告なし → `editor stop`。
    未確認: Undo の実機操作(テストでは確認)・ストローク中の拒否の実機・設定画面の見た目・Help のメニュー・プラグインの op。
- [x] 2026-10-04: `level.set <Level> <Entity> <Component> <json> [--no-save] [--dry-run]`(headless・委譲あり)= レベルのコンポーネントの値を書く。
  ハンドラ 1 本、ホストの差は確定の窓口 `ILevelEditHost`(zen.exe = ファイルから組んだ文書 / エディタ = 開いている文書へ GUI と同じ経路、
  開いていなければ `ReplaceAsync`)。値は `PropertyValuePatch`(書いたフィールドだけ・構造体は再帰・名前 / 型 / 範囲を先に検査)。真実 = SceneEditModel.md §4。
- [x] 2026-10-05: 構造編集 `level.entity.create|delete|reparent`・`level.component.add|remove`(headless・委譲あり。組み立てと検証は GUI と共通の
  `EntityEdits`。SceneEditModel.md §5)。
- [x] 2026-10-05: `level.entity.list`(headless の一覧。id・親・経路・コンポーネント、型 / 名前 / 部分木で絞る。開いている文書があれば
  それを読む = `ILevelEditHost.ReadAsync`。SceneEditModel.md §5)。
