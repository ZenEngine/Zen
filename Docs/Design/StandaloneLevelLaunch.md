# スタンドアロンのレベル起動(`Zen-Entry --project=<dir> --level=<identity>`)

2026-09-05。旧 `--devsky`(既定パラメータの空/雲を Feature へ直セットする開発モード)を廃止し、
エディタと同じ identity でレベルを起動する経路に置き換えた。UE の「パッケージパスを渡すと、エディタでは
非 cook、パッケージ済みでは cooked が読まれる」と同じ発想: **識別子は同じで、実体は環境で差し替わる**。

## 使い方

```
Zen-Entry.exe --project=E:\Zen\Samples\Sandbox --level=/Game/Sponza/PL_Sponza [--exec="..." --screenshot-frame=N ...]
```

- `--level` は仮想パス(`/Game/...`。先頭の `/Game` と `.znasset` は省略可)か、エディタ/cooked ファイル名と同じ
  Guid 文字列(`9016228b-5dfb-49d9-87b5-7495febbd969`)。
- レベルは **cooked が必要**(ランタイムは cook しない)。`zen cook <virtualPath> --project <.znproj> --runtime --closure`
  で `<Project>/Intermediate/Cooked/<guid>.znasset` へ焼く。エディタの cook-on-resolve と同じ配置なので、
  エディタで一度開いたレベルの参照アセット(mesh/material/texture の cooked)はそのまま使える。
- スクリーンショットは `<Project>/Saved/ScreenShots/`(`--project` 指定時は Saved がプロジェクト側)。

## 経路

| 段 | 場所 | 内容 |
|---|---|---|
| identity | `Entry/Private/StandaloneLevel.cpp` | 仮想パス → `<Project>/Assets/...znasset` の header から Guid。Guid 文字列は C# `AssetId.ToString` のレイアウト(C++ `Guid::ToString` とは別) |
| 供給 | 同 `RegisterProjectAssets` | `<Project>/Assets/**/*.znasset` を `RegisterAssetFile`、次に `<Project>/Intermediate/Cooked/*.znasset`(後着優先 = cooked が勝つ)。エディタの `RegisterAssetPath` push の代替。配布ビルドでは cook manifest に置き換える |
| 型 | `ZnEngine/Assets/ResLevel.h` | `ResPrefab` 派生。wire 型 ID `kLevelAssetTypeId`(= C# `AssetTypeKey.Of(LevelAsset)` の FNV-1a 0x58A17943。属性なしの既定値なので変えないこと) |
| 実体化 | `PrefabInstantiator::SpawnLevel` | `SpawnPrefab` と共通の cooked 復号。親なし・複数ルート・トランスフォームは cooked のまま |
| ロード | `SpawnStartupLevel` | `LoadPolicy::SelfOnly`。レベルの Hard import はコンポーネントが Guid で引く(1 個の壊れた参照でレベル全体が消えないように) |
| cook(C#) | `ZenEditor.Prefab/Cook/EntityAssetCookCore.cs`, `LevelCooker` | `PrefabMerger.MaterializeLevel`(レベル直下 + 配置 Prefab の展開/上書き)→ 中間 JSON → `Zen-PrefabCookHost.dll` → `PrefabProduct` 封筒(型 ID は Level) |
| 登録 | `PrefabContribution.RegisterLevelCooker` | Core が登録した Level descriptor に cooker を後付け(RuntimeUsesCookedOutput は false のまま = エディタ接続時は SceneSync) |
| CLI | `zen cook --runtime --closure` | `--runtime` = ランタイム配置、`--closure` = 産物ヘッダの Hard import を推移的に cook(産物がソースより新しければスキップ) |
| モジュール | `PrefabDataModule`(Runtime) / `PrefabModule`(Editor) | CLI が Prefab/Level を cook できるようにデータ層を Runtime kind に分離。CLI は `TypeRegistry`/`EntityFactory` をスキーマファイルから組む |

## 制約(現状)

- **C# スクリプトコンポーネントは cooked に入らない**(名前空間付き型名で判別して skip、cook の警告に出る)。
  スタンドアロン起動ではそのコンポーネントが無い状態になる。SceneSync 経路(ScriptComponentSink)とは別に、
  cooked からスクリプト型を復元する経路が要る(未実装)。
- レベル内の未解決参照(削除済みアセット)は cook 時に `[closure] unresolved import` として出る。古い cooked が残って
  いれば decode 失敗の警告が出るが、レベル自体は SelfOnly で実体化される。
- `zen cook` の `--project` は `.znproj` ファイルを渡す(ディレクトリは不可)。仮想パスは `.znasset` 付きで渡す。
- カメラはレベルの CameraComponent か自由カメラ(`--exec="camera.set x y z yaw pitch"`)。`--exec2="..." --exec2-frame=N` で N フレーム目にもコンソールを実行できる(カメラ移動後のテンポラル検証用)。

## 検証(2026-09-05)

- `zen cook /Game/Sponza/PL_Sponza.znasset --project Sandbox.znproj --runtime --closure` → 142KB、閉包 439 件は最新。
- `Zen-Entry --project=... --level=/Game/Sponza/PL_Sponza` → source 1884 / cooked 3697 件登録、404 エンティティ実体化、
  Sponza のジオメトリ/テクスチャ/ライトアイコンが描画される(このレベルの DirectionalLight は強度 1 なので暗い)。
- 雲の検証は `SkyAtmosphereComponent` + `VolumetricCloudComponent` + 地面を置いた校正レベルを Content に作って
  `--level` で起動する(旧 devsky の既定値は VolumetricCloudComponent の既定値と同一)。
