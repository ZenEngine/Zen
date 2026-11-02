# スタンドアロンのレベル起動(`Zen-Entry --project=<dir> --level=<identity>`)

2026-09-05。旧 `--devsky`(既定パラメータの空/雲を Feature へ直セットする開発モード)を廃止し、
エディタと同じ identity でレベルを起動する経路に置き換えた。UE の「パッケージパスを渡すと、エディタでは
非 cook、パッケージ済みでは cooked が読まれる」と同じ発想: **識別子は同じで、実体は環境で差し替わる**。

## 使い方

```
Zen-Entry.exe --project=E:\Zen\Samples\Sandbox --level=/Game/Sponza/PL_Sponza [--exec-at="1:..." --screenshot-frame=N ...]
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
| 供給 | 同 `RegisterProjectAssets` | `<Project>/Assets/**/*.znasset` を `RegisterAssetFile`、次に `<Project>/Intermediate/Cooked/*.znasset`(後着優先 = cooked が勝つ)。エディタの `RegisterAssetPath` push の代替。配布ビルドでは cook manifest に置き換える。起動引数 `--cooked-dir=<dir>` で cooked の置き場を差し替えられる(実験用。`zen cook --runtime --closure --cook-cache-dir <dir>` で `<dir>/Cooked` へ焼いたものを読む = 運用中の Cooked を触らない。省略時は従来どおり。ログに cooked の実パスを出す) |
| 型 | `ZnEngine/Assets/ResLevel.h` | `ResPrefab` 派生。wire 型 ID `kLevelAssetTypeId`(= C# `AssetTypeKey.Of(LevelAsset)` の FNV-1a 0x58A17943。属性なしの既定値なので変えないこと) |
| 実体化 | `PrefabInstantiator::SpawnLevel` | `SpawnPrefab` と共通の cooked 復号。親なし・複数ルート・トランスフォームは cooked のまま |
| ロード | `SpawnStartupLevel` | `LoadPolicy::SelfOnly`。レベルの Hard import はコンポーネントが Guid で引く(1 個の壊れた参照でレベル全体が消えないように) |
| cook(C#) | `ZenEditor.Prefab/Cook/EntityAssetCookCore.cs`, `LevelCooker` | `PrefabMerger.MaterializeLevel`(レベル直下 + 配置 Prefab の展開/上書き)→ 中間 JSON → `Zen-PrefabCookHost.dll` → `PrefabProduct` 封筒(型 ID は Level) |
| 登録 | `PrefabContribution.RegisterLevelCooker` | Core が登録した Level descriptor に cooker を後付け(RuntimeUsesCookedOutput は false のまま = エディタ接続時は SceneSync) |
| CLI | `zen cook --runtime --closure` | `--runtime` = ランタイム配置、`--closure` = 産物ヘッダの Hard import を推移的に cook(産物がソースより新しければスキップ) |
| モジュール | `PrefabDataModule`(Runtime) / `PrefabModule`(Editor) | CLI が Prefab/Level を cook できるようにデータ層を Runtime kind に分離。CLI は `TypeRegistry`/`EntityFactory` をスキーマファイルから組む |

## 制約(現状)

- **C# スクリプトコンポーネントも cooked に入る**(2026-09-14。cooked v3)。中間 JSON では
  `{ "type": "ScriptComponent", "script": "Game.Xxx", "fields": "<hex>" }`、cooked では「アンカー型名 + スクリプト型名 +
  ZTFS v2 blob」の record。blob は SceneSync の AttachComponent と同じエンコーダ(`StructValueTaggedCodec`)で、
  cook host も PrefabInstantiator も中身を解釈しない(復号・適用は managed)。実体化側はエンティティの native
  コンポーネントを全部読んでから `ScriptComponent`(アンカー)を追加し、World の `ScriptComponentSink` へ
  `OnScriptAttached(entity, 型名, blob)` を送る(SceneSync と同じ結線)。sink が無ければアンカーだけ残る。
  型の同一性は **完全修飾型名**(C++ コンポーネントと同じ規則。リネーム = 再 cook)。
  スクリプトのアセット参照は `CollectAssetReferences` が拾って Imports に入る(現状は Soft/Hard の区別なく Hard)。
- `--scripts` 未指定時は `<Project>/Binaries/Managed/Game.dll` を既定で探す(エディタが渡すものと同じ規約パス)。
  無ければ従来どおりスクリプト無し運転。
- レベル内の未解決参照(削除済みアセット)は cook 時に `[closure] unresolved import` として出る。古い cooked が残って
  いれば decode 失敗の警告が出るが、レベル自体は SelfOnly で実体化される。
- `zen cook` の `--project` は `.znproj` ファイルを渡す(ディレクトリは不可)。仮想パスは `.znasset` 付きで渡す。
- 既定は編集モード(自由カメラ=`--exec-at="1:camera.set x y z yaw pitch"`)。`--exec-at=<frame>:<line;line…>` は複数指定でき、N フレーム目(状態が出来上がった後)のコンソール実行にも同じ形を使う(旧 `--exec`/`--exec2`/`--exec2-frame` は 2026-09-27 に削除)。結果は LogEngineLoop に出る。
- **`--play` で起動直後に実行モードへ入る**(GameWorld 複製+BeginPlay+スクリプト play)。実行モード中はメイン
  ビューポートの所有者が編集側 client(EditorViewportClient)から実行側 client(GameViewportClient)へ交代する
  =視点はアクティブ CameraComponent(無ければ交代時点の視点を維持)、入力は全消費(ピック/削除/自由カメラ/
  パッドの編集操作は動かない)。Escape=stop、F8=eject(実行は続けたまま編集側へ戻る)、console `play.eject [0|1]`
  で往復。所有者交代は EngineLoop::PossessGameView が ViewportClientList::Replace で行い、両 client は互いを知らない。

## 検証(2026-09-05)

- `zen cook /Game/Sponza/PL_Sponza.znasset --project Sandbox.znproj --runtime --closure` → 142KB、閉包 439 件は最新。
- `Zen-Entry --project=... --level=/Game/Sponza/PL_Sponza` → source 1884 / cooked 3697 件登録、404 エンティティ実体化、
  Sponza のジオメトリ/テクスチャ/ライトアイコンが描画される(このレベルの DirectionalLight は強度 1 なので暗い)。
- 雲の検証は `SkyAtmosphereComponent` + `VolumetricCloudComponent` + 地面を置いた校正レベルを Content に作って
  `--level` で起動する(旧 devsky の既定値は VolumetricCloudComponent の既定値と同一)。
