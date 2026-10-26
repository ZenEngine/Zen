# キャラクター物理(CharacterVirtual の公開の仕方)

2026-10-09。状態: **段階 1 を実装**(§4)。段階 2〜4 は計画。
相談 = Codex `Saved/CodexReview/physics-character-api/`(1 巡目。提案に賛成 + 契約の不足の指摘 5 件。全部採用)。
関係する設計書: `Collision.md` / `CollisionChannels.md`(衝突の相手選び)、`GameplayScriptingModel.md`(C# の位相)、`AnimationModel.md` §2-7(C# が速度を駆動)。

## 1. 方針(決定)

| 事項 | 決定 |
|---|---|
| 層の分担 | **エンジン(C++)は衝突を解く層(ソルバ)だけ**。移動モード・重力の積分・接地とジャンプ・入力の解釈・アニメーション連携は**ゲーム層(C#)** |
| 統合の層(`WorldPhysicsAttachment`) | **移動のロジックを持たない**。C# が固定ステップごとに決めた速度(3 成分)で 1 ステップ解くだけ |
| ネットワーク予測 | **当面しない**(2026-10-09 ユーザー決定 = 案 a)。決定性(同じ入力 → 同じ結果)だけを守り、更新の順・固定ステップの対応・キャラクターの状態の保存と復元の口を用意する。物理の世界ごとの巻き戻しはしない |
| Jolt の機能 | 必要なものを落とさずに公開する(上方向・回転・形の差し替え・吸着と階段の設定・内側の剛体・接触)。ただし生ポインタ・所有・コールバックをそのまま C# 境界へ出さない(安定した id と値のコピーで渡す) |

以前の形(2026-10-08 まで)は、統合の層が「水平 = 希望速度・接地で垂直 0 + ジャンプ・空中は重力の Y を積分」を決め打ちし、
C# は水平の速度とジャンプしか渡せなかった。ソルバだけを公開する方針と矛盾し、バネ・レール・ループ・壁走りを表せなかった。

## 2. 固定ステップの契約

- 1 固定ステップ = ①C# の `FixedStep` 位相(`[Update(UpdatePhase.FixedStep)]` のスクリプト → 標準の歩行 `CharacterWalking.Step`)
  → ②剛体の `PhysicsWorld::Step` → ③キャラクターの解き(`UpdateCharacters`)。①は `WorldPhysicsAttachment::SetPreStepCallback` の結線で、
  物理のステップと**必ず 1:1**(C# 側の独立したアキュムレータは止める = `SetFixedStepExternallyDriven(true)`)。
- Entity の Transform には**直前 2 歩の補間**を毎フレーム書く(最大 1 歩遅れ = 画面に出ている位置。PhysicsDisplayInterpolation.md)。
  `TryGetState` は固定ステップの結果のまま(物理の真実。判定・移動の判断はこちら)。キャラクターごとに切るなら
  `CharacterControllerComponent` の `Interpolate = false`(Transform = 最新の歩)。
- C# が読むキャラクターの状態(`CharacterControllerComponent.TryGetState`)は**前の固定ステップの結果**(③の後)。1 フレームに複数の固定ステップが進むときも、
  ステップごとに最新の状態を読める(Entity の Transform はフレーム末に直前 2 歩の補間で書かれ最大 1 歩遅れるので、Transform を移動の判断に使わない)。
- 速度は次に設定するまで保たれる。**重力はエンジンが掛けない**(掛けるのはゲーム。標準の歩行はワールドの重力を使う)。
  `ExtendedUpdate` に渡す重力は「乗っている物体を押す力」だけに使われ、速度の積分とは別物(Jolt の定義)。
- 更新の順は Entity の順(`_characters` は `std::map`)= 同じ入力から同じ結果(試験 `CharactersAreDeterministicAcrossRuns`)。
- 固定ステップの駆動元(`SetFixedStepExternallyDriven`)は managed 側の静的な状態でプロセス内のホストが共有する。試験は終わりに戻すこと。

## 3. 状態の保存と復元

- `PhysicsCharacter::SaveState` / `RestoreState`(Jolt の `CharacterVirtual::SaveState`。`PhysicsSystem::SaveState` には含まれない)。
  `WorldPhysicsAttachment::SaveCharacterState` / `RestoreCharacterState`。
- 範囲 = そのキャラクターだけ(位置・速度・接地と接触の状態)。**物理の世界(足場・押した剛体)は含まない**。
  ゲームの移動モードの状態(C# 側)は C# が別に保存する。
- 壊れた・余りのある保存は受け入れない(同じ設定の一時のキャラクターへ先に読んで確かめる)。

## 4. 段階

| 段 | 内容 | 状態 |
|---|---|---|
| 1 | 速度(3 成分)と状態の契約・更新の順・保存と復元・標準の歩行を C# へ | **済(2026-10-09)** |
| 2 | 任意の上方向と形の変更: 上方向・回転・支えの判定の領域(Jolt の契約ではローカル空間 = 無条件に回さない)・吸着と階段の向き・変更後の接触の更新・テレポート時の接触・変更の失敗の戻り値 | 未 |
| 3 | 外との接触: 内側の剛体(所有・レイヤ・Entity の対応 = `FindEntityByBody` がキャラクターを引く・自分の除外)・センサーの入る / 出るの通知(**済** = OverlapEvents.md §9: 受け手の側からカプセルを当てる `PhysicsCharacter::OverlapsBodyPart`)・キャラクター同士・イベントの寿命。「外からキャラクターを検出する」と「キャラクターが周りのセンサーを検出する」は別に検証。高速で薄いセンサーを抜けない(終点の重なりだけで足りるか)。予測接触と実接触を区別し、C# へは安定 id と値のコピー | 未 |
| 4 | 高速の検証: 最高速で斜面の切れ目・薄い壁・回転する足場、最大ヒット数の超過・反復の上限を観測できるようにする | 未 |

### 段階 1 の中身(実装)

- `PhysicsCharacter`: `GetGroundVelocity`、`SaveState` / `RestoreState` を追加。
- `WorldPhysicsAttachment`: `SetCharacterMoveVelocity` / `RequestCharacterJump` を削除。`SetCharacterVelocity`(3 成分・保持)、
  `TryGetCharacterState`(位置・実効速度・接地の状態と法線・足場の速度)、`TeleportCharacter`(Transform もその場で)、保存と復元。
- 相互運用 v40: `characterSetVelocity` / `characterGetState` / `characterTeleport` / `physicsGetGravity`(`characterSetMoveVelocity` / `characterJump` は削除)。
- C# は `CharacterControllerComponent` のメソッド(生成ラッパーの partial。#102 で静的クラス `Character` から移した):
  `SetVelocity`(直接の操作。標準の歩行から外れる)、`TryGetState` / `GroundState` / `IsGrounded`、
  `Teleport(position, velocity)` / `Teleport(position)`(位置と速度を必ず一緒に決める。速度を渡さなければ止める)。
  重力は `Physics.Gravity`。操作が効かない(外れた・物理に結線されていない)ときは `InvalidOperationException`(黙って何もしない経路を作らない)。
  Teleport は位置をその場で変える(直後の `TryGetState` は新しい位置)が、速度と接地は次の固定ステップまで前の結果のまま(#67)。
  外れた個体のラッパー(serial 付き)は、同じ Entity に付け直した別の個体を操作しない(`IsValid` を先に確かめて例外)。
  **標準の歩行**(`SetMoveVelocity` / `Jump`)は以前のエンジン内の式をそのまま C# へ移したもの: 水平の希望速度・接地なら 0 か要求したジャンプの初速・
  空中は前の速度 + 重力 × dt。`SetMoveVelocity` / `Jump` を使ったキャラクターだけに固定ステップごとに掛かる(順は entity id の昇順)。
  play の切り替えで記録を捨てる。
- **挙動の変化**: スクリプトが速度を与えないキャラクターは動かない(重力で落ちない)。以前は統合の層が重力を掛けていた。

### 試験

- `WorldPhysicsAttachmentTest`: `CharacterUsesGivenVelocityAsIs`(接地中の上向きの速度が消されない・重力が足されない)/
  `CharacterSaveRestoreReplaysIdentically`(壁にぶつかりながら跳ぶ 1 秒をビット一致で再実行・壊れた / 余りのある保存を拒否)/
  `CharactersAreDeterministicAcrossRuns`(2 体の押し合いを別の World で 2 回 = ビット一致)/ `CharacterTeleportMovesImmediately`。
  既存の歩行の試験は、標準の歩行と同じ式をテストの中で固定ステップの前に回す形へ。
- `ScriptCharacterPhysicsTest.FixedStepVelocityAppliesPerSubStep`(実 CoreCLR): 1 回の Step で 0 / 1 / 複数の固定ステップが進む計画で、
  C# の固定ステップの回数 = 物理のステップの回数、ステップごとに違う速度(k m/s)が順に効く(移動量 = Σk × dt)、上向きの速度が消されない。
- `ScriptCharacterPhysicsTest.TeleportSetsPositionAndVelocity`(実 CoreCLR): 標準の歩行(希望速度 + ジャンプの予約)の最中に
  `Teleport(position, velocity)` すると、位置と速度が両方効き、標準の歩行から外れる(希望速度・ジャンプが残らない)。速度を渡さない
  `Teleport(position)` が止める(前の速度が残らない)。
- 変異で確認: 統合の層で Y を捨てる → 3 件が落ちる。C# の標準の歩行の呼び出しを外す → スクリプト側 2 件が落ちる。

## 5. 未決

| # | 事項 | 進め方 |
|---|---|---|
| 1 | ゲームの移動モードを状態機械(`Zen.StateMachine`)で書く標準の部品 | サンプルの三人称の操作を状態機械で書き直して確かめる |
| 2 | 動く足場に乗る(足場の速度をどう足すか) | 段階 1 で足場の速度は読めるようにした。足すのはゲーム層。標準の歩行で足すかは試験の足場を作って決める |
| 3 | スクリプトの無いキャラクターの扱い(動かない) | エディタで置いただけのキャラクターが落ちない。困るなら「標準の歩行を既定で掛ける」設定をゲーム層に用意する(エンジン層には戻さない) |
