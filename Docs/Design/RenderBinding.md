# Render Binding 設計(World ⇄ RenderScene の結線層)

作成: 2026-09-05。状態: **実装済**(Sharpmake 再生成→Profile ビルド→RenderIntegrationTests/EngineTests 通過)。
動機: Entity 可視性(EntityVisibility.md)の実装にあたり、旧 `RenderSceneBinder`(1762 行・14 型の
`Kind` enum + `Cast` 連鎖 + 全 handle 同居の union 構造体)が「閉じた登録簿」で、描画 component 型を
1 つ足すたびに engine 中核を 4 か所編集する構造だった。10 年運用(数十型・プロジェクト固有型・
C# 側描画 component)に耐えるよう、**仲介は 1 本のまま、型固有だけを登録制に開いた**。

---

## 1. 原則

1. **仲介は 1 本**: World と RenderScene の間に `RenderSceneBinder` が 1 つ(per-World)。描画側へ
   component が載る経路はここだけ。UE(各 Proxy が自前で FScene へ登録)/O3DE(各 Controller が
   FeatureProcessor を直接叩く)と違い、横断機能(可視性・選択・ピッキング・アイコン)を**構造で**
   1 か所に置ける。
2. **型固有は登録制**: 型ごとの acquire/update/release は `IComponentRenderBinder`(1 型 1 クラス)に
   閉じ、`ComponentRenderBinderRegistry` へ生成関数を登録する。新しい描画 component 型は
   「binder クラス 1 つ+登録 1 行」で足せ、`RenderSceneBinder` / `RenderScene` の編集は不要。
3. **横断機能は core 側にしか書けない**: 可視性(隠れた entity の component は binder に届かない)、
   選択セットの配布、ピッキング ID の解決、エディタアイコンは `RenderSceneBinder` が担う。binder の
   契約(ComponentRenderBinder.h)に「可視性・選択の判定ロジックは書かない」と明記し、feature 側にも
   判定コードは存在しない → 後から増える feature も自動で従う(UE/O3DE で繰り返された「特定
   component だけ隠れない」バグが構造的に起きない)。
4. **RenderScene も型キー引き**: feature は `kFeatureName`(名前ハッシュ。DLL 境界で割れない)で
   `RenderScene::Get<T>() / Find<T>() / AddOwnedFeature<T>()` から引ける。組み込みの typed getter は
   同じ実体を返す薄いラッパとして残す(RenderPipeline 側 46 か所は無改造)。

## 2. 構造

```
RenderIntegration/Public/ZnRenderIntegration/
  ComponentRenderBinder.h          … 契約: IComponentRenderBinder / RenderBindContext / EntityRenderState /
                                     RenderAssetChange / RenderFrameContext(SkinnedLodView) / PickingIdTable
  ComponentRenderBinderRegistry.h  … 登録簿(グローバル・明示登録・世代カウンタ)+ RegisterEngineComponentRenderBinders
  RenderSceneBinder.h              … core(型に依らない部分のみ)
RenderIntegration/Private/
  RenderSceneBinder.cpp            … SyncEntity / diff / 可視性漏斗 / アイコン / ピッキング / 選択 / アセット変化の扇出し
  ComponentRenderBinderRegistry.cpp
  Binders/BinderCommon.h           … 生成関数の宣言・共有ログカテゴリ・SlotMaterialResolution(材質 slot 解決の共通規則)
  Binders/SlotMaterialResolve.cpp
  Binders/StaticMeshBinder.cpp     … StaticMeshComponent → MeshFeature
  Binders/SkinnedMeshBinder.cpp    … SkinnedMeshComponent → MeshFeature + SkinningFeature(BeginFrame で palette/境界/LOD)
  Binders/LightBinder.cpp          … LightComponent(基底で登録=Point/Spot/Directional を 1 binder で受ける)
  Binders/AtmosphereBinders.cpp    … SkyAtmosphere / VolumetricClouds / VolumetricFog(単一レコード系)
  Binders/VolumeBinders.cpp        … FogVolume / ReflectionProbe / Decal
  Binders/TerrainOceanBinders.cpp  … Terrain / Ocean
  Binders/GroomBinder.cpp          … GroomComponent(HairFeature。グルームは資産 + 世代ごとに共有。`StrandHair.md` §3)
  Binders/EngineComponentRenderBinders.cpp … 標準の型の登録(2026-10-06 時点で 21 行。元の記述「11 型」は古かった)
```

### 2-1. core(`RenderSceneBinder`)の責務

| 責務 | 実装点 |
|---|---|
| 変更駆動(mark → flush)/ WorldObserver 後始末 | `FlushChangedEntities`(`ChangeSink` として World を購読し、自分宛ての未消費表を `TakeChanges` で引き取る。entity ごとの `ChangeKind` の OR と subtree の印を `SyncEntity` へ渡す。`ComponentBinding.md` R2 / R3)/ `OnEntityDestroyed` / `OnComponentRemoving` / `OnEntityReady` |
| 階層 transform 合成+子孫再帰 | `SyncEntity` |
| **可視性の漏斗** | `SyncEntity` 先頭: `!entity.IsVisibleInHierarchy()` → `RemoveEntity` + 子孫再帰(binder には届かない) |
| component ⇄ binding の diff | `SyncEntity`(present 集合と `_entities` 索引の突き合わせ)|
| 型 → binder の解決 | `FindBinder`(完全一致 → 基底チェーン。registry 世代でキャッシュ無効化=後着登録も効く)|
| エディタアイコン(型非依存の側面データ) | `SyncEditorIcon`(`EditorIconRegistry` の宣言的登録)|
| ピッキング ID | `PickingIdTable`(採番/解放/解決。binder は context 経由で借りる)|
| 選択セット | `SetSelectedEntities`: 全 binder `ClearSelection` → 対象 component に `SetSelected` |
| アセット変化 | `ResyncAffectedEntities`: `RenderAssetChange{Ready/Reloaded/PathRegistered}` を全 binder に配り、返った entity 集合(重複除去)を `SyncEntity` |
| フレーム開始 | `BeginFrame` → 全 binder `BeginFrame(RenderFrameContext)`(旧 `UpdateSkinnedFrames` は互換名で残置)|

### 2-2. binder の契約(`IComponentRenderBinder`)

- `ComponentType()`: 担当型(派生も含めてマッチ)。
- `Sync(component, EntityRenderState, ChangeKind)`: upsert。`NotTracked` を返したら core が `Release` も呼ぶ(冪等)。
  `ChangeKind` はその同期点で entity に積まれた変更の種類の OR(Transform / Fields / Structure)。Transform だけなら binder は
  資産の解決と upsert を省いて姿勢の更新だけにしてよい(StaticMesh が実装。Light は値だけの packet なので見ない)。
  子孫への伝播では Transform、資産イベントの再同期では Structure が渡る。
- `Release(ComponentID)` / `ReleaseAll()`: 冪等。
- `CollectAffectedEntities(change, out)`: **影響 entity を答えるだけ**(再同期は core)。各 binder は
  参照アセット(mesh / material 群 / texture / terrain)を自分の状態に持ち、参照一致で判定する。
  旧実装の「材質 reload で全メッシュ再同期」「texture Ready で全デカール再同期」は参照一致の
  精密な集合に置き換わった(初期ロードの O(資産数×entity 数) ストームも構造的に消える)。
- `BeginFrame` / `ClearSelection` / `SetSelected`: 任意(既定 no-op)。

binder は **可視性・選択の判定を書かない**。core が「隠れた entity の component は Sync されず
Release される」を保証するので、常に「見えている前提」で結線してよい。

### 2-3. 設計上の含意

- 非表示 = Release 方式(EntityVisibility.md §2-1)。再表示時の proxy 再生成コストは Terrain/Ocean で
  目立つが、目アイコン操作の頻度では許容。将来 per-view マスク/hidden フラグ保持へ切り替える場合も
  呼び出し元は core 1 か所(`SyncEntity` 先頭)のまま=feature 側の契約は「cull 段でマスクを見る」の
  1 つに収まる。
- 単一レコード feature(Sky/Clouds/Fog)は追跡 component 集合を持ち、**最後の 1 個が外れたときだけ**
  Clear する(旧実装は 1 個外れるとクリアしていた)。
- Skinned の選択フラグも `MeshFeature::SetSelected` に載せた(旧実装は StaticMesh のみ)。

### 2-4. 収集の走査の対象(従来経路の packet が要る集合)

`MeshFeature::CollectDrawPackets` は view ごとに呼ばれるが、費用を**インスタンス数に比例させない**(2026-10-26。Venice c01 = 44k
インスタンスで、毎ビューの全件走査が `CollectDrawParallel` 0.20 ms / `CollectDrawSerial` 0.03 ms 残っていた)。

- **集合**: 従来経路(CPU の DrawPacket)が要るインスタンスだけを `MeshFeature::_legacySet` に持つ。分類の規則は
  `MeshFeature::NeedsLegacyPackets`: メッシュレット経路で描けない(`MeshletPathSupported` が false)/ 選択中(SelectionMask の
  packet は CPU)/ 半透明・水面・Masked のサブメッシュを持つ(Translucent・Water・ShadowReceiver・距離マップ・Masked 影の packet)。
  velocity と picking はメッシュレット経路では CPU が出さない(MS 再ラスタ・payload 直引き)ので条件に入らない。
- **維持**: 分類に効く API(`AcquireMesh` / `SetMesh` / `SetSelected` / `ClearSelection` / `ReleaseMesh`)が `Reclassify` で出し入れする
  (O(1)。位置は `MeshInstance::legacyPos`)。集合は生きているハンドルだけ。`r.VisBuffer.Masked` は Masked にしか効かず Masked は常に
  集合の中なので、CVar の切り替えで分類は変わらない。
- **走査**: view が GBuffer と影の両方をメッシュレット経路に任せる(`MeshletGBufferSkip && MeshletShadowSkip`)かつワイヤフレームでなければ
  集合だけ、それ以外(`r.VisBuffer 0` のレガシー描画・ワイヤフレーム = 全インスタンスを線で描く)は全件。順は slot の番号順で
  どちらも同じ(集合は出し入れで乱れるので収集の直前に並べ直す)。半透明・水の安定 ID は slot の番号(走査の道に依らない)。
- O3DE(Atom)は packet を結線時に作り置きして八分木の可視判定で view に足す。Zen はメッシュレット経路が GPU でカリングするので
  可視判定の索引は持たず、「CPU の packet が要る物の集合」だけを持つ。
- テスト: `RendererTests/MeshFeatureCollectSubsetTest.cpp`(走査の対象の数 `LastCollectVisitedCount` と packet 数・乱数の操作列の後の
  集合 = 分類)。

## 3. テスト

- `RenderIntegrationTests`(新設。Zen.Solution に登録): 登録簿の型解決(完全一致優先/基底チェーン/
  世代/標準 11 型)、実デバイス上の結線往復(3 種ライト・除去・破棄・Reset)、**可視性漏斗**
  (EditorHidden / Visible / 親の非表示 / 隠れた木への付け替え)が feature コードなしで効くこと。
- `EngineTests/EntityVisibilityTest`: World 側の導出(§EntityVisibility.md §6 a〜e)。

## 4. 他エンジンとの対比(採用理由の記録)

| | 共通ライフサイクル | 型固有の変換 | 可視性の強制点 |
|---|---|---|---|
| UE | FScene | 各 Component→Proxy | scene の cull(共通フラグ)。ただしフラグ合成は Component 側で分散 |
| O3DE | なし | 各 Component Controller | 各 FeatureProcessor に分散(EditorVisibilityNotificationBus を各自購読)|
| Godot | RenderingServer | 各 Node | Server 内 instance フラグ |
| Zen | RenderSceneBinder(core) | IComponentRenderBinder(登録制) | core の `SyncEntity` 入口 1 行 |
