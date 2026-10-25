# SpringArm(スプリングアーム / カメラブーム)

状態: **実装済(2026-09-27)・実機目視未**。UE の SpringArmComponent と同形。`Camera` モジュール(`Engine/Sources/Camera` =
CameraModel.md §12-1 で "ZnCamera" と呼んでいた置き場)の最初の住人。PhysicsTests `SpringArmTest` 5 本。
2026-10-12: 駆動の走査を全 Entity 走査から World の型索引(`World::ComponentsOf<SpringArmComponent>()`。WorldTypeIndex.md §6)へ置き換え。

## 0. 何か

三人称カメラの「ブーム」。アームの根元(この Entity のワールド姿勢 + TargetOffset)から後方へ TargetArmLength 伸ばした先端に、
**直接の子 Entity 群**(通常はカメラ 1 個)を置く。遮蔽物があれば球スイープで手前へ引き寄せ、位置/向きのラグで滑らかに追従する。

| プロパティ | 既定 | 意味(UE 対応) |
|---|---|---|
| Target Arm Length | 3.0 m | ブームの長さ(TargetArmLength 300cm) |
| Socket Offset | 0 | 先端へ足すアーム空間オフセット(肩越し = X) |
| Target Offset | 0 | 根元へ足すワールド空間オフセット |
| Do Collision Test / Probe Size / Probe Channel | true / 0.12 m / 4(Camera) | 球スイープ(相手の応答が Block のボディだけ。CollisionChannels.md) |
| Enable Camera Lag / Camera Lag Speed / Camera Lag Max Distance | false / 10 / 0 | 根元の位置を指数減衰で遅らせる。0 = 無制限 |
| Enable Camera Rotation Lag / Camera Rotation Lag Speed | false / 10 | アームの向きを遅らせる |
| Inherit Pitch / Yaw / Roll | true | false の軸は親のワールド回転を継がず、この Entity のローカル回転だけ |

UE の `bUsePawnControlRotation` は無い(コントローラ回転という概念が無い)。向きは **この Entity の回転**で、C# のルック入力は
アーム Entity(または親)の回転へ書く。

## 1. 実体

| 層 | 実体 |
|---|---|
| コンポーネント | `ZnCamera/SpringArmComponent.h`(ZNCLASS・純データ。`RequireComponent = TransformComponent`・追加メニュー "Camera/Spring Arm")。 |
| 駆動 | `ZnCamera/WorldSpringArmAttachment.h`(WorldSubsystem + WorldObserver)。**Update 位相 priority 200** = ゲームロジック(0)・物理の書き戻し(100)の後、カメラ Director(PreRender)の前。編集中の World でも動く。ラグの時間はワールド時間(`WorldDeltaSeconds`)。走査は World の型索引 `World::ComponentsOf<SpringArmComponent>()`(WorldTypeIndex.md。追加順・Entity 数に依存しない。Range は Update の中で使い切る)。同じ Entity に SpringArm が 2 個あっても処理するのは最初の個体(`FindComponentByType` と同じ個体)だけ = ラグ状態は Entity 単位。 |
| 書き先 | 直接の子 Entity の **local transform**(`ToLocalTransform(アームの world, 先端の world)`。スケールは子のまま)。変化が無ければ書かない(MarkChanged を撒かない)。物理で動く Entity にアームが付いていれば、根元の Transform は固定ステップの間を補間した値(PhysicsDisplayInterpolation.md)なので先端も滑らかに動く。 |
| probe | `PhysicsWorld::CastSphere`(新設。Jolt CastShape + SphereShape。レイと同じチャネルフィルタ)。同じ World の `WorldPhysicsAttachment` が無ければ probe なし。 |
| 登録 | `EngineLoop::RegisterWorldSubsystems`(physics/query の後)。`Entry` と `PhysicsTests` が `CameraProject` に依存。 |
| C# | `NativeComponents.g.cs` に `SpringArmComponent`(float/bool/Vector3/byte の全プロパティ)。 |

## 2. 決定事項

| # | 決定 | 却下 |
|---|---|---|
| S1 | アームは **Entity 階層**で表す(この Entity = アーム、子 = カメラ)。UE の「コンポーネント階層のソケット」は Zen に無い(コンポーネントはフラット) | カメラ Entity 側に SpringArm を置いて自分の親を根元にする(向きの供給元が曖昧) |
| S2 | 新モジュール `Camera`(Engine 公開依存 + PhysicsIntegration 非公開依存) | PhysicsIntegration に置く(物理の層にカメラの振る舞いが混ざる)/ Engine に置く(Engine は Physics を知らない) |
| S3 | probe は球スイープ(UE と同じ) | レイ(細いと縁で抜ける) |
| S4 | ラグ状態は駆動側が Entity ごとに持つ(コンポーネントは純データ)。Entity 破棄/コンポーネント除去で捨てる。後始末は WorldObserver(`OnEntityDestroyed` / `OnComponentRemoving`)だけ: コンポーネントが World から出る経路は `Entity::DestroyComponentImmediate` と `World::DestroyEntityImmediate` の 2 点で、どちらも無条件に観測者へ配る(WorldTypeIndex.md §3.2)ので、Update 側で状態を走査して消すスイープ(seen マーク)は持たない | コンポーネントに mutable 状態 / 毎フレームの seen スイープ(観測者と二重で、Entity 数の走査を残す) |

## 3. 罠

- 新モジュールの `<Module>.generated.cpp` は HeaderTool のプリビルドで生えるが、**vcxproj のファイル一覧は Sharpmake 時点の glob** =
  初回は生成後に Sharpmake を再実行しないとリンクで `StaticTypeInfo` 未解決になる。
- `WorldSubsystem` は `_world` を持つ(protected)。派生で同名メンバを足すと影になる。`GetWorld()` を使う。
- 親の回転を継がない軸(Inherit* = false)はオイラー分解(`ToEulerZXYEx`)で混ぜる。ジンバル付近では飛び得る(UE も同じ性質)。

## 4. 後回し

- Camera Modifier / 遷移(CameraModel.md §12-1 以降)。
- 実機目視(Sponza の三人称: 壁際でカメラが寄ること・ラグの滑らかさ)。
