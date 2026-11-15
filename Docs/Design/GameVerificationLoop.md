# ゲーム検証ループ(reset → inject → step → state → compare)

作成: 2026-09-27。状態: **段階 1〜3 は実装あり・段階 4 以降は未着手**(§12)。§9.4 = テスト基盤としての拡張(2026-10-02 設計・未実装。入口と結果の一本化は `TestHub.md`)。
関連: `InkTurfShooter.md` §7・§9.2(P0 の ID はそちらが正典。本書は P0 の**契約**を定める)・`Operations.md`(入口)・
`PlayPause.md`(Pause/Step の境界)・`GameTime.md`(時計)・`GameFramework.md` §4(起動の契約・門)・`Input.md`・
`ScriptData.md`・`Collision.md`・`RuntimeTargets.md`。

AI(や CLI)が「設定を変える → 初期化 → 入力を与える → N tick 進める → 数値で確かめる」を**確実に繰り返せる**ための
実行の境界と観測の契約。`game.state` と `input.inject` だけでは「入力が何 tick 目に入り、取得した状態がいつの結果か」が
曖昧になる。本書はまずそこを固定する。

---

## 0. 方針

- **境界は tick。** 検証ループの単位は描画フレームでも実時間でもなく **simulation tick**(§1)。入力は tick の先頭で
  適用され、状態は tick の終わりで観測される。この 2 点以外で外から触らない。
- **同じ経路を使う。** ヘッドレスも PIE も、通常プレイと同じ 1 フレームの順序(PlayPause.md §14 の表)で 1 tick 進める。
  検証専用の早回しループは作らない。速さは描画と待ちを外すことで出す(§7)。
- **観測とハッシュ対象を分ける。** 表示項目(`[Inspectable]`)を増やしても再現性の判定(`[SimState]` +運動状態)は変わらない(§5)。
- **決定性は「同一ビルド・同一環境」を保証範囲にする。** 固定 dt だけでは足りない。入力の適用順・更新順・乱数・非同期ロードを
  固定して初めてハッシュが揃う(§6)。描画補間は別の完了条件にする。
- **失敗は理由まで出す。** ハッシュ不一致は「最初に異なった tick・Entity・値・期待値・実測値」を JSON で返す(§9)。
- **書き込みの所有者は 1 つ。** 資産の書き込みは、エディタが生きていればエディタが所有する。CLI とエディタが同じ資産を
  別々に書く経路を残さない(§8.4)。
- **最小のループを先に通す。** 機能の広さより「reset → step → state が固定 tick・seed で 2 回同じになる」を最初の完了条件にする(§11)。

## 1. 用語

| 用語 | 意味 |
|---|---|
| **simulation tick**(tick) | ゲーム時間を固定刻み `fixedDeltaSeconds`(物理設定が正本)だけ進める 1 回。**1 tick = ゲームの 1 フレーム**(PlayPause.md §8 の Step と同じ定義)。ワールド倍率 1 なら物理はちょうど 1 回進む |
| tick 番号 `T` | `game.reset` 完了(門が開いた瞬間)を `T = 0` とし、進めるフレームごとに +1。止まったフレームでは増えない。`WorldGameClock` が持つ |
| tick の先頭 / 終わり | 先頭 = 入力評価の直前(PlayPause.md §14 の「入力」の前)。終わり = `EndSimulation` の後・状態通知の前 |
| セッション | `game.reset` から次の `game.reset` / Stop まで。`sessionId`(単調増加)で識別し、古いセッションへの要求は拒否する |
| スナップショット | tick の終わりで取った一貫した状態(§5)。`tick` を必ず持つ |
| ハッシュ | スナップショットのうち**ハッシュ対象**(§5.2)だけから計算する 64bit 値。同一ビルド・同一環境・同一入力で一致することを保証する |
| 入力テープ | tick ごとの(プレイヤー, アクション, 値)の列(§4.3)。記録と再生の形式は同じ |
| シナリオ | C# で書く検証手順(§9)。ランタイム内で走り、結果を JSON で返す |

## 2. 実行の境界(操作の表)

Operations(`Operations.md`)に次の operation を足す。名前は `group.name`。すべて **`Target = Editor` で、実行中のランタイム
(PIE / エディタに接続したスタンドアロン)へ委譲する**(§7.1)。ヘッドレスは同じハンドラを起動引数から呼ぶ(§7.2)。

| 操作 | 必要な契約 | 返すもの |
|---|---|---|
| `game.reset` | 指定レベル・Experience・seed で Play を開始し、**準備完了(門が開く)まで待ち、tick 0 で実効 Pause した状態**で返す | `sessionId`, `tick: 0`, `seed`, `buildId`, `hash`, `readyMs`, `warnings[]` |
| `game.step` | **正確に N tick** 進め、tick `T+N` の終わりまで完了してから返す | `sessionId`, `tick`, `hash`, `loadsCompleted[]`(§6.4) |
| `game.pause` / `game.resume` | 実効 Pause の要求 / 解除(PlayPause.md §10 と同じ) | `tick`, `paused` |
| `game.state` | **tick の終わりの一貫したスナップショット**(§5)。実行中(Pause していない)なら「最後に完了した tick」のもの | スナップショット JSON |
| `game.hash` | `game.state` のハッシュ対象だけを計算して返す(軽い) | `tick`, `hash` |
| `input.inject` | 対象プレイヤー・アクション・**適用 tick**・値・継続 tick 数(§4) | `accepted`, `appliedFrom`, `appliedTo` |
| `input.record` / `input.replay` | tick ごとのアクション状態の記録 / テープの再生(§4.3) | 記録: `ticks`, `path`。再生: `ticks`, `hash` |
| `assets.describe` | 編集できる項目・型・制約・既定値・現在値(§8.1) | スキーマ+値 |
| `assets.get` | 現在値(1 項目または全部) | 値 JSON |
| `assets.set` | 検証・変更・保存・再読込の**どこまで完了したか**を返す(§8.3) | 段階ごとの結果 |
| `playtest.run` | シナリオ(§9)を走らせ、計測値と基準値の比較結果を返す | 結果 JSON |
| `playtest.baseline` | 基準値の更新(実行とは分ける) | 更新した項目 |

### 2.1 順序と同期点

- ランタイムは `game.*` / `input.*` の要求を**フレーム先頭(FrameBegin。`play.pause` 等のコマンド反映と同じ場所)**で取り出し、
  そのフレームの tick に反映する。フレームの途中で状態を触らない。
- `game.step N` は `RequestSteps(N)` を積み、`WorldGameClock` が **tick `T+N` を消費し終えたフレームの終わり**(状態通知の直後)に
  応答を送る。Step の消費は 1 フレーム 1 つ(PlayPause.md §2)なので、PIE では N フレームかかる。ヘッドレスでは描画も
  ペーシングも無いので最速で回る(§7.2)。
- `game.state` は Pause 中なら即時、実行中なら次の FrameBegin で「直前の tick の終わり」の状態を取る(FrameBegin は前の tick の
  終わりと同じ状態)。**要求が tick の途中に割り込むことは無い。**
- `game.step` の要求中に `game.reset` が来たら、進行中の step は `cancelled`(セッション終了)で返す。
- 同一セッションへの `game.step` は直列(2 つ目は 1 つ目の完了まで待ち行列)。`input.inject` は step 中でも受け付け、指定 tick に入る。
- `playtest.run`(§9.1)は `game.step` と排他(どちらかが進行中なら即失敗)。
- C# が見る tick: `ZTime.Tick` は Update 中に写した値(= いま進めている tick − 1)なので、同期点で呼ばれる operation には
  native `ScriptHost::InvokeRuntimeOperation` が params に `_tick`(完了 tick)を注入し、C# の Dispatch がそれで `ZTime.Tick` を
  更新してから処理する(`game.state` / `game.hash` / `input.inject` の `appliedFrom` が完了 tick 基準になる)。同様に `sessionId` は
  `GameControlOperations` が注入する。

### 2.2 `game.reset` の手順

1. Play 中なら Stop(通常の後始末。PlayPause.md §3.1 の Stop 経路)。`sessionId` を +1。
2. レベル・Experience(指定が無ければ GameFramework.md §2 の解決)・seed を起動構成に書く。seed は `WorldGameSettings.seed`(新)。
3. **Pause を予約してから** Play を要求する(PlayPause.md §5 の予約 Pause)。門が開いた瞬間に実効 Pause へ切り替わり、
   `OnBegin` / `Ready` / Update は**まだ走らない**(同 §5 の手順)。ここが `T = 0` の状態。
4. 応答を返す。`hash` は T = 0 のスナップショットから。起動失敗(GameFramework.md §4 の `Failed`)は operation の失敗として理由を返す。

`T = 0` から最初の `game.step 1` で PlayPause.md §5 の「最初の進めるフレーム」の順序(保留リロード → 入力 → OnBegin → Ready → 継続 → 固定ステップ → Update)で tick 1 が進む。
**`OnBegin` の先頭は tick 1 の中**にある。tick 0 は「準備完了・未開始」の状態と定義する。

### 2.3 完了の判定

- `game.reset` → `game.step 120` → `game.state` を 2 回行い、ハッシュが一致する(入力なし)。
- `game.step 1` を 120 回と `game.step 120` を 1 回で同じハッシュ。
- `game.state` の `tick` が要求どおりで、`game.reset` 直後は 0。

## 3. tick カウンタと時計

- `WorldGameClock` に `tick`(uint64)を足す。`BeginFrame` で進めるフレームなら +1。`EnterPlay` で 0。
- `FrameContext`(C#)に `Tick` を足す(interop の版を上げる)。`ZTime.Tick` で読める。C# は自前で数えない。
- 実時間は検証ループに一切現れない。`game.step` の応答時間・`readyMs` は診断で、ゲームの値には使わない。
- **StepMode は `FixedStep` を要求する。** `play.stepmode last` のときは `game.step` を拒否する(「直前の dt」は再現の道具ではない)。
- ワールド倍率(GameTime.md)が 1 でないとき、tick は進むが物理・ワールド時間は倍率どおりに進む。これは仕様(演出中の挙動を tick で確かめられる)。
  検証で「物理 1 回 = 1 tick」を要求するシナリオは、`ctx.RequireWorldScale(1)` で明示する(§9)。

## 4. 入力の注入・記録・再生

### 4.1 適用点

入力は **アクション単位**(`Input.md` の `InputAction`)で注入する。OS のキー入力より下(デバイス層)ではなく、
ゲームに近い位置(アクション状態)に入れる。入力マッピング自体(キー → アクション)のテストは `InputTests` が別途持つ。

- `PlayerInput` に**注入表**(`InjectionTable`)を足す: `(actionHash) → { value, fromTick, toTick }` の列。
- 評価順: デバイス → コンテキスト → バインド評価 → アクション状態 → **注入の上書き**。注入がある tick はそのアクションの
  デバイス由来の値を捨て、注入値で置き換える。トリガー(Pressed / Released / Hold)は上書き後の値の変化から通常どおり計算する
  (注入値が 0 → 1 に変わる tick で Pressed)。
- 適用は tick の先頭の入力評価(PlayPause.md §14 の「入力」)で行う。止まったフレームでは評価しないので、注入も消費されない。
- 注入表の期限が過ぎた行はその tick の終わりに捨てる。`game.reset` で全消去。

### 4.2 `input.inject`

```json
{ "player": 0, "action": "Move", "value": [0, 1], "atTick": 10, "holdTicks": 60 }
```

- `player`: ローカルプレイヤー番号(既定 0)。`action`: アクション名(`Input.md` のハッシュで引く。未知は失敗)。
- `value`: アクションの値型に合わせる(`Bool` = true/false、`Axis1D` = 数、`Axis2D/3D` = 配列)。型不一致は失敗。
- `atTick`: 適用開始 tick。省略 = **次に進む tick**(`T+1`)。過去の tick(`≤ T`)は失敗(`tickPassed`)。
- `holdTicks`: 継続 tick 数(既定 1)。`[atTick, atTick + holdTicks)` の間、値を保つ。
- 同じアクションで期間が重なる注入は**後勝ち**(重なった tick は新しい行の値)。
- 応答: `accepted`, `appliedFrom`, `appliedTo`。

### 4.3 記録と再生(テープ)

- **記録**: tick の先頭で確定した**アクション状態**(注入の上書き後・全プレイヤー分)を、前の tick と違う項目だけ書く。
  形式は JSON 行(`{"tick":10,"player":0,"action":"Move","value":[0,1]}`)。ファイルは `Saved/InputTapes/<name>.jsonl`。
  先頭行はヘッダ `{"seed":…, "level":…, "experience":…, "buildId":…, "fixedDelta":…}`。
- **再生**: テープを注入表へ展開する(`atTick` = 記録 tick、`holdTicks` = 次の変化まで)。再生中は**デバイス入力を全プレイヤーで無視**する
  (テープに無いアクションは 0)。再生の結果は「記録時と同じハッシュ」で判定する(P0-09 の完了条件)。
- テープはアクション単位なので、キーの割り当てを変えても再生できる。マッピングの検証はテープの対象外。
- `input.record start [--name]` / `input.record stop` / `input.replay <name>`。`game.reset` は記録を止める(テープはセッションをまたがない)。

## 5. 状態の観測とハッシュ

### 5.1 スナップショット(`game.state`)

```json
{
  "sessionId": 3, "tick": 120, "gameTime": 2.0, "seed": 42, "hash": "9f1c…", "buildId": "…",
  "worldScale": 1.0, "paused": true, "pendingLoads": 0,
  "entities": [
    { "key": "L:17", "name": "Player", "prefab": "/Game/Prefabs/Player",
      "transform": { "p": [0,1,0], "q": [0,0,0,1], "s": [1,1,1] },
      "physics": { "v": [0,0,0], "w": [0,0,0], "grounded": true },
      "components": { "7/#5:PlayerController": { "hp": 100, "mode": "Walk" } } }
  ],
  "session": { "MatchState": { "remaining": 178.0 } }
}
```

- **Entity の安定キー** `key`: レベル由来は `L:<cooked local id>`(`scene.dump` の Id と同じ番号空間。エディタのセッション id と対応)。
  実行時生成は `S:<spawnSerial>`(セッション内の生成の通し番号。決定的な実行なら同じ番号が付く)。`EntityHandle` の値は出さない
  (保存禁止の型。EntityReference.md)。
- **並び順**: `key` の昇順(L が先、次に S。数値順)。コンポーネントは EntityReference.md のキー `定義元スコープ/#id` の順。
  JSON のキー順・浮動小数の表記(最短往復・`-0` は `0`)を固定する。**並びと表記を固定しないとハッシュも差分も意味を持たない。**
- `components`: C# コンポーネントの `[Inspectable]`(新。フィールド/プロパティ。計算プロパティも可)と `[SimState]`(§5.2)の値。
  `[ZnProperty]`(設計値)は既定で出さない(`--include design` で出す)。
- `session`: `GameSession.GetState<T>()` / `Participant.GetState<T>()` に登録された型のうち `[Inspectable]` を持つもの。
- `--select`(キーの接頭辞・プレハブ・コンポーネント型)で絞れる。省略時の上限は 5000 Entity(`truncated`)。
- 取得は C#(`ScriptHost`)がネイティブから Transform / 物理を読み、C# 側の値と合成して 1 つの JSON にする。
  ネイティブだけで完結させない(C# の状態が主役)。

### 5.2 ハッシュ対象(`[SimState]`)

ハッシュは**再現性の判定**にだけ使う。対象を固定し、表示の都合で変えない。

| 含める | 含めない |
|---|---|
| `tick`, `seed`, ワールド倍率 | 実時間・`readyMs` |
| 全 Entity の Transform(ワールド。float のビット列) | 名前・プレハブのパス |
| 動的 Body / キャラクターの速度・角速度・接地 | 描画専用の状態(アニメの補間・エフェクト・カメラのブレンド) |
| C# の `[SimState]` フィールド(`[Inspectable]` は含めない) | `[Inspectable]` の計算プロパティ |
| 乱数ストリームの位置(§6.2。ゲームプレイ側だけ) | 見た目用の乱数 |
| `spawnSerial` の次の値 | ログ・診断 |

- ハッシュ = 上の項目を §5.1 の並び順で正準バイト列にして FNV-1a 64(`Docs/Design/AssetTypeCanonicalNames` と同じ系統。速さより単純さ)。
- `[SimState]` は `[Inspectable]` を**含意する**(ハッシュ対象は必ず見える)。逆は成り立たない。
- float の量子化はしない。同一ビルド・同一環境ではビット一致が期待できる(§6)。環境をまたぐ比較は保証範囲外。
- 実装(`GameStateSnapshot.ComputeHash`。2026-09-27 時点)が入れているのは tick・seed・spawnSerial・乱数の位置・Entity の**ローカル** TRS・
  `[SimState]`。表のうち**ワールド倍率・動的 Body の速度/角速度/接地・ワールド TRS は未**(C# の interop に無い。足すときは interop の版を上げる)。
  ハッシュは必ず**同期点**(FrameBegin / 実効 Pause)で取る = `game.hash` と `playtest.run` の結果は同じ点の値(§9.1)。
- 差分(§9.3)はハッシュ対象の項目ごとに取る。ハッシュはその要約。

## 6. 決定性の範囲と、固定すべきもの

**保証範囲(P0)**: 同一ビルド(`buildId`)・同一マシン・同一 cooked 閉包・同一 seed・同一入力テープ → 同一ハッシュ列。
マシンやコンパイラをまたぐ一致は目標にしない(SIMD・`fma` の差)。

固定 dt(P0-06)は必要条件の 1 つで、次も固定して初めて成り立つ。

### 6.1 順序

- **入力**: tick の先頭で 1 回評価。注入・テープは §4 の順で適用。フレーム途中の入力読み(`Input.GetAction`)はスナップショットなので順序に依らない。
- **更新順**: `TickScheduler` の位相と priority、同 priority 内は**登録順**。登録順 = Entity の生成順 = cooked の並び(レベル)+ `spawnSerial` の順(実行時)。
  ホットリロードでインスタンスを作り直すときも同じ順に登録する(`ScriptHost` の再生成が Entity 順で走ることをテストで固定)。
- **物理**: Jolt はシングルスレッド `JobSystemSingleThreaded`(`PhysicsWorldImpl.h`。決定的)。並列化するときは Jolt の決定的モードを条件にし、本テストを回帰に使う。
- **ZnTask**: ループ統合(GameplayScriptingModel.md §3)。継続の再開順はキュー順で決定的。**スレッドプールの async は禁止**(既存の原則)。
- **遅延破棄**: `FlushChangedEntities` の直前で 1 回(DeferredDestroy.md)。順序は要求順。

### 6.2 乱数(P0-07)

- `ZnRandom`(`ZenManaged`): アルゴリズムは **PCG32**(状態 64bit・ストリーム選択 64bit・小さく速い・ストリーム独立)。
  定義の真実は **Docs/Design/Random.md**(C++ `zen::RandomStream` と同じ列。派生・保存・スレッドの規約もそこ)。
  `System.Random` はゲームコードで使わない(生成器の警告 `ZENSG008`。アセンブリ名が Tests で終わるものは除外)。
- **ストリームの識別を固定する**: `ZnRandom.Gameplay`(根)は `game.reset` の seed から。名前付きストリームは
  `Gameplay.Derive("weapon.spread")`(親の seed と stream に名前のハッシュを混ぜて新しい (seed, stream) を作る。Random.md §5-2)。
  **呼び出し順ではなく名前で分ける**ので、機能を足しても他のストリームの列が変わらない。個体ごとなら `Derive(永続 id)`。
- `ZnRandom.Visual` は `seed ^ 定数` から派生する別の根。**ハッシュに含めず、見た目側が何回引いてもゲームプレイ側の列が変わらない**
  ことをテストで固定する(P0-07 の完了条件に追加)。
- ネイティブの乱数(エフェクトの GPU 乱数・地形の配置)は見た目扱い。ゲームプレイ判定に使わない(InkTurfShooter.md §0)。
- 各ストリームの状態はスナップショットに入る(§5.2)。`game.reset` は全ストリームを作り直す。

### 6.3 描画補間(P0-06 の別条件)

固定 tick と描画補間は別の完了条件にする。描画補間は 2026-10-25 に入った(PhysicsDisplayInterpolation.md): 物理で動く Entity の
Transform には直前 2 歩の補間(最大 1 歩遅れ)を毎フレーム書き、物理の真実は `CharacterControllerComponent.TryGetState` / 物理のボディ側に残る(UE / Unity と同じ形)。
- 補間は**run 間の再現性を壊さない**: 同じ駆動(`game.step`・固定 dt)なら補間の割合 α は tick の決定的な関数。
- ただし「補間の有無でハッシュが同じ」ではない: 物理で動く Entity とそれを追うカメラの Transform が変わるので、
  全 Entity のローカル TRS を混ぜるハッシュは補間の有無で変わる(2026-10-25 のユーザー決定でこれは許容。ハッシュは同じビルドで再実行したときの
  再現の道具であって、バージョンをまたぐ門番に使わない)。

### 6.4 非同期ロード

- 準備完了までのロードは門(GameFramework.md §4)が待つので tick 0 に影響しない。
- **Play 中のロード完了は、完了する tick が IO に依存する**(決定的でない)。P0 の保証範囲では、シナリオが使うプレハブ・資産は
  Experience の閉包に入れて**事前に読む**。実行中にロードを待った tick は `game.step` の応答 `loadsCompleted[]`(tick と資産)に出し、
  `pendingLoads > 0` の状態でハッシュを比較したときは結果に `nondeterministicLoads: true` を付ける(判定の根拠を隠さない)。
- 決定的にしたいときの手段(後回し): ロード完了の適用を「要求から固定 tick 後」に遅らせるモード。

## 7. 実行形態と入口

### 7.1 エディタ経由(PIE / 接続したスタンドアロン)= AI の主経路

- Operations のハンドラはエディタ側(`ZenEditor.Operations.Editor`)で、EditorLink の新メッセージ
  `RuntimeOperationMsg { requestId, name, paramsJson }` / `RuntimeOperationResultMsg { requestId, ok, resultJson }` でランタイムへ委譲する。
  `console.exec` の `requestId` 相関と同じ形。宛先は `RuntimeTargets.md` §8 の操作対象。
- ランタイム側は `RuntimeOperationRegistry`(C++)に名前 → ハンドラを登録する。`game.*` / `input.*` / `playtest.*` のハンドラは
  **C# 側**(`ScriptHost` 経由。状態の主役が C# のため)。ネイティブだけで済むもの(`game.pause`)は C++。
- 応答は §2.1 の同期点で送る。timeout は operation の `TimeoutSeconds`(`game.step` は N に比例。既定 `N × fixedDelta × 10 + 5 秒`)。
- MCP からは `game_step` 等のツールとしてそのまま見える(Operations.md §6b)。

### 7.2 ヘッドレス(P0-10)

```
Zen-Entry --level=/Game/Levels/Arena --play --headless --seed=42 --ticks=600 --playtest=move.accel90 --json=out/result.json
Zen-Entry --level=… --play --headless --seed=42 --replay=Saved/InputTapes/run1.jsonl --ticks=600 --json=…
```

- `--headless`: 窓なし・**Null RHI**(`ZnRhi/Null` は既存。起動引数での選択は未 = 要追加)・ペーシング無し・音無し。
  1 tick = 1 フレームは変えない(§0)。描画パスは走らない(RenderGraph の実行を飛ばす)。
- `--ticks=N`: **tick で数える**(`--exit-frame` は描画フレーム基準なので使わない)。門が開いてから N tick 進めて終了。
- `--seed`, `--replay`, `--playtest`: §6.2 / §4.3 / §9。`--json` に結果(スナップショットの要約・ハッシュ・シナリオ結果)を書く。
- 終了コード: 0 = 成功、1 = 起動失敗、6 = シナリオ不合格(基準値と不一致)、7 = ハッシュ不一致(`--expect-hash`)。
- ヘッドレスは**引数駆動**で、P0 では実行中の RPC を持たない(RuntimeTargets.md §6 の後から接続で将来足せる)。

### 7.3 Operations 表への追加(Operations.md へ反映)

| 名前 | Target | ReadOnly | Timeout |
|---|---|---|---|
| `game.reset` / `game.step` / `game.pause` / `game.resume` | Editor(ランタイム委譲) | false | reset 120s / step 可変 |
| `game.state` / `game.hash` | Editor(ランタイム委譲) | true | 30s |
| `input.inject` / `input.record` / `input.replay` | Editor(ランタイム委譲) | false | 30s |
| `assets.describe` / `assets.get` | Headless(索引+スキーマ) | true | 30s |
| `assets.set` | Headless / Editor(§8.4 の所有者規則で振り分け) | false | 60s |
| `playtest.run` / `playtest.baseline` | Editor(ランタイム委譲)/ Headless(基準値の更新) | false | 可変 |

## 8. データ資産の読み書き(P0-12)

対象は **ScriptData**(`ScriptData.md`)から始める(武器表・入力・試合設定がこれ)。他の資産型は同じ契約で後から足す。

### 8.1 `assets.describe <path>`

```json
{ "path": "/Game/Data/Weapons/Shooter", "type": "Zen.ScriptData", "class": "InkTurf.WeaponDefinition",
  "fields": [
    { "name": "Acceleration", "type": "float", "default": 12.0, "value": 14.0, "range": [0, 100], "units": "m/s^2" },
    { "name": "Ammo", "type": "int", "default": 100, "value": 100 },
    { "name": "Body", "type": "asset:Prefab", "value": "/Game/Prefabs/Shooter" },
    { "name": "Rules", "type": "subclassOf:GameRules", "value": "InkTurf.TurfRules", "choices": ["…"] }
  ] }
```

- スキーマの出どころは**スクリプト型スキーマ**(`ScriptDataTypes` / `TypeRegistry`。エディタと同じ)。制約は C# の属性から:
  `[Range(min,max)]`・`[Units("…")]`(新。詳細パネルにも同じ属性を使う)・アセット参照の型・`SubclassOf<T>` の候補。
- `value` は ZTFS(`ScriptDataAsset.Values`)を読んで JSON に写す。空なら既定値。

### 8.2 `assets.get <path> [field]`

`describe` の `value` だけ。1 項目指定なら値だけを返す(`--json` で `{ "value": 14.0 }`)。

### 8.3 `assets.set <path> --values '{"Acceleration": 14}' [--no-save] [--no-reload]`

段階と応答を固定する。**どこまで進んだかを必ず返す。**

| 段階 | 内容 | 失敗時 |
|---|---|---|
| `validated` | 型・範囲・参照先の存在・`SubclassOf` の候補内 | ここで止める。何も書かない。理由を項目ごとに返す |
| `applied` | ZTFS に書き込み、`SetValues` で参照の写しを取り直す。**変更前後の値**を応答に含める | — |
| `undo` | エディタ経由なら 1 つの Undo エントリ(`effect.edit` と同じ) | headless では `n/a` |
| `saved` | `--no-save` でなければ保存 | 保存失敗は `applied` まで戻す(メモリ上は戻さない。エディタなら dirty のまま) |
| `reloaded` | `editor`: 開いているアセットエディタ/詳細パネルの再読込。`runtime`: cook → 接続中ランタイムへの再送(SceneSync のアセット経路)。**Play 中は次の `game.reset` で反映**(共有インスタンスは読み取り専用 = ScriptData.md §5) | `runtime: "pending"`(次の reset で反映)を返す |

```json
{ "path": "…", "validated": true, "applied": { "Acceleration": { "before": 12.0, "after": 14.0 } },
  "undo": "entry", "saved": true, "reloaded": { "editor": "done", "runtime": "pending" } }
```

### 8.4 書き込みの所有者(Operations.md の未解決の解消)

- **エディタが同じプロジェクトで生きていれば、資産の書き込みは必ずエディタへ委譲する。** `zen assets set` は発見ファイル
  (Operations.md §4)を見て、エディタが生存していれば `Target = Editor` として実行する(Undo・dirty・再読込がエディタの経路に乗る)。
- エディタが無いときだけ headless で直接書く。**エディタが生きているのに接続できない**(認証失敗・応答なし)ときは失敗(終了コード 3)で、
  `--force-headless` を付けたときだけ直接書く(競合を承知の上での明示)。
- 既存の `assets.create` / `assets.import` / `effect.apply` も同じ規則に揃える(段階 3 で移す。§11)。
- **2026-10-04: アセットを書く op 全般の既定にした**(規則と例外の宣言は Operations.md §3.1。ハンドラは zen.exe とエディタで同じもの =
  `ZenEditor.Operations.Headless`。アセットを書く入口 `AssetEditing` も同じで、違いは応答の `host` だけ)。`assets.create` / `effect.apply` / `effect.preset` /
  `material.*` / `mesh.set-materials` / `texture.set` / `terrain.*` が委譲される。`assets.import` は一括の取り込みなので呼び出しプロセスの
  まま(エディタが生きていると注意が診断に出る)。`assets.set` の `undo` 段階はエディタで `entry`(履歴に 1 段)になった。
  `--force-headless` は未実装(エディタが生きているのに接続できないときは終了コード 3 で失敗する)。

## 9. プレイテスト・シナリオ(P0-11)

### 9.1 書き方

```csharp
[PlayTest("move.accel90", Level = "/Game/Levels/Calibration", Experience = "/Game/Data/Exp_Solo", Seed = 7)]
public static async ZnTask Run(PlayTestContext ctx)
{
    Entity player = ctx.RequireEntity("L:17");            // 安定キーで引く(§5.1)
    ctx.RequireWorldScale(1);
    ctx.Inject(player: 0, "Move", new Vector2(0, 1), holdTicks: 300);
    float target = ctx.Read<PlayerController>(player).MaxSpeed * 0.9f;
    int tick = await ctx.StepUntil(() => ctx.Speed(player) >= target, maxTicks: 300);
    ctx.Measure("ticksTo90pct", tick, tolerance: 2);     // 基準値との比較は整数 ±2 tick
    ctx.Measure("overshoot", ctx.Speed(player) / ctx.Read<PlayerController>(player).MaxSpeed, tolerance: 0.02);
}
```

- シナリオは**ゲームのアセンブリ**に書く(ゲームの型を直接読むため)。`PlayTestContext` は `ZenManaged` の API。
- `ctx.Step(n)` / `ctx.StepUntil(...)` は `await ctx.Ticks(n)` = ランタイムを**外から**動かすのではなく、シナリオ自身が tick の中で
  `NextFrame` を待つ。進行はランタイムの通常経路(§0)。`ctx.Inject` は §4.1 の注入表に書く(外からの `input.inject` と同じ表)。
- **開始・終了・排他はランタイム(`GameControlOperations`)が持つ**(2026-09-27 レビュー反映)。`playtest.run` は Pause 中の tick で
  シナリオを C# に始めさせ(`scenarioStartTick` = その tick)、**同じフレームで** Resume を予約する。エディタが別の要求で Resume して
  から送る形にはしない(通信時間ぶん tick が進み、開始状態が毎回変わる)。C# の完了通知は tick の途中で出るので、ランタイムは Pause を
  予約し、**実効 Pause になった同期点**で `game.hash` と同じハッシュを取り、`hash` / `endTick` / `ticks` / `sessionId` を結果に足して返す
  (C# はこれらを書かない)。同時に 1 本(2 本目は即失敗 `already in progress` + hint)。`playtest.cancel` / `game.reset` / Play 停止で
  取り消し(`ok:false, cancelled:true`)。`game.step` は実行中に受けない。ヘッドレスでは終了する。
- エディタ側(`PlaytestRunHandler`)は要求を 1 回送って待つだけ。timeout / `$/cancelRequest` では `playtest.cancel` を **5 秒上限**で送り、
  届かなくても待ち続けない(次の `playtest.run` が「実行中」で失敗し、hint が `playtest.cancel` へ誘導する)。
- C# のハンドラが params から読む `sessionId` はランタイムが転送時に注入する(エディタは渡さない = 出どころが 1 つ)。
- `ctx.Measure(name, value, tolerance)` の値が結果 JSON に入る。`ctx.Fail(reason)` で不合格。例外は不合格+スタック。

### 9.2 実行と結果

```json
{ "name": "move.accel90", "ok": false, "seed": 7, "ticks": 212, "hash": "…", "buildId": "…",
  "measures": { "ticksTo90pct": { "value": 41, "baseline": 38, "tolerance": 2, "ok": false },
                "overshoot":    { "value": 0.01, "baseline": 0.01, "tolerance": 0.02, "ok": true } },
  "failures": [ { "kind": "measure", "name": "ticksTo90pct", "expected": 38, "actual": 41 } ] }
```

- 結果の `hash` は**同期点(終了後の実効 Pause)**の値で、その直後の `game.hash` と一致する。`scenarioStartTick`(C#)と `startTick`(ランタイム)は
  同じ tick。`cancelled: true` のときは `failures[]` に `kind: "exception"` の理由が入る。
- 基準値: `Docs/Baselines/PlayTest/<name>.json`(`measures` と、あれば `hash`)。無ければ `ok` は計測値の有無だけで決め、`baselineMissing: true`。
- `playtest.baseline <name> [--from result.json]` で更新する。**`playtest.run` は基準値を書かない**(テスト実行と基準値の更新を分ける)。
- 既存の画像基準(`Docs/Baselines/Terrain`)と同じ置き場・`history/` の運用に揃える。

### 9.3 ハッシュ不一致の理由

`game.step` / `playtest.run` / `--expect-hash` でハッシュが違ったときは、**最初に異なった tick**を二分せずに出すため、
比較対象の実行が tick ごとのハッシュ列(`hashes[]`。`--hash-every=N` で間引き可)を持つ。差が出た tick で `game.state` を
両者から取り、§5.1 の並び順で最初の差を返す。

```json
{ "kind": "hash", "firstDivergentTick": 87, "entity": "S:3", "path": "physics.v[1]",
  "expected": -0.4213, "actual": -0.4198, "note": "loads completed at tick 85: /Game/Prefabs/Bot" }
```

2 回目の実行が手元にあるとき(replay・再実行)に限り差分を出せる。無いときは `firstDivergentTick` とハッシュだけ。

### 9.4 テスト基盤としての拡張(設計・未実装。2026-10-02 改訂)

`[PlayTest]` を、**ゲームプレイの検証**について AI が書く・回す・直すを自分で回せるテストにする。
参考にしたのは xUnit(書き方)と UE の Functional Test(ゲーム内で動く作り)。後者は筆者の知識による概要で、UE の文書やコードは確かめていない。

**範囲**: 画像の撮影・比較は PlayTest に入れない。描画の検証は GoogleTest(機能単体)と RenderCheck(実レベルの撮影)が受け持ち、
入口・結果の形・比較・基準の承認は `TestHub.md` で一本化する。理由は §9.4.1。

#### 9.4.1 PlayTest に入れないもの(2026-10-02 のレビューで判明)

ランタイム内の C# の流れの中で、ロードや撮影を待つと次が起きる。RenderCheck(撮影ごとに Zen-Entry を起動)は構造で避けている。

| 問題 | 根拠 |
|---|---|
| テストの中でレベルを読み直すと、実行中のテスト自身が取り消される | `game.reset` は実行中のプレイテストを取り消す(`GameControlOperations.cpp` の reset 処理)。Play 停止は全 ZnTask を取り消す(`ScriptHost.cs`) |
| 撮影を待つ間の時計が決まらない | 実効 Pause 中のフレームでは C# の ZnTask を進めない(`ScriptHost.cs` の非進行フレーム)。tick を進めて待てば、I/O の速さで撮影時の状態が変わる |
| 撮影の取り消し後に、次のテストが前の画像を受け取りうる | 同じ viewport に受け取っていない結果があると新しい要求を置かない(`ViewportContext::RequestCapture`)。読み戻し中の重ねての要求は描画側が捨てる。`ViewportCaptureSubsystem` は要求の前に、残っている結果を捨てる(読み戻し中だった前の撮影が後から届く場合は残る) |

したがって PlayTest は **`game.reset` を呼ばない・撮らない**。最初のレベルは実行の前に決める(§9.4.3)。Play 中にレベルを替えるときは、
ゲームと同じレベル遷移(`LevelTransition.md`。未実装)を通り、プレイテストはセッションの層にいるので遷移をまたいで生き残る(`LevelTransition.md` §10)。絵で確かめたいゲームプレイは
「終了後の同期点で撮る」宣言(§9.4.7、後回し)に限る。

#### 9.4.2 方針

- **テストは C# のコードに書く。** レベルの物は安定キー(`RequireEntity("L:17")`)で参照する。
- **ゲームと同じ経路で動く**(§0)。
- **結果の形を先に決める**(§9.4.5)。形は `TestHub.md` の共通形式に従う。
- **止まらないテストを作れない**: tick の上限(協調的な打ち切り)と、実時間の監視(外からの打ち切り)の 2 段(§9.4.6)。
- **基準値の更新は人が承認する**(§9.2 のまま。`playtest.run` は基準値を書かない)。

#### 9.4.3 書き方

```csharp
[PlayTest("move.accel90", Level = "/Game/Levels/Calibration", Tags = ["move"], TimeoutTicks = 600)]
[Case("walk", 1.0f)]
[Case("halfStick", 0.5f)]
public static async ZnTask Accel(PlayTestContext t, float stick)
{
    Entity player = t.RequireEntity("L:17");
    t.Inject(player: 0, "Move", new Vector2(0, stick), holdTicks: 300);
    long tick = await t.StepUntil(() => t.Speed(player) >= t.Target(player), maxTicks: 300);
    t.Expect.True("reached", tick >= 0);
    t.Expect.Near("ticksTo90pct", actual: tick, expected: t.Baseline("ticksTo90pct"), tolerance: 2);
}
```

| API | 中身 |
|---|---|
| `[PlayTest(name, Level, Tags, TimeoutTicks, Skip, Requires)]` | `Level` は**実行の前**にランナーが読み、門が開いてから `game.reset` → シナリオ開始(§9.1 の開始手順は変えない)。シナリオ中にレベルは変えない。`Requires` を満たさないときの扱い(`error` か、明示して許したときだけ `skipped`)は `TestHub.md` §3 の共通規則に従う(PlayTest 側で独自に SKIP を決めない) |
| `[Case(label, args...)]` | 引数つき。ケース名は `name[label]`。引数の型がメソッドと合わなければ**一覧の時点で**エラー |
| `t.Expect.Equal / Near / True(check, ...)` | 不合格を積んで続行。失敗は check 名・期待値・実際の値・場所(`CallerFilePath` / `CallerLineNumber`)・tick を持つ |
| `t.Require.*` | 不合格で打ち切る(例外で抜け、`failed` として記録。`error` にはしない) |
| `t.RequireEntity` / `t.Fail` / `t.Measure` | 既存のまま残す(既存のシナリオを壊さない)。分類は §9.4.5 |

#### 9.4.4 開始・終了・後始末の順序

§9.1 の開始と終了の契約(Pause 中の tick で開始・同じフレームで Resume を予約・終了後の実効 Pause の同期点でハッシュ)を変えずに、
後始末を**ハッシュの後**に置く。

1. ランナーがレベルを用意する(必要ならロードして門が開くのを待つ)→ `game.reset`(シード・セッションを決める)
2. Pause 中の tick でシナリオ開始 → Resume(§9.1)
3. シナリオ終了(完了 / 打ち切り / 例外 / 取り消し)→ Pause を予約
4. **実効 Pause の同期点**で: 終了 tick・`game.hash`・結果の確定
5. 後始末: 注入表を空にする・テストが上書きした CVar を戻す・カメラの指定を戻す・Pause の状態を開始前に戻す
6. 排他を外す(次の `playtest.run` を受け付ける)

後始末を 4 より前に行わない(終了フレームの残りが別の条件で動くのを防ぐ)。後始末は 4 で取ったハッシュに影響しない。

上の 1〜6 は**シナリオが終わっても World が残る場合**(完了・tick の上限による打ち切り・例外・`playtest.cancel`)の順序。
World やプロセスが先に無くなる場合は同期点のハッシュを取れないので、次のように分ける。

| 終わり方 | 4(同期点) | 5(後始末) | 結果 |
|---|---|---|---|
| `game.reset` による取り消し | 取らない | 新しいセッションの reset が担う(注入表・Pause の状態は reset で初期化される。CVar とカメラの指定は reset の手順に戻す処理を含める) | `cancelled`・`hash: null`・`hashUnavailable: "sessionReset"` |
| Play の停止・World の破棄 | 取らない | World と一緒に消える。CVar の上書きはランタイムが停止の手順で戻す | `cancelled`・`hash: null`・`hashUnavailable: "worldDestroyed"`(`GameControlOperations` の World 消失の分岐で返す) |
| 実時間の監視によるプロセス終了(§9.4.6) | 取れない | プロセスごと消える(次は新しいプロセス) | ランナーが `timedOut`・`killed: true`・`hash: null` を書く |

どの場合も、排他は結果を返すときに外す。`hash: null` のときは理由(`hashUnavailable`)を必ず付ける。
次のテストは必ず 1 の `game.reset` から始まるので、後始末の漏れは次のテストのハッシュではなく、後始末の検査(§9.4.8 の C)で見つける。

#### 9.4.5 結果

形は `TestHub.md` §4 の共通形式。PlayTest 固有の項目は `seed` / `startTick` / `endTick` / `hash` / `sessionId`。

| `status` | 条件 |
|---|---|
| `passed` | 不合格なし・例外なし |
| `failed` | 判定の不合格: `Expect` / `Require` / `Measure`(基準値との不一致)/ `Fail` / ハッシュの不一致 / シミュレーション異常(`SimulationFaults`) |
| `error` | シナリオが例外で抜けた(`Require` の打ち切りは除く)・ケースの引数の不一致・シナリオが見つからない・開始の前提が満たせない(Play していない・レベルが読めない) |
| `timedOut` | tick の上限か実時間の上限に達した。`waitingOn`(待っていたもの: `StepUntil` の述語の場所・`Ticks` の残り)を付ける |
| `skipped` | 属性の `Skip`(理由必須)、または `TestHub.md` §3 で明示して許した前提の不足。理由つき |
| `cancelled` | `playtest.cancel` / `game.reset` / Play 停止 |

- 失敗の `kind`: `expect` / `require` / `measure` / `fail`(既存の `Fail`)/ `simulationFault` / `hash` / `exception`。
- **status は「どう失敗したか」で、「誰のせいか」ではない。** 必要な Entity が無い(`RequireEntity`)は `failed`(`kind: require`)。
  ゲームの不具合で消えたのか、テストの指定が古いのかは結果からは決めない。
- 複数が重なったときの優先: `cancelled` > `timedOut` > `error` > `failed` > `skipped` > `passed`。重なった失敗は全て `failures[]` に残す。
  status は「どう終わったか」を 1 つ選ぶだけで、**判定の不合格は `verdictFailed` で別に持つ**(取り消し・時間切れの前に出た不合格を合否から消さない。`TestHub.md` §4 / §5.2)。
- tick の上限による打ち切りは、内部ではスコープの取り消しで実装するが、結果は `timedOut`(利用者の取り消しの `cancelled` と区別する)。
- 基準値が無い計測は `failed` にしない。check 単位で `baselineMissing` とし、集約の規則は `TestHub.md` §5。

#### 9.4.6 止まらないこと

| 段 | 仕組み | 効く場面 |
|---|---|---|
| tick の上限(`TimeoutTicks`) | ランタイムが tick を数え、上限でシナリオのスコープを取り消す(協調的) | `StepUntil` が条件を満たさない・待ちが終わらない |
| 実時間の監視 | ランナー(プロセスの外)が実時間の上限で打ち切る。応答が無ければ**プロセスを終了**する | シナリオが await の前後で無限ループ(フレームが進まない)・ランタイムが固まった |

- 実時間の上限は `TimeoutTicks × fixedDelta × 係数 + 固定の余裕`(既定は設定で持つ)。
- プロセスを終了したら、そのテストは `timedOut`(`killed: true`)。一括実行(§9.4.7)は**ランタイムを起動し直して残りを続ける**。
  エディタの PIE で回しているときは起動し直せないので、残りを `cancelled` にして止める(理由つき)。
- 既存の `PlaytestRunHandler` の「取り消しを 5 秒上限で送って待たない」はそのまま残す(上の実時間の監視はそれに加えて、プロセスを終了させる段)。

#### 9.4.7 一括実行と一覧

- 一覧(`playtest.list`)は、名前・ケース・タグ・`Level`・`Requires`・`TimeoutTicks`・直近の所要時間を返す。
- 一括実行: `playtest.run --tag move` / `--all` / 名前の列。ランナーはテストを `Level` ごとにまとめ、同じレベルの続くテストはロードを共有する
  (間は §9.4.4 の 1 の `game.reset`)。1 本の `error` / `timedOut` で止めない。最後に要約を返す。
- 実行の主体はヘッドレスの Zen-Entry(§7.2。段階 4 の `--headless` / `--playtest` / `--json`)を本命とし、エディタ経由(§7.1)は
  1 本ずつの対話的な実行に使う。プロセスを分けられるのはヘッドレスだけ。
- 後回し: **終了後の同期点で撮る**宣言(`[PlayTest(CaptureAtEnd = "名前")]`)。§9.4.4 の 4 で、実効 Pause のまま描画だけを回し、
  ストリーミングが静かになるのを待って撮る(Zen-Entry の撮影待ちと同じ判定・同じ「時刻を止めて待つ」)。比較は `TestHub.md` の部品。

#### 9.4.8 段階

| 段 | 内容 | 完了条件 |
|---|---|---|
| A | 結果の共通形式(status・構造化した失敗・場所・`repro`)と `Expect` / `Require`。既存の `Fail` / `Measure` / 異常を新しい分類へ | 既存のシナリオがそのまま動き、新しい形を返す。`failed` / `error` / `cancelled` を区別できる |
| B | 属性(`Case` / `Tags` / `TimeoutTicks` / `Skip` / `Requires` / `Level`)と一覧 | ケースごとに選んで実行できる。tick の上限で `timedOut` |
| C | §9.4.4 の順序の実装と、後始末の検査 | 後始末が漏れたら検査が落ちる(注入表・CVar・Pause の状態を開始前と比べる) |
| D | ヘッドレスの一括実行と実時間の監視(段階 4 の `--headless` に依存) | わざと無限ループするシナリオで、ランナーがプロセスを終了し、残りを続ける |

各段の検査は**ネイティブの経路を通す**: 今の `ScriptVerificationLoopTest` は `ScriptHost::InvokeRuntimeOperation` を直接呼び、
`GameControlOperations`(開始の Resume・終了の Pause・同期点のハッシュ)を通らない。段 A から、`GameControlOperations` 経由で
「開始 tick」「終了後の `game.hash` と結果の `hash` の一致」「reset による取り消し」を確かめるテストを足す。
また、ScriptingTests の初期化失敗は DLL が無い場合以外も一律 SKIP になっている。DLL が無い場合だけを SKIP にし、それ以外は失敗にする。

## 10. 物理側の契約(P0-01 / P0-04 / P0-05 に足す)

後のゲームコードが依存するので、API を出す前に決めておく。詳細は `Collision.md` へ写す。

| 項目 | 契約 |
|---|---|
| 命中の順序(全ヒット) | 距離の昇順。同距離は Body id の昇順(安定)。最近ヒットは同じ規則の先頭 |
| 開始時の重なり | 距離 0・`startPenetrating: true`・法線は分離方向(取れなければ逆向きの射線)。既定で**含める**(無視は呼び出し側のフラグ) |
| 無視対象 | Body の集合と Entity(その Entity の全 Body)。自分自身は既定で無視しない(明示) |
| Body ⇔ Entity | 各ヒットは `EntityHandle` + `ComponentHandle`(どのコライダーか)を返す。Body id は C# に出さない |
| 形状の切り替え(P0-04) | 障害物に阻まれたら**切り替えず** `false` を返し、阻んだ法線と Body を返す。部分的な拡大はしない |
| 複数コライダー(P0-05) | 接触/重なりイベントは**コライダーの組**ごと(Entity の組ではない)。同じ Entity の別コライダーは別イベント |
| 破棄時の Exit | 遅延破棄の flush で、重なり中の相手へ `Exit(reason: Destroyed)` を配る。相手が同時に破棄されるときは両方に配る |
| イベントの時点 | 物理の固定ステップの直後・同じ tick 内の `[Update]` より前(順序を固定。C# はキューから読む) |

BVH(P0-02)は AI 検証基盤の前提にしない。線形走査で計測を先に取り、導入後は**同じクエリ集合で結果が同値**(順序を含む)と
更新コストの比較を完了条件に足す。

## 11. 実装の段階

小さな検証ループを先に完成させる。各段階の完了条件は「AI が CLI で確かめられる形」。

| 段階 | 内容 | 完了条件 |
|---|---|---|
| **1** | `tick` カウンタ・`WorldGameSettings.seed`・`ZnRandom`(P0-07)・`RuntimeOperationMsg` 経路・`game.reset` / `step` / `state` / `hash`・`[SimState]` / `[Inspectable]`・安定キー・正準 JSON | §2.3 の 3 条件。ScriptingTests で並び順・表記の固定。PIE で `zen game reset/step/state` が通る |
| **2** | `input.inject`・注入表・簡単な C# シナリオ(`PlayTestContext` の最小: Inject / Ticks / Read / Measure)・`playtest.run`(基準値なし) | 同じ注入で 2 回同じハッシュ。「前に歩く」シナリオが tick 数を返す |
| **3** | `assets.describe` / `get` / `set`(段階と応答)・所有者規則・`[Range]` / `[Units]`・runtime への再読込(次の reset) | 「加速度を変更 → 90% 速度到達 tick を計測」が `assets.set` → `game.reset` → `playtest.run` で完走し、値が変わる |
| **4** | `input.record` / `replay`・基準値の比較と `playtest.baseline`・ハッシュ列と最初の差分(§9.3)・ヘッドレス(`--headless` / `--ticks` / `--json` / Null RHI の選択)・物理契約(§10)の API とテスト | テープ再生で同じハッシュ。基準値との不一致が理由付きで出る。ヘッドレスが終了コードで合否を返す |
| **5** | 計測に応じた最適化(BVH 等。同値性テスト付き)・描画補間(§6.3)・ロード完了の固定 tick 化(§6.4) | 最適化前後で同じハッシュ列 |

段階 1〜3 を InkTurfShooter.md §4 の「P0」の完了とみなす。P0-01〜05(物理)は段階 4 と並行してよいが、§10 の契約に従う。

## 12. 実装状況

2026-10-02 にコードの有無で確認した(各操作が実機で通るかまでは、この確認では見ていない)。

| 段階 | 状況 | 確認した場所 |
|---|---|---|
| 1 | `game.reset` / `step` / `state` / `hash`・`[SimState]` / `[Inspectable]` あり | `Entry/Private/GameControlOperations.h`、`ZenEditor.Operations/Contracts/GameOperations.cs`、`Managed/ZenManaged/GameStateSnapshot.cs` |
| 2 | `input.inject`・`PlayTestContext`(Inject / Ticks / StepUntil / Measure / Fail / RequireEntity)・`playtest.list` / `run` / `cancel` あり。**§9.1 の属性の `Level` / `Experience` / `Seed` と `ctx.Read<T>` は無い**(属性は名前と説明だけ) | `Managed/ZenManaged/PlayTest.cs`、`ScriptingTests/Private/ScriptVerificationLoopTest.cpp` |
| 3 | `assets.describe` / `assets.get` / `assets.set` あり | `ZenEditor.Operations/Contracts/AssetValueOperations.cs` |
| 4 | 未着手: `input.record` / `replay`、`playtest.baseline`、Zen-Entry の `--headless` / `--ticks` / `--json`、Null RHI の起動時選択 | grep で該当なし |
| 5 | 未着手 | — |

画像の撮影と比較は本書の外で、`RenderCheck.md`(JSON シナリオ + Zen-Entry の起動引数で撮影)が実装済み。§9.4 で両者をつなぐ。
