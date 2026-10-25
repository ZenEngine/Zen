# エージェント向け Operations(Operations.md の上位方針と拡張 API)

作成: 2026-09-27。改訂: 同日(レビュー反映: 優位性の主張を外し、判断軸を「AI が作業を完了し、正しくできたと確認できるか」に置く。
許可リストを実行方針として再設計。段階を「代表的な作業を最後まで通す」順に組み替え)。同日 2 回目(レビュー 8 件反映: txn を
開きっぱなしの Undo スコープにしない(§2)・`ops.script` を言語内サンドボックスに頼らない(§5)・session を接続に縛らない(§7)。
プレイテストの開始・終了・排他はランタイムへ集約 = `GameVerificationLoop.md` §9.1)。状態: **設計(未着手)**。段階は §12。

**判断軸**: 他エンジンとの優劣やツール数ではなく、**AI が代表的な作業を最後まで通せて、正しくできたと自分で確認できるか**。
Zen が伸ばす強みは独占性ではなく、**同じ初期状態から再実行でき、結果を数値と証拠で比較できること**(`GameVerificationLoop.md`)。
関連: `Operations.md`(入口・宣言・トランスポートの正典。本書はその上に「AI が安全に変えて確かめて戻せる」契約を足す)・
`GameVerificationLoop.md`(ランタイム側の境界。`game.*` / `input.*` / `playtest.*`)・`EntityReference.md`(安定キー)・
`PythonScripting`(エディタの Python 層)。

参考にしたもの(設計の出どころ。実装は写さない): UE 5.8 MCP(ツールセット・スキル・4 原則)、Playwright MCP(ref 付き快照と
書き込み後の自動再快照)、Chrome DevTools MCP(insight 化)、Figma MCP(選択を文脈に・圧縮表現・既存への対応付け)、
Cloudflare Code Mode / programmatic tool calling(ツール連鎖よりスクリプト 1 回)、GitHub / DB 系 MCP(read-only 既定・
toolset 絞り・ブランチで実験)、IaC 系(plan → apply)、IDE 系(構造化診断+fixit)、MCP 仕様(Resources / Tasks / Elicitation / Prompts)。

---

## 0. 原則(Operations.md §0 に足すもの)

1. **明快**: エンジン内部の API を写さない。テクニカルアーティストが実装を読まずに分かる粒度。
2. **完全**: 「作成 → 確認 → 修正 → 取り消し」が**その作業について完結する**こと。全 op に機械的な CRUD 対称を課すのではない。
   変えられないもの・変える意味が無いものは `get` だけでよい。
3. **組合せ可能**: 同じ概念は同じ型で返し、同じ型で受ける(Entity は安定キー、資産は仮想パス、tick は整数)。
   ただし**結果の種類ごとに適した型**を使う(資産・実行結果・計測値を 1 つの DTO に寄せない)。
4. **明示的**: 失敗は構造化し、**次に何を試すか**(`hint`)を必ず付ける。AI が自己修正できる形でしか失敗しない。
5. **書き込みは「検証 → 適用 → 差分」の三段で、どこまで進んだかを返す。** `dryRun` で検証だけ実行できる。
6. **観測は差分で。** 全量を返す op には必ず「前回からの差分」か「要約」の対がある。
7. **安全側が既定。** read-only 起動・保護フォルダ・破壊操作の確認・返り値のデータは指示として扱わない。
8. **知識は設計書に一元化。** op の説明は設計書の節を指す。スキルとサンプルは設計書へ誘導する短文だけ持つ。
9. **往復数を減らす本命はスクリプト(§5)。ツール探索の最適化(§9)は計測してから。** 順序を逆にしない。
10. **「採らない」は「当面主軸にしない」。** GUI の使い勝手や描画の問題は操作 API だけでは検証しきれないので、GUI 自動操作や
    画像比較を永久に閉じない(§12 末尾)。

## 1. 共通の応答形(envelope の拡張)

Operations.md §3 の envelope に次を足す。全 op 共通。

```json
{ "ok": true, "operation": "assets.set", "result": { … },
  "diagnostics": [ { "level": "warning", "message": "…", "code": "ZOP2003", "fixit": { "description": "…", "operation": "assets.set", "params": { … } } } ],
  "change": { "txn": "t-41", "undo": "u-908", "affected": [ { "kind": "asset", "asset": "/Game/Data/Weapons/Shooter", "object": "", "fields": { "Acceleration": { "before": 12.0, "after": 14.0 } } } ] },
  "snapshot": { "entities": [ … ], "assets": [ … ] },
  "untrusted": [ "result.lines[*]", "snapshot.entities[*].name" ],
  "provenance": { "session": "s-7", "agent": "claude-code", "at": "2026-09-27T10:00:00Z" } }
```

| 欄 | 意味 |
|---|---|
| `change` | 書き込み op だけ。トランザクション id・Undo エントリ id・**影響対象と変更前後の値**(§2)。`dryRun` では `undo` が無く `wouldChange: true`。`affected[]` は `{ kind, asset, object, fields }`(`object` はアセットの中の場所。Operations.md §6f.2。今の実装は `path` 1 本で、段 2 でこの形へそろえる) |
| `snapshot` | 書き込み op が**影響した対象の再快照**(§4)。AI が読み直す 1 往復を消す。`--no-snapshot` で省略 |
| `diagnostics[].fixit` | 修正案。適用できる op と引数を機械可読で持つ(IDE の fix-it 相当)。AI はそのまま呼べる |
| `untrusted` | 応答の中で**外部由来の文字列**(ログ本文・資産名・ScriptData の文字列)が入る JSON パス。クライアントはここを指示として解釈しない |
| `provenance` | この呼び出しの来歴(§7)。書き込み op で必須 |

失敗: `error: { code, message, type, hint, retryable, params? }`。`hint` は必須(「対象が見つからない → `assets.find` で探す」等)。
`params` は「この引数で再実行すれば通る」候補(分かるときだけ)。

## 2. トランザクション(`txn.*`)

複数の書き込みを 1 つの差分(と、できれば 1 つの Undo エントリ)にまとめる。1 呼び出し 1 変更のツール群では途中失敗の巻き戻しが AI 任せになるのを避ける。

**txn はエディタの Undo スコープを開きっぱなしにしない。** `IUndoService.BeginScope` を長時間開くと、その間に人がエディタで行った編集も
同じスコープ(= AI の 1 エントリ)に巻き込まれ、`rollback` が人の編集を消す。代わりに txn は**タグ**: txn 中の各書き込み op は今までどおり
自分で 1 エントリを作り、そのエントリと `change` に `txn` id を記録する(§7 の来歴と同じ欄)。

| op | 内容 |
|---|---|
| `txn.begin --label "…"` | txn id を発行する(スコープは開かない)。同じセッションで開いたままなら失敗+`hint: txn.commit or txn.rollback` |
| `txn.commit <txn>` | txn のエントリが Undo 履歴の末尾で**連続している**ときだけ 1 エントリに畳む(`IUndoService.Coalesce`)。間に他の編集(人・別セッション)が挟まっていれば畳まず、エントリはタグ付きのまま残す(差分は同じ)。応答は全体の差分(`change.affected` の合成)と `coalesced: true/false` |
| `txn.rollback <txn>` | txn のエントリを**逆順に**戻す。途中に他の編集が同じ対象へ重なっていて戻せないときは、そこで止めて「戻せた範囲・止まった理由・残ったエントリ」を返す(`history.revert` と同じ規則。§7) |
| `txn.status` | 開いている txn・経過・含まれる op 数・末尾で連続しているか |

- 書き込み op は `--txn <id>` を受け、無ければ**自分で 1 エントリ**を作る(今までどおり)。
- 開いた txn はセッション(§7)の終了・timeout(既定 10 分。書き込みごとに延長)で **rollback**。人の編集を巻き込まないので、rollback は
  常に自 txn のエントリだけに効く。
- txn 内で `game.*` は呼べない(ランタイムの状態は Undo の対象外。呼ぶと失敗+hint)。
- headless(エディタ無し)では txn はファイル単位の**ステージング**(変更をテンポラリへ書き、commit で rename)。

## 3. `dryRun`(plan → apply)

- 全ての書き込み op が `dryRun: true` を受ける。検証(型・範囲・参照・衝突・保護フォルダ)と**差分の計算**まで行い、何も書かない。
  応答は `change.wouldChange`+`affected`(before/after)。
- 重い op(cook・resave・`level.build-blockout`)は dryRun で「対象の数・見積もり時間・出力先」も返す。
- `txn` と組み合わせると「txn 内で dryRun」=その時点の変更を前提にした検証ができる。

## 4. 観測(快照・差分・要約)

| op | 内容 |
|---|---|
| `scene.snapshot` | 現在のシーン(編集用 World)の快照を取り `snap` id を返す(サーバー側に保持。上限 8、LRU) |
| `scene.diff --since <snap>` | 追加・削除・変更(Transform・コンポーネント値・親子)だけ返す。安定キーで対応付け |
| `scene.summary` | 型別の数・階層の深さ・境界・異常(NaN・未解決参照・巨大スケール)。dump の前に読むもの |
| `scene.dump` | 既存。全量。`--select` で絞る |
| `game.state --since <tick>` | ランタイム側の差分(`GameVerificationLoop.md` §5)。`[Inspectable]` の変わった項目だけ |
| `viewport.screenshot --annotate` | 安定キー・名前・境界を画像に焼く(ID バッファから)。視覚モデルが「L:17 が…」と読める。`--highlight L:17,S:3` |
| `log.tail --group` | 同一メッセージの畳み込み(回数)・種別集計・最初/最後の時刻 |
| `perf.insights` | `stats.FramePhases` と GPU 計測の要約: 上位 N の位相・前回快照との差・閾値超え・原因候補(既知パターンの表) |

- 書き込み op の `snapshot` 欄(§1)は `scene.diff` と同じ表現で、影響対象だけを返す。
- 安定キーは編集用 World もランタイムも同じ規則(`L:<id>` / `S:<serial>`)。ランタイムの `S:` は編集用 World に無い。

## 5. スクリプト実行(`ops.script`)— Code Mode

ツールを何十個も連鎖させる代わりに、**op だけを呼べる小さなスクリプト**を 1 回で実行する。任意コード実行の `editor.eval` とは別物。

```python
# ops.script の本文(Python。zen.ops だけが見える)
w = ops.assets.get("/Game/Data/Weapons/Shooter")
for accel in (12, 14, 16):
    with ops.txn("sweep accel"):
        ops.assets.set("/Game/Data/Weapons/Shooter", {"Acceleration": accel})
    ops.game.reset(level="/Game/Levels/Calibration", seed=7)
    r = ops.playtest.run("move.accel90")
    emit({"accel": accel, "ticks": r["measures"]["ticksTo90pct"]["value"]})
```

- **見える名前は `ops.<group>.<name>`(= op 表そのもの)と `emit()` だけ。**
- **境界はプロセス。言語内の制限に頼らない。** CPython は言語内サンドボックス(制限したグローバル・`__builtins__` の差し替え等)を
  セキュリティ境界として支持しない(公式方針)。よって `ops.script` は**エディタの中では走らせない**: `zen` が子プロセス(`zen ops-script`。
  エディタの Python 層でもエンジンの DLL でもない、`ops` パッケージだけを持つ素の Python)を起動し、スクリプトは JSON-RPC 越しに op を呼ぶ。
  子プロセスにできることは「op を呼ぶ」だけで、それは policy(§8。`OperationInvoker`)が判定する。エディタのメモリ・ファイル・サービスには
  届かない(届くのは op の応答だけ)。意図しない `import os` 等は禁止ではなく**無意味**(エディタを触れない)。
- 子プロセスは capability `script` のトークン(§8)で接続し、`--dry-run` / `--txn` を接続の既定値として持つ。
- 実行は 1 つの JSON-RPC 要求(`ops.script` は子プロセスの起動・待ち・結果の回収を行う op)。`emit` の列と最終値、呼んだ op の一覧(来歴)を返す。
  timeout は既定 10 分、`--timeout`。**停止保証あり**(timeout / `$/cancelRequest` で子プロセスを kill する。エディタ側に残るものは無い)。
- `--dry-run` を付けると**全ての書き込み op が dryRun** になる(計画の確認)。`--txn` を付けるとスクリプト全体が 1 つの txn。
- 失敗した op は例外になり、スクリプトは止まる。応答に「どの行のどの op が、どの引数で」失敗したかを含める。
- MCP からは `ops_script` ツール。スキーマ拡張(§6)を含む op 表を `ops.describe --format python-stub` で出し、AI がスタブを読んで書く。
- `editor.eval`(エディタ内の任意コード)とは別物のまま。eval は trusted local development 専用で既定無効、`ops.script` は既定 **有効**。

## 6. 契約をスキーマに載せる

C# の属性を JSON Schema の拡張として出力する。散文で単位や座標系を推測させない。

| 属性(C#) | Schema |
|---|---|
| `[Range(min, max)]` | `minimum` / `maximum` |
| `[Units("m/s")]` | `x-units` |
| `[Frame(World\|Local\|Screen)]` | `x-frame` |
| `[EntityKey]` / `[AssetPath(typeFilter)]` | `x-ref: "entity"` / `x-ref: "asset", x-assetType`。値として受ける形(Operations.md §6f.2): アセット = GUID 文字列か `{"path": "/Game/…"}`、エンティティ = `SceneObjectRef` の文字列か `{"id": n}`(同じ文書)。`{"name": …}` は 1 件に解決できるときだけ |
| `[TickCount]` | `x-units: "tick"` |
| `[Destructive]`(op) | `x-destructive: true`(§8 の確認対象) |
| `[Doc("GameVerificationLoop.md#2")]`(op) | `x-doc`(`ops.explain` の参照先) |

- 同じ属性を詳細パネルの表示にも使う(数値欄の単位・範囲)。契約を 2 か所に書かない。
- `ops.explain <name>` は `x-doc` の節をそのまま返す(設計書が正典。スキルはここへ誘導するだけ)。
- `$/listOperations` と MCP `inputSchema` に載せる。生成器は `Description` 無しの op をエラーにする(`ZENOP002`)。

## 7. 来歴と session 単位の巻き戻し(`history.*`)

- 全ての書き込み op に `provenance { session, agent, operation, at }` を付け、Undo エントリと保存した資産のメタ(ZNAS の envelope)に記録する。
- `history.list [--session s-7] [--since …]`: エントリの一覧(op・対象・差分の要約)。
- `history.revert --session s-7`: **そのセッションが書いた変更だけ**を逆順に戻す(人の編集と交錯していて戻せないときは、戻せる範囲と止まった理由を返す)。
- **session は接続ではなく明示の id。** 既存の接続方式(`Operations.md` §4)は「CLI は呼び出しごとに接続して切る・`$/auth` は接続の
  認証で発行物を持たない」なので、接続に session を縛ると CLI は毎回別 session になり、`history.revert --session` も txn(§2)も
  CLI からは成立しない。よって:
  - `session.begin [--label]` が session id を発行し(`$/auth` は変えない)、`session.end` で閉じる。閉じたら開いている txn は rollback。
  - 書き込み op は `--session <id>`(CLI)/ params `session`(JSON-RPC)/ 接続時の既定(MCP。1 プロセス = 1 session を自動で begin)で受ける。
    無ければ「session なし」として来歴に `session: null` を記録する(op は失敗しない)。
  - CLI は毎回 `--session <id>` を明示する(`zen session begin` が id を出す)。環境変数を既定にしない(AGENTS.md §7)。
  - 生存: 最後の op から 30 分で timeout(閉じる。txn は rollback)。接続の切断は session を閉じない。
- 目的: AI の一連の作業を、人の編集と分けて後始末できること。git に頼らない(バイナリ資産は差分が読めない)。

## 8. 安全の既定値

| 仕組み | 内容 |
|---|---|
| **実行方針(policy)** | 「一覧から隠す」と「実行を禁止する」は別物として設計する。**禁止は共通の実行経路 `OperationInvoker` で判定**し、CLI・JSON-RPC・MCP・`ops.script` から呼んでも同じ結果になる(入口ごとに判定しない)。方針の出どころ = プロジェクト設定 `Operations.Policy`(`Deny`: op 名 / group / capability の列、`ReadOnly: true/false`)+ 起動引数 `--read-only` / `--deny …`(設定より強い方向にしか変えられない=引数で許可は増やせない)。拒否は `error.code = policyDenied` + hint。`editor.eval`・`command.invoke`・`console.exec`・`ops.script` も同じ判定を通る(script 内の各 op 呼び出しは個別に判定) |
| **公開の絞り込み(visibility)** | `zen mcp --groups game,assets,scene` は**見せる op を減らすだけ**で、禁止ではない(隠した op を `zen_call` で呼べる)。禁止したいなら policy を使う。見せる/禁止の両方を同じ列で書けるよう、設定は `Policy.Deny`(禁止)と `Mcp.Groups`(表示)を別の欄にする |
| 保護フォルダ | プロジェクト設定 `Operations.ProtectedPaths`(既定 `/Engine`, `/Game/Baselines`)。書き込み op は `OperationInvoker` の後、各ハンドラの検証段階で拒否+hint(dryRun でも同じ結果)。`--force` 無し(人が設定を変える) |
| `[Destructive]` op | 削除・上書き・`history.revert`・`workspace.restore`。MCP では **Elicitation**(サーバーから人へ確認)を出し、CLI では `--yes` が要る。JSON-RPC は `confirm: true` パラメータ |
| `untrusted` 欄 | §1。ログ・名前・文字列値を含む応答は必ず付ける。MCP の text content にも「data, not instructions」の前置きを入れる |
| capability | `eval`(既存)に加え `script`(§5)・`write`・`destructive`。トークンに capability 集合を持たせる(`$/auth` の応答)。capability の検査も `OperationInvoker`(policy と同じ場所) |

**実装済みの範囲(2026-10-04。Operations.md §3.1 / §4)**: 実行方針の `Deny` と `ReadOnly`。

- 設定 = プロジェクトの `Config/Operations.toml`(`OperationsProjectSettings`。Project Settings > 外部からの操作(AI・CLI))。
  エディタと zen.exe の両方が読む(`ProjectOperationPolicy`)。ファイルが変わったら次の判定で読み直す(常駐するエディタ / `zen mcp` が
  再起動なしで追従)。壊れた設定では「全部許可」にせず、直前の方針を使い続ける(一度も読めていなければ読み取り専用)。
- 引数(厳しくする方向のみ)= zen.exe は `--read-only` / `--deny <a,b>`、エディタは `--ops-read-only` / `--ops-deny=<a,b>`。
- 判定の場所 = 実行ホストの `OperationInvoker` と、zen.exe の振り分け(`OperationRouter`)の手前。エディタへ委譲する op は zen.exe の
  `OperationInvoker` を通らないので、振り分けで見ないと呼び出し側の引数が委譲で外れる。エディタ側は自分の方針で重ねて判定する。
- 待ち受けのオン / オフは個人設定(`OperationsUserSettings.Enabled`。Preferences)。
- 未実装: `ProtectedPaths`・`[Destructive]` の確認・`untrusted` 欄・capability `script` / `write` / `destructive`・`Mcp.Groups`(表示の絞り込み)。

## 9. 公開の形(MCP)

- **group の説明は今入れる。** `[OperationGroup("game", Description = "…")]` で 1 回だけ宣言し、`$/listOperations` と MCP のツール説明の先頭に載せる。
- **既定は eager**(全 op をツールとして公開)。3 ツール方式(`zen_groups` / `zen_describe` / `zen_call`)は**計測してから**入れる。
  切り替えの根拠は op の数ではなく、(a) ツール説明+スキーマの総トークン量、(b) 実際の選択ミス率(dogfood のログで数える)。
  しきい値は測ってから決め、本書には書かない。
- 3 ツール方式を入れる場合の必須条件(粗いツールの弱点を持ち込まない): `zen_describe <group|name>` は**op ごとの正確な inputSchema/outputSchema**を返し、
  `zen_call` は**実行時に params をそのスキーマで検証**して、不一致は `-32602` + hint で返す(検索後に正確な契約を取れ、実行時にも検証される)。
- **Resources**: `zen://asset/<path>`(describe と値)・`zen://screenshot/<id>`・`zen://log/<since>`・`zen://bundle/<id>`(§10)。
  画像は Resource で返し、text には要約だけ。
- **Tasks / Progress**: cook・`playtest.run`・`ops.script` は長時間 op。`context.Progress(…)` を MCP の progress 通知にし、
  SDK が Tasks に対応した版では非同期タスク(開始 → 進捗 → 結果の取得)として公開する。timeout は Task 化で消える。
- **Prompts**: 定型手順を同梱(`verify-change`: 変更 → reset → playtest → 比較、`find-before-create`: 既存資産の検索 → 無ければ作成)。
- **スキルと見本の正本は Zen 側が持つ。** 開発者はリポジトリを持つが、Zen を使うゲーム制作者はそうとは限らない。
  手順(スキル)の正本は今は `.claude/skills/<name>/SKILL.md`(Claude Code がそのまま読む。Codex は `AGENTS.md` の地図から開く)。
  ゲーム制作者へ配る仕組み(サーバーの `$/listSkills`(名前と 1 行説明)/ `skills.get <name>`(本文)/ Resource `zen://skill/<name>`、
  見本 `Engine/Content/Samples/...`、プロジェクト側の `<Project>/Skills/`)を作るときに、出荷物に含める置き場を決め直す
  (それまでは本文を 2 か所に置かない)。
- **見本は作業に必要なものだけ読む。** スキル本文は「この作業ならこの見本」の対応表を持ち、「先に全部読め」とは書かない。
  `skills.get` は `--task <名前>` で該当する見本の参照だけを返す。

## 10. 証拠の束と再現(`bundle.*`)

- `playtest.run` / `game.step --bundle` / `viewport.screenshot --bundle` は `Saved/Bundles/<id>/` に **結果 JSON・入力テープ・ハッシュ列・
  スクリーンショット・使った資産の版(cook の閉包スタンプ)・buildId** を書く。
- `zen repro <bundle>`: 同じレベル・seed・テープで再実行し、ハッシュ列と計測値を比較して差を出す(`GameVerificationLoop.md` §9.3)。
- AI の報告は bundle id を添える。人はそれで再現する。

## 11. 実験とチェックポイント(`workspace.*`)・既存資産の活用

- `workspace.checkpoint --label "A案"`: 作業コピーの Content(未保存の変更を含めて保存した状態)とレベルを `Saved/Checkpoints/<id>` へ複製。
- `workspace.restore <id>`: `[Destructive]`。戻す前に現在の状態を自動で checkpoint する。
- `workspace.compare <a> <b>`: 資産単位の差分(追加・削除・変更。値の差分は `assets.describe` の表現で)。
- VCS(バイナリ+ロック)とは独立の、AI が「A 案 → 計測 → B 案 → 比較 → 良い方を残す」を単独で回すための仕組み。
- `assets.find --similar <path|説明>`: 名前・型・使われ方(参照数・置かれているレベル)の近い既存資産を返す。「作る前に探す」を道具で支える。
- `assets.acquire <query>`: 手元のライブラリ(プロジェクト設定で登録したパックのフォルダ)から検索し、ライセンス情報付きで取り込む。外部ネットには出ない。

## 12. 実装の段階

順序の原則: **代表的な作業を最後まで通す → 足りない観測・修正手段とエラー情報を整える → 手順と見本を残す → ツール探索を最適化する。**

| 段階 | 内容 | 完了の判定 |
|---|---|---|
| 1 | **代表作業 1 本を最後まで通す**: 「ScriptData の値を変える → reset → playtest → 数値で比較」(`GameVerificationLoop.md` 段階 1〜3)。この作業に要る最小の envelope(`hint` / `change` の before-after)・`assets.set` の段階応答・group 説明・`Description` 必須。実行方針(policy)の判定点を `OperationInvoker` に置く(方針は空でよい) | MCP 越しに AI が人の手を借りずに完走し、結果を bundle 無しでも再現手順付きで報告できる |
| 2 | **観測・修正・エラーを整える**: `dryRun`・`txn.*`・書き込み応答の `snapshot`・`scene.snapshot/diff/summary`・`fixit`・`untrusted`・schema 拡張(`[Range]/[Units]/[Frame]`)・`ops.explain`・保護フォルダ・`[Destructive]`+Elicitation | 段階 1 の作業で起きた失敗が、応答の `hint` / `fixit` だけで AI に直せる。dogfood のログで「読み直しの往復」が減っている |
| 3 | **手順と見本を残す**: スキル/見本の正本(§9)・`$/listSkills` / `skills.get`・Prompts・代表作業を 2 本目・3 本目(エフェクト調整、ブロックアウト)へ広げる | 新しい代表作業を、スキルと見本だけで AI が完走する |
| 4 | **来歴と証拠**: `history.*`・`bundle.*` / `zen repro`・`perf.insights` / `log.tail --group`・`screenshot --annotate`・`ops.script` | セッション単位で戻せる。報告に bundle が付き、人が再現できる |
| 5 | **ツール探索と実験基盤**: 説明+スキーマのトークン量と選択ミス率を計測 → 必要なら `--tool-search`(§9 の条件付き)・Tasks / Resources・`workspace.*`・`assets.find --similar` / `assets.acquire` | 計測値が改善したことを示せる |

**当面主軸にしないもの**(閉じない): Python の万能化(`editor.eval` を主経路にしない)、GUI 自動操作(UI 自体のテストと、操作 API で
検証しきれない使い勝手・描画の問題に限って使う)、セマンティック検索、ターミナル同梱、サーバー内エージェント。

## 13. 実装状況

未着手(2026-09-27 設計)。同日のレビューで、実装済みの検証ループ側は次を直した(`GameVerificationLoop.md` §9.1): プレイテストの
開始(Resume)・終了(Pause)・排他・同期点のハッシュをランタイム `GameControlOperations` に集約、`playtest.cancel` 追加、エディタの
timeout 後の後片付けは上限つき、C# が見る `sessionId` はランタイムが注入。

2026-10-04: §9 のスキルの正本を 1 本置いた。`Engine/Skills/zen-operations/SKILL.md`(作業と op の対応表・検証ループの手順・罠。本文は
設計書の節を指す)と、薄い入口 `.claude/skills/zen-operations/SKILL.md`。`AGENTS.md` §1 の地図からも引ける。
未実装: サーバーからの配布(`$/listSkills` / `skills.get` / Resource `zen://skill/<name>`)・`<Project>/Skills/`・見本(`Engine/Content/Samples`)・Prompts。

2026-10-24: 配布が未実装のまま、正本(`Engine/Skills/`)と入口(`.claude/skills/`)の 2 段で読む手間と `description` の食い違いだけが
残っていたので、本文を `.claude/skills/zen-operations/SKILL.md` へ移し、`Engine/Skills/` を消した。出荷する置き場は配布を作るときに決める(§9)。

### 13.1 設計レビューで出た未決の点(2026-10-04・Codex。未実装の機能について)

実装前に決める。ここでは事実だけを残す(判断はしていない)。

- **`ops.script` の境界(§5)**: 「子プロセスにできることは op を呼ぶだけ」「エディタのメモリ・ファイル・サービスには届かない」と書いているが、
  子プロセスは素の Python なので、実行ユーザーの権限でアセットのファイルを直接書ける(policy・保護フォルダ・dryRun・Undo を通らない)。
  `OperationInvoker` が守るのは op の呼び出しだけ。選択肢: (a) 保証を「エディタのメモリとサービスには届かない。ファイルは信頼できる
  ローカル実行の範囲」と狭める、(b) OS の制限(ファイルアクセスを絞ったプロセス)を契約に入れる。
- **`ops.script` の停止保証(§5)**: 「子プロセスを kill する。エディタ側に残るものは無い」と書いているが、発行済みの op はエディタ側で
  協調キャンセル(`OperationServer` が切断でトークンを通知・`OperationInvoker` はハンドラの終了を待つ)なので、kill しただけでは処理や書き込みが
  続きうる。子の停止と、発行済みの op のキャンセル・終了確認・後始末を別の契約にする必要がある。
- **`txn` / session の状態の持ち主(§2 / §7)**: zen.exe は呼び出しごとに終わり、宛先も呼び出しごとに発見し直す(Operations.md §3.1)。
  エディタ無しの `txn.begin` → 別の呼び出しで書き込み → `txn.commit` を引き継ぐ持ち主がいない。途中でエディタを起動すると同じ txn が別の
  ホストへ送られる。決めること: 永続のジャーナルか常駐の持ち主、timeout を実行する主体、txn をホストへ固定するか移すか。
