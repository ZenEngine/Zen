# 衝突チャネル(Collision Channels)

状態: **実装済(2026-09-27)・実機目視未**。プロジェクト設定(bit 定義 + プリセット)/ コンポーネントの設定 / Jolt の対フィルタ /
クエリごとのマスク / 詳細パネル / cook・PIE の届け方 / テスト(PhysicsTests `CollisionChannelTest` 7 本・editor 5 本)。

## 0. 何か(UE と同じ形)

- **チャネル** = 32 本(bit 0..31)。番号の意味(名前・既定応答)はプロジェクト設定 `Config/Collision.toml`。0..7 はエンジン既定
  (WorldStatic / WorldDynamic / Pawn / Visibility / Camera / PhysicsBody / Vehicle / Destructible)、8 以降がゲーム固有。
- **ボディ** = 「自分の種別 = 1 チャネル(Object Type)」+「32 チャネルそれぞれへの応答(Ignore / Overlap / Block)」。
- **2 体の関係** = 双方の応答の**弱い方**(Ignore < Overlap < Block)。両方 Block = 押し返す / どちらかが Ignore = 対を作らない /
  それ以外 = 触れるが押し返さない(Overlap。接触は検出される = 将来の接触イベントの入口)。
- **プリセット** = 名前 → 種別 + 応答表。コンポーネントは名前で参照する(`Collision Preset`。空 = カスタム)。UE の既定プロファイル
  (NoCollision / BlockAll / OverlapAll / BlockAllDynamic / OverlapAllDynamic / IgnoreOnlyPawn / OverlapOnlyPawn / Pawn / Spectator /
  CharacterMesh / PhysicsActor / Destructible / InvisibleWall / InvisibleWallDynamic / Trigger / Ragdoll / Vehicle / UI)を同名で用意。
- **クエリ** = レイ/スイープごとにフィルタ: `traceChannel`(ByChannel。相手の応答が Block のボディだけ)/ `objectTypeMask`
  (ByObjectType。種別ビット)。両方指定は AND。既定は全ボディ(従来どおり)。

## 1. データの通り道

| 層 | 実体 |
|---|---|
| 設定(編集) | `ZenEditor.ScriptData/CollisionProjectSettings.cs`(`[SettingsFile(PerProject, FileName="Collision")]`・`[SettingsUsage(Game)]`・Project Settings の「ゲーム」の見出しに「Collision」ページ。EditorSettings.md)。`Channels`(Name/Bit/DefaultResponse)+ `Presets`(Name/ObjectType/DefaultResponse/Responses[])。応答表の詰め方 `PackResponses` = 2bit × 32(C++ と同じ)。 |
| TOML | オブジェクトのリストはテーブル配列(`[[CollisionProjectSettings.Channels]]`)で書き、要素は既定インスタンスとの差分だけ(`TomlConfig`。今回 `TomlTableArray` の読み書きを追加)。 |
| 読み口 | `IGameSettingsSource.CollisionChannels / CollisionPresets`(`GameSettingsSource` が Game.toml と Collision.toml の両方を読み、どちらの保存でも `Changed`)。wire 形は `ZenEditor.Primitives/CollisionInfo.cs`(Core と Ipc の両方が使う)。 |
| PIE | `GameSettingsMsg` → `SceneGameSettingsMsg` Field 5/6(`SceneCollisionChannelEntry` / `SceneCollisionPresetEntry` の span)。スナップショットごとに全状態。ランタイム `SceneSyncSubsystem` がエディタ World の `WorldGameSettings` へ書き、Play 開始時に game world へ写る(CopyFrom)。 |
| cook | `ProjectSettingsCook.Build(game, collision)` → `ProjectSettingsProduct` Field 3/4(`ProjectSettingsCollisionChannel` / `ProjectSettingsCollisionPreset`)。`zen cook --runtime`(CookHandler)が Collision.toml も読む。スタンドアロンは `ResProjectSettings` → `EngineLoop` が `WorldGameSettings` へ。 |
| ランタイム設定 | `WorldGameSettings::collisionChannels / collisionPresets`(`CollisionChannelDefinition` / `CollisionPresetDefinition`)+ `FindCollisionPreset(name)`。 |
| コンポーネント | `ColliderComponent`(基底。Box/Sphere/Capsule/Mesh 共通)/ `CharacterControllerComponent`(既定プリセット "Pawn"・チャネル 2)/ `TerrainComponent` に同じ 3 プロパティ: `_collisionPreset`(String)/ `_objectChannel`(u8)/ `_collisionResponses`(u64 = 32 × 2bit・既定 全 Block)。 |
| 解決 | `PhysicsIntegration/Private/CollisionProfileResolve.h` `ResolveCollisionProfile(world, preset, channel, responses)`: 名前が空でなく World の設定にあればプリセット、無ければ生値。結線層(`WorldPhysicsAttachment`)の唯一の解決点。 |
| ボディ | `PhysicsBodyDesc::profile`(`PhysicsCollisionProfile { objectChannel, responses }`)。同じボディに入る collider 群(複合形状)は**最初の部品**のプロファイル(solid と query ボディで別々)。地形セクタ・焼き込み配置は地形コンポーネントの値 / 既定。キャラクターは `PhysicsCharacterDesc::profile`。 |
| Jolt | `ObjectLayer`(16bit)= 運動クラス(上位 2bit: NonMoving / Moving / Query。従来の 3 層規則そのまま)+ **プロファイル slot**(下位 14bit。`CollisionProfileTable` が同値のプロファイルを 1 slot に付番。16384 種)。`ObjectLayerPairFilter` = クラス規則 AND 関係 ≠ Ignore。`ContactListener`(`OnContactAdded/Persisted`)が関係 = Overlap の接触を `mIsSensor = true` にする(触れるが押し返さない)。BroadPhase はクラス 1:1(粗い側は保守的)。 |
| クエリ | `PhysicsWorld::CastRay(..., PhysicsQueryChannelFilter, hit)`(`BodyFilter` で slot → プロファイル判定)/ `PhysicsQueryDesc::channels`(条件付きレイ / 箱スイープ。`WorldPhysicsAttachment::QueryFilter::channels` から。Collision.md §3-8)/ ヒットに `objectChannel`。`SetBodyCollisionProfile`(差し替え = 起こしてから)。 |
| キャラクター | `CharacterVirtual::ExtendedUpdate` の `ObjectLayerFilter` を `ProfileObjectLayerFilter`(クラス規則 AND 関係 = Block)へ。Overlap/Ignore の相手は床にも壁にもならない。 |
| 詳細パネル | `ZenEditor.App/Details/CollisionDetails.cs`(ClassId = ColliderComponent / CharacterControllerComponent / TerrainComponent)。生の 3 プロパティを隠し、Collision Preset(Custom + プリセット)/ Object Type(チャネル名)/ チャネルごとの応答(Ignore/Overlap/Block)。プリセット選択時は下 2 つを読み取り専用にし、生値もプリセットの値へ揃える(設定が届かない環境でも同じ当たり)。 |
| C# | `NativeComponents.g.cs` に `ObjectChannel` / `CollisionResponses` が生える(`generate-components.ps1`)。**`CollisionPreset`(String)は生成対象外**(コンポーネント生成器は unmanaged 型のみ。プリセットはエディタ側の概念として扱う)。 |
| C# クエリ | `ZenManaged/Physics.cs`(interop **v32**): `Physics.CastRay`(シミュレーションのボディ = `PhysicsWorld::CastRay`。ヒットの Entity は `WorldPhysicsAttachment::FindEntityByBody`)/ `Physics.CastRayOnSurfaces`(面の意味論 + 表示レイヤ)/ `Physics.CastBox`(表示レイヤ)= `WorldPhysicsAttachment::CastRay / CastBox`。`QueryLayers` Visible/Hidden。2026-10-28 に QueryCastRay / QueryCastBox から改名。引数 `traceChannel`(`CollisionChannel`。ByChannel)+ `objectTypes`(`CollisionObjectTypes`。ByObjectType)。`PhysicsHit { Position, Normal, Fraction, Distance, Entity, ObjectChannel(CollisionChannel) }`。型 `enum CollisionChannel`(WorldStatic..Destructible / Any。プロジェクトのチャネルは `(CollisionChannel)8` 以降)・`[Flags] enum CollisionObjectTypes`・`channel.ToObjectType()`。往復テスト = `ScriptingTests/ScriptPhysicsQueryTest`(C# `PhysicsQueryProbeScript` が 8 条件のビットを返す)。 |

## 2. 決定事項

| # | 決定 | 却下 |
|---|---|---|
| C1 | 関係 = 双方の応答の弱い方(UE と同じ) | 片側の応答だけ見る(非対称になる) |
| C2 | Overlap は「対は作るが接触単位で sensor」(Jolt `ContactSettings::mIsSensor`) | Overlap を Ignore に丸める(トリガーが作れない) |
| C3 | プロファイルは Jolt の `ObjectLayer` にパック(クラス 2bit + slot 14bit) | 全対を `ContactListener::OnContactValidate` で判定(ブロードフェーズを通ってから捨てる = 高価。Jolt も非推奨) |
| C4 | コンポーネントはプリセット**名**を保存し、結線時に解く(UE と同じ。設定を直せば全配置に効く)。生値も持ち、名前が解けなければ生値 | 値だけ保存(プリセット変更が配置に効かない) |
| C5 | クエリ API の既定は「全ボディ」(既存の床スナップ/テストの挙動不変) | 既定を Visibility チャネルにする |
| C6 | 32 チャネル・エンジン既定 8 本は番号固定 | 可変長(応答表 u64 のレイアウトが決まらない) |
| C7 | ボディ 1 = プロファイル 1(複合形状は最初の部品) | 部品(サブシェイプ)ごと(Collision.md D12 と同じ理由で別ボディへ) |

## 3. 罠

- **スリープ中のボディにプロファイルを差し替えても対は再評価されない**(`SetBodyCollisionProfile` は非 Static なら起こす)。
- `ObjectLayerFilter` は Jolt の `DefaultObjectLayerFilter` を経由しないと BroadPhase 側のフィルタ(`GetDefaultBroadPhaseLayerFilter`)にはクラス 0 の layer を渡す必要がある(slot は無関係)。
- TOML のオブジェクト配列は `TomlTableArray`。`TomlArray` に `TomlTable` を入れると Tomlyn の往復で読めない(既定のまま = 変更が消えたように見える)。
- `uint64_t` の ZNPROPERTY はエディタ側で `long` のビットパターン(`ZnTypeRef.Int`)。全 Block = 0xAAAA... は負数として見えるが正常。
- 結線済みのボディはプロジェクト設定の変更に追従しない(次の結線から)。
- **#54(PIE でプリセット名が解けない)の根本原因 = エディタ→ランタイムの部品の値の写し(旧 `EntityAssembly.cpp` `ApplyTaggedValue`)が
  String 欄を黙って捨てていた**(2026-10-27 に修正)。cooked レベルは `LoadTagged` が String を読むのでスタンドアロンだけ動いていた。
  以後、結線時にプリセット名が起動構成に無ければ `[physics] … プリセット '…' が World の起動構成に無い` を Info で残す。
  SpeedSter の `CollisionResponseWorkaround`(#53/#54 の回避)は不要になった。
  再発防止(2026-10-27): cooked('ZPFB' v5)・PIE・World の複製の値は ZTFS v2 の 1 形式で、読み口は `ReadComponentValues` 1 つ
  (EntityCreationAndValues.md)= 「片方だけ String を捨てる」は起きない。全 kind の往復は
  `ComponentValuesTest.EveryReflectedKindRoundTripsThroughTheCookedReader`。

## 4. 後回し

- ~~接触/トリガーイベント(Overlap の検出をゲームプレイへ届ける口)~~ → 重なりは `OverlapEvents.md` §9(2026-10-26。接触の通知ではなく受け手の問い合わせで作る。
  クエリ専用の形が受け手 / 相手なら Block も検出 = Overlap として読む)。押し返す接触の Hit は未。
- `Collision Enabled`(NoCollision / QueryOnly / PhysicsOnly / QueryAndPhysics)の 4 値。今は `queryOnly` の 2 値(Collision.md D12)。
- 複数選択の詳細パネル編集・チャネル名の変更に伴う保存済みカスタム応答表の付け替え。
- C# からのプリセット名の読み書き(生成器の String 対応)。
