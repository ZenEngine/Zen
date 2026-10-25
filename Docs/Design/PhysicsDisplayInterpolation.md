# 物理の表示補間(固定ステップの結果を描画へ滑らかに渡す)

状態: **実装済(2026-10-25。Issue [#99](https://github.com/ZenEngine/Zen/issues/99)。実機の計測 §5.3 と RenderCheck §5.4 は未)**。
2026-10-25 の経緯: 最初は「表示姿勢を Transform と別の層(`WorldDisplayTransforms`)に持つ」Godot 型で実装し Codex 2 巡 + 実装 1 巡を通したが、
ユーザーの指摘(UE/Unity に無い概念で設計が増える)で **UE / Unity 型(補間値を Transform に書く)に作り直した**(§1 D2)。
確認は「補間 On / Off で物理の真実(`CharacterControllerComponent.TryGetState`)が一致」と「止まって見えるフレームが無い」で行い、`game.hash` の修正前後の比較はしない(§2.2)。
関係する設計書: `CharacterPhysics.md` §2(固定ステップの契約)、`GameTime.md` §5(物理の時計)、`PlayPause.md` §8(Step 幅)、
`CameraModel.md` §9-1(カメラ確定の位相)、`GameVerificationLoop.md` §6.3。

## 0. 症状と原因

描画が物理の固定ステップ(既定 1/60 秒)より速いと、剛体とキャラクターの動きが階段状になる。RPG の主人公(5 m/s・約 167 FPS)では
64% のフレームで位置が変わらず、動くフレームは必ず 1 歩ぶん(0.0833 m)飛ぶ(#99 の計測)。

- 物理は `WorldPhysicsAttachment::Step` のアキュムレータで 0 回以上の固定ステップを進める。
- Entity の Transform への書き戻しは**歩を進めたフレームだけ**だった。歩と歩の間を埋める仕組みが無かった。
- カメラも同じ値(`CharacterControllerComponent.TryGetState` の位置)から追うので、主人公とカメラが不揃いのリズムで止まる・飛ぶ。加えてカメラの確定が
  C# の PreRender 位相より前だったので、PreRender で動くカメラ追従は 1 フレーム遅れで写っていた(D6)。

UE の「semi-fixed(可変 dt を上限で丸める)」は採らない。Zen はスクリプトの `FixedStep` と物理の 1 歩を 1:1 に対にして
dt の二重性を解いており(`CharacterPhysics.md` §2)、ゲーム検証ループが固定刻みの決定性に乗っている。
固定ステップのエンジン(Unity の `Rigidbody.interpolation`・UE の Async Physics・Godot の物理補間)はいずれも「描画側で直前 2 歩を補間する」形。

## 1. 決定

| # | 決定 | 理由 / 却下した案 |
|---|---|---|
| D1 | **物理の真実は物理側**(Jolt のボディ・`PhysicsCharacter`・`CharacterControllerComponent.TryGetState`)。固定ステップの結果で、補間の影響を受けない | 判定・移動の判断はここから読む(`CharacterPhysics.md` §2 の契約どおり) |
| D2 | **Entity の Transform には直前 2 歩の補間を毎フレーム書く**(UE / Unity と同じ)。Transform = 画面に出ている位置 = 最大 1 歩遅れ | 当初の「別層(`WorldDisplayTransforms`)に持ち、描画・カメラだけが読む」(Godot 型)は、読み手(binder / SpringArm / CameraDirector / C# 境界)全部の読み替えと新しい概念が要り、ハッシュを守る根拠も §2.2 の決定で無くなったので撤回 |
| D3 | 補間 = 位置は線形、回転は短い方の弧を等速で進む球面線形補間(`Quaternion::Slerp`。他エンジンと同じ)。**α = アキュムレータ ÷ 固定刻み、例外なし**(§2) | 外挿(α > 1)は衝突で突き抜けて見える。「余り 0 なら最新を見せる」特例はヒッチの直後や固定 dt の直後の短いフレームで逆走する(Codex 2 巡目)。当初は Nlerp だったが、1 歩の間を一定の角速度で回す意味と他エンジンとの一致からユーザーの指示で Slerp へ(2026-10-25) |
| D4 | 履歴(直前の歩の前後)は固定ステップのループの**中**で歩ごとに更新する | ループの外では複数歩のフレームの中間が取れない |
| D5 | 履歴を捨てて(前の位置から滑らない)その場で Transform へ書く: Teleport・状態の復元・結線・Play 開始 | |
| D6 | **カメラの確定(`GameViewportClient::LateUpdate` = `CameraDirector::Advance`)を C# の PreRender 位相の後へ動かす** | `UpdatePhase.PreRender` は「カメラ追従用」と文書化され、RPG / SpeedSter のカメラはここで動くのに、Director は前フレームの位置を写していた。`CameraModel.md` §9-1 が「見直す」としていた項目 |
| D7 | 見えない差(0.01 mm / 回転の成分差 1e-6)は書かない | 静止した剛体は Jolt の float 丸めで歩ごとに 1e-7 m 揺れ、α が変わるたびに 1 ulp 違う値になって MarkChanged が毎フレーム出る(実装で判明) |
| D8 | 切り替えは 3 段: CVar `physics.DisplayInterpolation`(既定 1。全体)・World 単位の `SetDisplayInterpolation`(テスト用)・**剛体 / キャラクターごとの `Interpolate` プロパティ**(`RigidBodyComponent` / `CharacterControllerComponent`。既定 true)。Off = その Transform に最新の歩を書く(従来) | 計測の比較と切り分け。剛体ごとの Off は、物理と画面を一致させたい物(自分で Transform を読んで判定する物・ネットワークで補正する物)のため。Unity(`Rigidbody.interpolation`)・Godot(Node の `physics_interpolation_mode`)に同じ単位の設定があるので最初から足した(ユーザー指示。UE は剛体ごとの公開設定を確認できず、全体の設定だけと理解)。環境変数は使わない |
| D9 | 物理の頻度を上げる・キャラクターだけ描画 dt で動かす、はしない | 階段が細かくなるだけ / 決定性を失う(#99 案 c・d) |

## 2. 式と時間の意味

固定刻みを h、フレーム末のアキュムレータを a(0 ≤ a < h)とする。各剛体・キャラクターについて、直前の歩の前後の姿勢 `prev` / `curr` を持つ。

```
α         = a / h                        (0 ≤ α < 1。補間 Off(全体 / その剛体)のときは 1)
Transform = Lerp(prev.位置, curr.位置, α), Slerp(prev.回転, curr.回転, α)
```

- 歩を進めた直後は α ≈ 0 なので Transform ≈ `prev`(= 直前まで出していた `curr`)。歩の境目で絵は飛ばない。
- 歩を進めないフレームでも α は増えるので、Transform は `curr` へ向かって毎フレーム進む。1 フレームの移動量 = 速さ × フレーム dt。
- Transform は物理より最大 1 歩遅れる。遅延を縮めたいなら h を小さくする(外挿はしない)。
- 表示時刻は「最新の歩の時刻 − h + a」で単調に進む(逆走しない)。a = 0 のときは `prev`。
- 帰結: dt が h の整数倍の駆動(`game.step`・`app.FixedDeltaSeconds` = h)では Transform は常に**ちょうど 1 歩遅れ**(一定の遅れ。run 間では同じ値)。

### 2.1 特別な状況

| 状況 | a / α | 見え方 |
|---|---|---|
| ヒッチで `maxStepsPerFrame` を超え、アキュムレータを 0 に捨てた | a = 0 → α = 0 | 最新の歩の 1 つ前。次の短いフレームからそのまま前へ進む(逆走しない) |
| デバッグ Pause の止まったフレーム(dt = 0。`Step(0)` は呼ばれる) | a 不変 → α 不変 | `prev` / `curr` / α が不変なので値は同じ = 書かない(MarkChanged も出ない) |
| デバッグ Step(Step 幅 = h) | 歩を 1 回進め、a は不変 | Transform は α の位置のままちょうど 1 歩進む(a = 0 なら 1 歩遅れを見せ続けるが、Step ごとに 1 歩動く) |
| `play.stepmode last`(Step 幅 = 最後の通常 dt) | 通常のフレームと同じ式 | 0 歩なら α だけ進む。決定的(dt が記録されている) |
| 固定 dt で回す撮影(`app.FixedDeltaSeconds`) | a は tick の決定的な関数 | 常に 1 歩遅れの絵(run 間では同じ)。RenderCheck の Golden に物理で動く物が写っていれば 1 歩ぶんずれる(§5.4) |
| スリープ中の剛体 | 履歴は `prev = curr` | 動かない。復帰の最初の歩も飛ばない。スリープ直前の歩の微小移動(しきい値以下)は見えない |

### 2.2 決定性(何が保たれ、何が変わるか)

- 物理の真実(D1)は、補間の有無・フレーム dt に関係なく同じ。
- Transform(= `game.hash` が混ぜる全 Entity のローカル TRS)は、物理で動く Entity とそれを追うカメラで値が変わる。
  同じ駆動(`game.step`、または `app.FixedDeltaSeconds` の通常実行)なら α は tick の決定的な関数なので、run 間の再現性は保たれる。
- **ハッシュの修正前後の比較は確認方法にしない**(2026-10-25 ユーザー決定。ハッシュは同じビルドで再実行したときの再現の道具で、
  バージョンをまたぐ門番ではない)。`GameVerificationLoop.md` §6.3 に書いた。
- `input.replay` / `input.record` はまだ実装が無い。`playtest.run` は `RequestResume` で通常フレームを回す(固定歩駆動ではない)。

## 3. 構成

```
Update 位相
  0   C# Update                       … Transform(補間値)や TryGetState(物理の真実)を読む
  100 WorldPhysicsAttachment::Step    … 固定ステップ 0 回以上。歩ごとに prev/curr を更新(CaptureStepPoses)
                                         ↓ 末尾(毎フレーム)で α を出し、補間した姿勢を Transform へ書く(WriteBackTransforms)
  200 WorldSpringArmAttachment        … 根元の Transform(補間値)を読む。変更なし
PreRender 位相
      C# PreRender(カメラ追従)        … 追う相手の Transform を読む(Entity.GetWorldTransform)
      WorldAnimationAttachment        … 変更なし(速度はスクリプトが物理の速度から与える)
カメラ確定(D6 でここへ移した)
      GameViewportClient::LateUpdate  … CameraDirector::Advance。変更なし
同期点
      RenderSceneBinder::FlushChangedEntities … Transform の変更マークで同期。変更なし
```

### 3.1 物理(`WorldPhysicsAttachment`)

- `BodyBinding` / `CharacterBinding` に `PoseHistory`(`prev` / `curr` の位置と回転、最後に書いた値)。
- `Step` のループの中、`_physics.Step` と `UpdateCharacters` の後に `CaptureStepPoses()`: アクティブな Dynamic 剛体とキャラクターについて
  `prev = curr; curr = 今の姿勢`。スリープ中の剛体は `prev = curr`。Query ボディ(Sensor)はここで solid の**物理の**姿勢に追従させる。
- ループの後(歩数に関係なく毎フレーム)`WriteBackTransforms()`: α を決めて(§2)`PoseHistory::Interpolate` で補間し、最後に書いた値と
  見分けがつかなければ書かない(D7)。書くときは `WriteBackEntityTransform`(親があればローカルへ逆合成。従来どおり)。
- 履歴を捨ててその場で書く(D5): `TeleportCharacter` / `RestoreCharacterState`(`SnapCharacterTransform`)、`BindEntity`(結線の姿勢で `Reset`)、
  `BeginPlay`(全部の履歴を今の物理の姿勢へ `Reset` して書く。同じ World で Play をやり直しても前回の歩へ戻らない)。
- 将来の時間グループの凍結(`GameTime.md` §5)の開始・解除でも履歴を捨てる(凍結の実装時)。
- CVar `physics.DisplayInterpolation`(bool・既定 1)。0 のとき α = 1(最新の歩)。World 単位の `SetDisplayInterpolation(bool)` と AND。
- 剛体 / キャラクターごとの Off: `RigidBodyComponent::Interpolate()` / `CharacterControllerComponent::Interpolate()`(ZNPROPERTY `_interpolate`。既定 true)を
  `BindEntity` で `BodyBinding::interpolate` / `CharacterBinding::interpolate` に写し、`WriteBackTransforms` でその結線だけ α = 1 にする
  **結線時に 1 回だけ読む**(質量・摩擦と同じ): Play 中にプロパティを書き換えても、その Entity が結線し直される(コンポーネントの付け外し・
  レベルの再読み込み)までは効かない。プロパティの変更は再結線を起こさない(`WorldPhysicsAttachment` は `OnEntityReady` と
  `OnComponentRemoving` だけを見る)。履歴の記録は On / Off に関係なく行う。

### 3.2 読み手

変更なし。描画 binder・SpringArm・CameraDirector は従来どおり Transform(`ComputeWorldTransform`)を読む。

### 3.3 C# の読み口

- 相互運用 v42: `entityGetWorldTransform(entityId, float* out3, float* out4)` = `ComputeWorldTransform`(親チェーンを合成したワールドの位置・回転)。
- C# `Entity.GetWorldTransform(out Vector3 position, out Quaternion rotation)`。物理で動く Entity では補間値(= 画面に出ている位置)。
- 相互運用 v43: `rigidBodyGetPose(entityId, float* out3, float* out4)` = `WorldPhysicsAttachment::TryGetBodyPose`(solid 剛体の**物理の**姿勢。最新の歩)。
  C# `RigidBodyComponent.TryGetPose(out Vector3 position, out Quaternion rotation)`(`RigidBodyPhysics` の拡張メソッド。未結線は false)。
  他エンジンの「剛体コンポーネントの位置・回転 = 物理、Transform = 表示」の分担をそのまま写した形。キャラクターは従来どおり `CharacterControllerComponent.TryGetState`。
  C++ の `TryGetBodyPose` は C# の実装先かつテストの読み口で、公開の顔は C# 側(コンポーネントの中に物理の取っ手を埋める型は作らない =
  `RigidBodyComponent.h` の「Physics 層の型は Engine に出さない」境界を保つ)。
- サンプルの追従カメラ(RPG `HeroCameraScript.Place` / SpeedSter `FollowCameraScript.Place`)は位置を相手の `GetWorldTransform` から、
  速度は `CharacterState.Velocity`(物理の真実)から取る。位相は PreRender のまま(D6 で Director がこの後に確定する)。
- 規則(`GameplayScriptingModel.md`): 判定・移動の判断は `CharacterControllerComponent.TryGetState` / `RigidBodyComponent.TryGetPose`(固定ステップの結果)。
  Transform は「画面に出ている位置」で最大 1 歩遅れ。

### 3.4 カメラ確定の位相(D6)

`EngineLoop::Tick` の `_clientList.LateUpdate(deltaSeconds)` と、その直後の「視点の不連続を各 viewport が消費する」for 文を、
`_tickScheduler.Tick(TickGroup::PreRender, tickInfo)` の直後・`FlushPendingDestroys` の前へ移した。

- その間で視点を読んでいたのは、ビューポートへのフレーム番号の配布と `camera.spin`(自由カメラ = 編集側 client)で、ゲームの Director の結果には
  依存しない(2026-10-25 に読んだ範囲。Codex も同範囲で問題なしと判定)。
- `ViewportContext` の視点は client の `CameraState` を参照で持つので、確定が後ろへ動いても配布し直しは要らない。
- PreRender で動く EditorRuntime のサブシステム(ピッキング・ギズモ・サムネイル)は編集側の視点を読む。`GameControlOperations` の PreRender tick は operation の完了判定だけ。
- スキンメッシュの LOD 選択は flush の後なので、移動後も確定済みの視点を読む。

## 4. 変更したファイル

| 場所 | 変更 |
|---|---|
| `Engine/Sources/PhysicsIntegration/.../WorldPhysicsAttachment.h/.cpp` | `PoseHistory`・`CaptureStepPoses`・毎フレームの `WriteBackTransforms`・`SnapCharacterTransform`・`DisplayAlpha`・CVar・`BeginPlay` の履歴リセット・結線ごとの `interpolate`・`TryGetBodyPose` |
| `Engine/Sources/Core/Public/ZnCore/Math/Quaternion.h`、`CoreTests/Private/QuaternionTest.cpp` | `Quaternion::Slerp`(短い方の弧・等角速度・近い向きは Nlerp に落とす)とそのテスト |
| `Engine/Sources/Engine/Public/ZnEngine/Components/RigidBodyComponent.h`、`CharacterControllerComponent.h` | `_interpolate`(ZNPROPERTY・既定 true)と `Interpolate()` / `SetInterpolate()` |
| `Engine/Sources/Entry/Private/EngineLoop.cpp` | D6 の位相移動 |
| `Engine/Sources/Scripting/Private/ScriptHost.cpp`、`Managed/ZenManaged/Interop.cs`、`Component.cs`、`Physics.cs` | 相互運用 v42 `entityGetWorldTransform` / `Entity.GetWorldTransform`、v43 `rigidBodyGetPose` / `RigidBodyComponent.TryGetPose` |
| `Samples/RPG/.../HeroCameraScript.cs`、`Samples/SpeedSter/.../FollowCameraScript.cs` | 位置を相手の Transform から |
| `Docs/Design/CharacterPhysics.md` §2、`GameplayScriptingModel.md`、`CameraModel.md` §9-1、`GameVerificationLoop.md` §6.3 | 本書への参照と規則 |
| `Engine/Sources/Editor/ZenEditor.Prefab/Cook/PrefabJsonWriter.cs` | (付随)uint64 の 2^63 以上の値を負の long で書いていた cook 用 JSON の修正(§5.3) |

## 5. 検証

### 5.1 単体テスト

`PhysicsTests/DisplayInterpolationTest.cpp`(`Step` を手動駆動。h = 1/60。1 秒ぶん `Step(h)` で予熱してから数える。prev の正本はプレステップのコールバックで記録した「歩の直前の位置」):

| テスト | 内容 | わざと壊すと |
|---|---|---|
| `TransformMatchesLerpOfLastStep` | 既知の速度 v で `Step(dt)` を回し、`prev`・`curr`・a から式の値を計算し Transform と ±1e-4 で一致。dt = 6 ms(0〜1 歩)と 2.5 h(2〜3 歩) | 履歴更新をループの外へ出す → 2.5 h で落ちる。外挿にする → 落ちる |
| `TransformAdvancesEveryFrame` | 5 m/s・dt = 6 ms で 120 フレーム。毎フレームの移動量が 5 × 0.006 ± 2e-3、0 のフレームが無い。物理の真実は歩のフレームだけ変わる | 書き戻しを歩のフレームだけにする → 落ちる |
| `FixedStepDrivingShowsPreviousPose` | `Step(h)` だけで回すと Transform = 1 つ前の歩(α = 0)、毎 `Step` でちょうど 1 歩進む | 「余り 0 で `curr`」を入れる → 落ちる |
| `InterpolatedWritesDoNotTouchPhysicsState` | `Step(h/2)` × 2 と `Step(h)` × 1: 終点では物理も Transform も一致。分割の途中は物理不変・Transform だけ中間値(α = 0.5) | |
| `NoBackwardMotionAfterZeroRemainder` | 予熱直後(a = 0)の短いフレーム、ヒッチ(`Step(10 h)`)直後の短いフレーム、`Step(h/2)` × 20 のすべてで移動量が +v × dt | 「余り 0 で `curr`」を入れる → 逆走して落ちる |
| `PausedFramesKeepTransform` | a > 0 で `Step(0)` × 10 → Transform 不変・変更マーク無し。続く `Step(h)` でちょうど 1 歩 | |
| `TeleportSnapsTransformImmediately` | `Step` の後に `TeleportCharacter` → 同フレームの Transform が新位置、変更マークあり。次の `Step` でも前の位置から滑らない。`RestoreCharacterState` も | 履歴を捨てない → 落ちる |
| `SleepingBodyIsQuiet` | 静止した剛体の Transform は毎フレーム同じで変更マークも出ない | しきい値(D7)を外す → float の揺れで落ちる |
| `InterpolationOffShowsPhysicsPoseAndKeepsHierarchyScale` | `SetDisplayInterpolation(false)` で Transform = 最新の歩。scale 2 の親の下でもワールド位置 = 物理の位置・scale = 2 | |
| `BeginPlayResetsHistoryToCurrentPose` | a > 0 の状態で `EndPlay` → `BeginPlay`: Transform = 物理の位置。次の短いフレームで戻らない | BeginPlay のリセットを外す → 落ちる |
| `RigidBodyTransformMatchesLerpAndSlerp` | 傾けて落とした箱(落下 → 角で着地 → 倒れる)で、0.4 h / 2.5 h のフレームの Transform の位置と回転が Lerp / Slerp(直前の歩の前後, α)と一致 | 剛体だけ α = 1 にする・回転を Identity にする → 落ちる |
| `PerBodyInterpolateOffShowsLatestStep` | `Interpolate = false` の箱は落下中の 0.4 歩のフレームでも Transform = 物理の姿勢(位置・回転)。隣の `true` の箱は補間されて物理と違う | 結線ごとの α を外す → 落ちる |
| `PerCharacterInterpolateOffShowsLatestStep` | `Interpolate = false` のキャラクターは短いフレームでも Transform = `TryGetCharacterState` の位置 | 同上 |
| `QueryBodyFollowsSolidEachStep` | queryOnly の部品を持つ Dynamic の箱で、Query ボディが毎歩 solid の物理の姿勢に一致 | 歩ごとの追従を消す → 落ちる |
| `ParentMoveRelocalizesStaticCharacter` | 静止したキャラクターの親を 10 m 動かして `Step` → ワールド位置は物理の位置のまま(親に引きずられない) | 書いた値のキャッシュで省略判定する → 落ちる(Codex 実装 2 巡目) |

物理の真実を読む口として `WorldPhysicsAttachment::TryGetBodyPose` / `TryGetQueryBodyPose`(剛体版の `TryGetCharacterState`)を足した。

`ScriptingTests/ScriptCharacterPhysicsTest.ScriptReadsInterpolatedTransformBetweenFixedSteps`(実 CoreCLR。プローブ `SelfTest/DisplayPoseProbeScript.cs`):
`Entity.GetWorldTransform` が物理の 0.6 歩後ろの位置を返し、`TryGetState.Position` は歩の値のまま。C++ の `ComputeWorldTransform` と同じ値。
`ScriptReadsRigidBodyPhysicsPose`(プローブ `SelfTest/RigidBodyPoseProbeScript.cs`): 落下中の箱で `RigidBodyComponent.TryGetPose` = C++ の `TryGetBodyPose`、
`GetWorldTransform` はそれより上(直前の歩の補間)。
`CoreTests/QuaternionTest.SlerpFollowsShortestArcAtConstantAngularSpeed`: 端点・DirectXMath との一致・角度が α に比例・−q でも短い弧・近い向きで退化しない。
既存: `SpringArmTest` / `RenderSceneBinder` / `WorldPhysicsAttachmentTest` / `PlayWorldPhysicsTest` が変わらず通る。

### 5.2 ゲームの状態が変わっていないこと

- 単体の `InterpolatedWritesDoNotTouchPhysicsState`。
- 実機: RPG を同じ操作(`input.inject` + `game.step` N)で `physics.DisplayInterpolation` 1 / 0 の 2 回走らせ、`CharacterControllerComponent.TryGetState` の位置が一致する。
- 「dt を変えて同じ tick を比べる」はしない(tick あたりの物理の歩数が変わる)。`game.hash` の修正前後の比較はしない(§2.2)。
- `ScriptCharacterPhysicsTest.FixedStepVelocityAppliesPerSubStep` と `CharactersAreDeterministicAcrossRuns` が変わらず通る。

### 5.3 実機の計測(#99 の確認方法。2026-10-25 実施)

手順: RPG の `PL_Town` に計測用スクリプト(毎 PreRender に主人公の `CharacterControllerComponent.TryGetState` の位置・`Entity.GetWorldTransform`・カメラの位置をログ)を一時的に付け、
`zen runtime run /Game/Levels/PL_Town.znasset --frames 1500 --exe binaries/win64/profile/Zen-Entry.exe --at "1:r.vsync 0;r.MaxFPS 0"`(自動操縦)。
解析は 20 フレーム窓の物理の移動から速さを推定し、速さ 1〜6 m/s の区間(1240 フレーム)だけを数えた。平均 3.6 ms/フレーム(約 280 FPS)。

| | 補間 On(既定) | 補間 Off(`physics.DisplayInterpolation 0`) |
|---|---|---|
| 物理の位置が変わったフレーム | 21% | 20%(= 60 Hz ÷ 280 FPS) |
| Transform が止まって見えるフレーム | **0.4%**(全部、停止の瞬間) | **79.7%** |
| 1 フレームの移動量 ÷ (速さ × dt) の p5 / p50 / p95 | 0.84 / 1.05 / 1.09 | 0 / 0 / 4.27 |
| 主人公とカメラの差のフレーム間変化 p95 | 0.01 mm | 0.01 mm |

- 比が 1 からずれるフレームは歩く↔走るの切り替え(速さの推定が窓の平均なので遅れる)と停止の瞬間だけ。等速の区間は 1 ± 0.1。
- カメラは同じフレームで追従している(D6)。
- 計測のために直した既存の不整合: 編集側の cook 用 JSON が uint64 の 2^63 以上の値(衝突応答の既定 0xAAAA…)を負の long で書き、
  C++ の `JsonReader::ReadUInt64` が拒んでレベルの cook が失敗していた → `PrefabJsonWriter.ToNode` で符号を戻して書く。
- RPG のスクリプトは `Controller.TryGetState` 等コンポーネント経由の古い呼び方で、今の ZenManaged(静的 `Character.*`)ではビルドできなかった →
  `Samples/RPG/Scripts/Measure/CharacterControllerCompat.cs` に拡張メソッドの橋を置いた(サンプル本体は未変更。RPG は git 未追跡)。

### 5.4 RenderCheck

`.\Verify.ps1 -SkipTests -RenderChecks`。固定 dt の撮影では Transform が 1 歩遅れになる(§2.1)ので、**物理で動く物が写るシナリオ**があれば差分が出る。
差分画像を添えてユーザーの承認を得てから Golden を更新する(しきい値は緩めない)。

## 6. やらないこと・未決

- 外挿、物理の頻度の変更、キャラクターだけ可変 dt(D3 / D9)。
- キネマティック剛体(スクリプトが Transform を書くもの)の補間: スクリプトはフレーム dt で動かすので階段にならない。対象外。
- スクリプトが物理の Entity の Transform を判定に使うと最大 1 歩遅れた値になる(UE / Unity と同じ性質)。判定は `TryGetState`。
- 時間グループの凍結(`GameTime.md` 段階 4)との組み合わせは、凍結の実装時に「凍結開始で履歴を捨てる」を足す。
- 剛体ごとの `Interpolate` を Play 中に C# やコンソールから動的に切り替える経路(結線の bool を直接更新する関数)は未実装。
  用途が出たら `WorldPhysicsAttachment::SetBodyInterpolation(EntityHandle, bool)` の形で足す(結線を作り直さない = 速度は保たれる)。
- **要確認**: Jolt のアクティブ判定(`IsBodyActive`)が「この歩で動いた」と一致するか(スリープ直前の微小移動はしきい値以下のはず)。

## 7. レビューの記録

Codex 設計 1 巡目(6 件。すべて採用): カメラ・SpringArm の出力を介して補間値がハッシュへ入る(→ §2.2 の契約)/ scale の扱い / Step の次の Pause で巻き戻る(→ α に特例なし)/
Teleport の即時反映 / dt を変えた同じ tick の比較は無意味 / テスト条件(予熱・式の直接比較・複数歩)。
Codex 設計 2 巡目(3 件。すべて採用): 「余り 0 → α = 1」特例は短いフレームで逆走する(撤回)/ `playtest.run` は固定歩駆動ではない / 分割 Step の終点は一致する。
Codex 実装 1 巡目(別層の実装に対して 4 件。すべて採用し、作り直し後の実装にも反映): 回転の同値判定が float で退化(→ 成分差で比較)/ 結線直後の公開 /
同一 World の再 Play で履歴が残る(→ BeginPlay でリセット)/ dirty の重複(別層の廃止で消滅)。
設計変更(2026-10-25): 別層(`WorldDisplayTransforms`)を撤回し UE / Unity 型へ(D2)。記録は `Saved/CodexReview/physics-display-interp-*/`。
追補(2026-10-25・ユーザーのレビュー): 回転を Slerp に(D3)/ 剛体・キャラクターごとの `Interpolate`(D8)/ C# から剛体の物理姿勢を読む `TryGetPose`(§3.3)。
いずれも「Unity / Godot に最初からある単位・読み口は最初から入れる」という判断。
