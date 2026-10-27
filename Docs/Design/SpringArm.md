# SpringArm(スプリングアーム / カメラブーム)

状態: **C# の同梱スクリプト `ZenManaged.SpringArm` として実装済(2026-10-26)**。ScriptingTests `ScriptSpringArmTest` 4 本。
履歴: 2026-09-27 に C++(`Camera` モジュールの `SpringArmComponent` + `WorldSpringArmAttachment`)で実装 → 2026-10-12 型索引走査 →
2026-10-26 結線層へ移行 → 同日、**C++ 実装と `Camera` モジュールを削除して C# へ移した**(下の §2 S0)。

## 0. 何か

三人称カメラの「ブーム」。根元(`Pivot`。無効なら親 Entity)のワールド姿勢 + `TargetOffset` から後方(根元の +Z)へ `TargetArmLength`
伸ばした先端 + `SocketOffset`(アーム空間)に、**このスクリプトを付けたカメラの Entity** を置く。遮蔽物があれば球スイープで手前へ
引き寄せ、位置/向きのラグで滑らかに追従する。

| プロパティ | 既定 | 意味(UE 対応) |
|---|---|---|
| Pivot | 無効(= 親) | アームの根元(追う相手)。UE の「SpringArm が付いた Actor」に相当 |
| Target Arm Length | 3.0 m | ブームの長さ(TargetArmLength 300cm) |
| Socket Offset | 0 | 先端へ足すアーム空間オフセット(肩越し = X) |
| Target Offset | 0 | 根元へ足すワールド空間オフセット |
| Do Collision Test / Probe Size / Probe Channel | true / 0.12 m / 4(Camera) | 球スイープ(相手の応答が Block のボディだけ。CollisionChannels.md) |
| Enable Camera Lag / Camera Lag Speed / Camera Lag Max Distance | false / 10 / 0 | 根元の位置を指数減衰で遅らせる。0 = 無制限 |
| Enable Camera Rotation Lag / Camera Rotation Lag Speed | false / 10 | アームの向きを遅らせる |
| Inherit Pitch / Yaw / Roll | true | false の軸は根元のワールド回転を継がず、根元の**ローカル**回転のその軸を使う |

UE の `bUsePawnControlRotation` は無い(コントローラ回転という概念が無い)。向きは**根元の回転**で、C# のルック入力は根元(または
その親)の回転へ書く。

## 1. 実体

| 層 | 実体 |
|---|---|
| スクリプト | `Engine/Sources/Managed/ZenManaged/Camera/SpringArm.cs`(`[Component]`・追加メニュー "Camera/Spring Arm")。**カメラの Entity に付ける**(UE と逆: UE はアームを Pawn に付けてカメラを子にする。Zen はコンポーネントがフラットなので「置かれる側」に付けるのが素直) |
| 位相 | `[Update(UpdatePhase.PreRender)]` = C# の PreRender 位相。CameraDirector の `Advance`(視点の確定)は PreRender tick の**後**(EngineLoop)なので同じフレームの描画に乗る |
| 書き先 | この Entity の local transform。親がいれば親のワールド姿勢で局所化(スケールは直接の親の分だけ割り戻す)。変化が無ければ書かない |
| probe | `Physics.CastSphere`(interop v45 で追加。`PhysicsWorld::CastSphere` = Jolt CastShape + SphereShape。レイと同じチャネルフィルタ)。物理が無い World では probe なし |
| 親 | `Entity.Parent`(interop v45 で追加) |
| ラグ状態 | スクリプトのフィールド(`_laggedOrigin` / `_laggedRotation`)。`ResetLag()` で次の評価にスナップ |

## 2. 決定事項

| # | 決定 | 却下 |
|---|---|---|
| S0 | **C# の同梱スクリプト**にする(2026-10-26)。カメラリグはゲーム寄りの機能で、C++ だとモジュール + World の attachment + 結線層 + C# ラッパの再生成が付いて重い。C++ で要った基盤は `CastSphere` と親 Entity の 2 つだけで、どちらも interop に出した | C++ の `Camera` モジュール(削除)。失ったのは編集中(play 外)のビューポートでアームの先を見ながら置くこと = スクリプトの編集モード実行という基盤の話として別に扱う |
| S1 | 根元は `Pivot` の参照、無ければ親。カメラを根元の子に置けば UE と同じ階層になる | 子を列挙して先端へ置く(C# に子の列挙が無く、置かれる側に付ける方が素直) |
| S2 | probe は球スイープ(UE と同じ) | レイ(細いと縁で抜ける) |
| S3 | オイラー ZXY 分解は C++ の `Quaternion::ToEulerZXYEx / FromEulerZXYEx` と同じ式を C# に持つ(`SpringArm.ToEulerZXY / FromEulerZXY`) | System.Numerics の別の分解(軸の規約が合わない) |

## 3. 罠

- 親の回転を継がない軸(Inherit* = false)はオイラー分解で混ぜる。ジンバル付近では飛び得る(UE も同じ性質)。
- 球スイープの `Fraction` は球の**中心**が止まる位置(表面から ProbeSize ぶん手前)。
- `TickContext.DeltaSeconds` は PreRender のフレーム時間。ラグの時間は C++ 版のワールド時間(デバッグ Pause で 0)と違い、Pause の扱いは
  スクリプトの位相の仕様に従う。

## 4. 後回し

- Camera Modifier / 遷移(CameraModel.md §12-1 以降)。
- 実機目視(三人称: 壁際でカメラが寄ること・ラグの滑らかさ)。
- 編集中(play 外)のプレビュー(スクリプトの編集モード実行)。
