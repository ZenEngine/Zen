# RenderThread / WorldPartition / FastGeo に向けた設計評価

2026-09-12。状態: **現行コードの調査と提案。未実装**(例外: §7-1 単一 writer / freeze 契約と §7-2 描画入力スナップショットは 2026-09-20 実装。§7-5 = 一次資料との照合とフレームパケットの設計案は 2026-11-15)。
作業ツリーの既存変更を含めて確認した。実装変更・ビルド・実行検証は行っていない。

## 結論

Zen の World / Entity / RenderScene / Feature / RenderGraph を維持して段階導入できる見込みは高い。
ただし「今のまま GT と RT を同時に回す」「レベルをセルに分けて SpawnLevel するだけ」では成立しない。
今固めるべきものは、描画更新の受け渡し、永続オブジェクト参照、セルの登録・解除と資源寿命の契約である。

Zen は既に描画用の別表現を持っている。MeshInstance、ライトのレコード、スキニング palette、GPU Scene がそれに当たる。
全 Component に XXXProxy クラスを一つずつ追加する必要はない。**必要な描画状態を描画側が所有し、参照中は変更しない**という原則を完成させる。
セルストリーミング機能自体の開発量は相応にあるが、そのためにエンジン全体を置換する必要はない。

## 1. UE / AAA から何を採用するか

UE の Proxy が担う GT/RT の所有権分離は合理的である。GT の Actor / Component を RT が直接読むと、更新競合と破棄後参照が起きる。
Proxy の名前や継承構造を採用することと、この所有権原則を採用することは別の判断である。
公式の Threaded Rendering 文書は旧 API 名を含むため、現在の細かい実行順ではなく所有権原則の根拠として参照した。
[Epic: Threaded Rendering](https://dev.epicgames.com/documentation/unreal-engine/threaded-rendering-in-unreal-engine?lang=en-US)

FastGeo の重要な点は、静的背景を軽量な実行時表現へ変換して Actor / Component の生成・登録・破棄負担を減らすこと。
Nanite のような GPU geometry / LOD streaming と同義ではない。
[Epic support: FastGeo と GC](https://forums.unrealengine.com/t/garbage-collection-slow-on-the-server-with-world-partitioning/2670407/8)

CDPR / Epic の The Witcher 4 tech demo は FastGeo と Nanite Foliage を利用した公開例である。これを AAA 全作品の共通実装とは一般化しない。
Zen には「豊かな編集・ゲーム表現から、描画・物理の各 subsystem が所有する軽量データへ変換する」という方針を推奨する。
これは公開例と Zen のコードから導いた設計判断であり、各社の非公開実装についての断定ではない。
[CDPR: The Witcher 4 tech demo](https://www.cdprojektred.com/en/blog/149/working-with-epic-to-debut-the-witcher-4-unreal-engine-5-tech-demo-at-unreal-fest)

現行の UE API にも FPrimitiveSceneProxyDesc を受ける Proxy constructor がある。また FastGeo の worker 経路でも参照資産の寿命保証が呼び手に要求される。
Component 非依存の投入経路を作っても、描画状態と資源の所有権は必要である。
[FPrimitiveSceneProxy](https://dev.epicgames.com/documentation/unreal-engine/API/Runtime/Engine/FPrimitiveSceneProxy)、
[FSimpleStreamableAssetManager::Register](https://dev.epicgames.com/documentation/unreal-engine/API/Runtime/Engine/FSimpleStreamableAssetManager/Register?lang=en-US)

## 2. 現在の Zen の強みと不足

| 対象 | 確認した現状 | 判断 |
|---|---|---|
| 描画状態 | MeshInstance は transform / prevTransform / material / picking 等を保持。MeshHandle は index+version | 描画用別表現は既にある。維持する |
| World と描画 | RenderSceneBinder と型別 binder が結線。RenderScene が Feature を所有 | 変換層が既にある。ここを受け渡し境界へ育てる |
| 位相内並列 | Tick、DrawPacket 収集、RenderGraph 記録に fork/join がある | マルチスレッド未対応という評価は誤り |
| GT/RT overlap | 描画前更新、描画、フレーム末破棄を現在のループが順序付ける | 別フレームのゲーム更新と描画の重ね合わせは未対応 |
| 資産 | CPU Res と renderer の GPU 実体が分離され、Guid+generation で共有される | 世代別資産・共有キャッシュは生かせる |
| GPU 解放 | D3D12 の資源・descriptor は fence ベースで遅延解放 | 既存機構を生かす。ただし CPU 側参照の寿命は別途必要 |
| 追加ロード | SpawnLevel は既存 World へ追加できる。生成 Entity 一覧を返す | Cell の初期実装の出発点になる |
| Entity 不要の描画 | MeshFeature の登録入力に Entity は不要。植生に GPU instance range がある | FastGeo 相当の入口は作りやすい。ただし範囲管理は要改善 |

根拠:
[MeshFeature.h:112](E:/Zen/Engine/Sources/Renderer/Public/ZnRenderer/MeshFeature.h:112)、
[RenderScene.cpp:9](E:/Zen/Engine/Sources/Renderer/Private/RenderScene.cpp:9)、
[TickScheduler.cpp:163](E:/Zen/Engine/Sources/Engine/Private/Tick/TickScheduler.cpp:163)、
[RenderGraph.cpp:1483](E:/Zen/Engine/Sources/RenderCore/Private/RenderGraph/RenderGraph.cpp:1483)、
[RenderMeshSystem.h:24](E:/Zen/Engine/Sources/Renderer/Public/ZnRenderer/RenderMeshSystem.h:24)、
[DeviceD3D12.cpp:2315](E:/Zen/Engine/Sources/Rhi/Private/D3D12/DeviceD3D12.cpp:2315)、
[PrefabInstantiator.cpp:47](E:/Zen/Engine/Sources/Engine/Private/Entity/PrefabInstantiator.cpp:47)。

## 3. マルチスレッド化の具体的な問題

### 3.1 現在の安全性は処理位相に依存する

EngineLoop は PreRender → 変更 flush → skin 更新 → upload flush → 描画 → EndFrame の順に実行する。
MeshFeature の並列収集は保持データのポインタ配列を読み、収集中にインスタンスが変わらないことを前提とする。
そこへ GT の SetMesh / ReleaseMesh を重ねると、データ競合・vector 再配置・破棄後参照が起こり得る。
世代付き handle は古い識別子の検出に役立つが、既に取得したポインタの同時読み書きを防がない。
[EngineLoop.cpp:961](E:/Zen/Engine/Sources/Entry/Private/EngineLoop.cpp:961)、
[MeshFeature.cpp:319](E:/Zen/Engine/Sources/Renderer/Private/Features/MeshFeature.cpp:319)。

EntityDestroyed / EntityReady / ComponentRemoving は、その場で Remove / Sync / Release する。
フレーム flush だけを queue 化しても、これらと資産完了通知からの直接更新が残る。
[RenderSceneBinder.cpp:171](E:/Zen/Engine/Sources/RenderIntegration/Private/RenderSceneBinder.cpp:171)。

### 3.2 CPU と GPU の寿命を分ける

MeshInstance のメッシュ資源は非所有ポインタである。現状の hot reload は「即時再結線してフレーム末に旧実体を破棄」という順序に依存する。
GT が先行すると、旧実体を queue 内の packet や描画 worker がまだ必要とする可能性がある。
GPU fence は、まだコマンド記録・submit されていない CPU の借用参照を保護しない。
[MeshFeature.h:187](E:/Zen/Engine/Sources/Renderer/Public/ZnRenderer/MeshFeature.h:187)、
[RenderMeshSystem.cpp:96](E:/Zen/Engine/Sources/Renderer/Private/Resources/RenderMeshSystem.cpp:96)、
[RenderResourceBridge.cpp:194](E:/Zen/Engine/Sources/RenderIntegration/Private/RenderResourceBridge.cpp:194)。

RHI の DestroyBuffer は GPU 実体を遅延解放する一方、CPU handle slot はその場で Free する。
したがって「GPU の実体が残っているから、古い handle で後から記録してよい」とはならない。
[DeviceD3D12.cpp:1860](E:/Zen/Engine/Sources/Rhi/Private/D3D12/DeviceD3D12.cpp:1860)。

Resource の参照カウントは atomic だが、ゼロ参照通知先の ResourceManager::OnZeroRef は main thread 前提である。
さらに CPU bulk は Evict / Adopt で変化するため、Res への参照を pin するだけでは bulk の不変性まで保証しない。
RT へ現行 TResourcePtr を無条件に持ち込まず、所有された upload payload / bulk lease と、所有スレッドへの解放通知を用意する。
[ResourceManager.cpp:174](E:/Zen/Engine/Sources/Engine/Private/Assets/ResourceManager.cpp:174)、
[Resource.h:85](E:/Zen/Engine/Sources/Engine/Public/ZnEngine/Assets/Resource.h:85)。

### 3.3 GT/RT overlap と複数 view の並列構築は別の課題

viewport 別 RenderPipeline があっても、共有 scene / material / GPU Scene が同時アクセス可能とは限らない。

- TryBeginFramePrepare は通常の整数を書き、準備実行前に「今フレーム開始済み」にする。atomic 化だけでは他 view が準備完了を待てない。
- TGpuSceneArray と MaterialSystem は、最後の graph ID / handle / resource state を自身へ保存する。別 graph の並列構築には対応していない。
- RHI handle pool と資源生成・破棄には単一所有スレッド契約がある。worker の command 記録が可能なこととは別である。

まず scene 準備・upload 公開を一回の task として先行させ、全 view をその完了に依存させる。
将来 graph 構築まで並列化する際に graph-local な import 管理と、graph 間の GPU 依存を導入する。
各 RenderGraph 内の依存宣言だけでは、別 graph の upload / read の順序は自動的に決まらない。
[RenderScene.h:141](E:/Zen/Engine/Sources/Renderer/Public/ZnRenderer/RenderScene.h:141)、
[GpuSceneArray.h:203](E:/Zen/Engine/Sources/Renderer/Public/ZnRenderer/GpuSceneArray.h:203)、
[MaterialSystem.cpp:132](E:/Zen/Engine/Sources/Renderer/Private/Material/MaterialSystem.cpp:132)、
[HandlePool.h:13](E:/Zen/Engine/Sources/Rhi/Public/ZnRhi/HandlePool.h:13)。

## 4. 推奨する描画境界

以下の名称は提案であり、既存 API ではない。

```mermaid
flowchart LR
    W[World / Components] --> B[型別 Binder で変更抽出]
    C[Cook 済み StaticGeometryChunk] --> S[セルの一括投入]
    B --> U[RenderSceneUpdate / 共通登録規約]
    S --> U
    U --> Q[所有 payload を有限 queue で公開]
    Q --> A[描画側で適用・資源確定]
    A --> R[既存 RenderScene / Feature / GPU Scene]
    R --> P[準備完了後に収集・記録 jobs]
```

**保持型 RenderScene 一つ + 変更 packet** を基本とする。World や RenderScene の全量を毎フレーム二重化しない。
不変な mesh / texture は世代別共有、transform / palette / view input はその描画フレームに必要な値を受け渡す。

1. Binder は GT で Component を読み、Upsert / Transform / Remove / Palette 等の所有データを生成する。
   renderer に置く payload 型は World / EntityComponent / ResourceManager に依存させない。
   型別 binder / apply 処理の登録方式を残し、全描画型を列挙する巨大な中央 switch に戻さない。
2. Binder は producer 側の RenderObjectId(index+generation) を保持する。
   描画側の小さな対応表がこれを既存 MeshHandle 等へ解決する。
   現在は AcquireMesh の返値を Binder が即時取得するため、既存呼び出しを非同期 lambda で包むだけでは成立しない。
   [StaticMeshBinder.cpp:102](E:/Zen/Engine/Sources/RenderIntegration/Private/Binders/StaticMeshBinder.cpp:102)。
3. packet は frame sequence、scene lifetime、必要なら cell request generation を持つ。
   World 破棄後やセル再要求後に到着した旧結果を棄却する。更新と Remove の順序を保証し、再利用 ID への遅着更新を防ぐ。
4. メッシュ解決は現在 Bridge から GPU 生成も行うため、ここも分離する。
   GT / loader が不変な資産世代と必要 bulk を確保し、描画所有スレッドが GPU Resolve / upload を行う。
   既存 RenderAssetKey は使えるが、key だけでは参照先の生存を保証しないため lease が必要。
5. camera、描画設定、寸法、時刻、skin palette、debug/UI の描画入力も公開時に確定する。
   CameraState* / ISkinnedPoseSource* / Component* を queue に捕捉しない。
   prevTransform と temporal history は「前回描画した状態」を描画側で更新し、GT の次 tick と混ぜない。
   [ViewportRenderer.cpp:69](E:/Zen/Engine/Sources/RenderIntegration/Private/ViewportRenderer.cpp:69)、
   [SkinningFeature.cpp:212](E:/Zen/Engine/Sources/Renderer/Private/Features/SkinningFeature.cpp:212)。
6. queue の frame 数・payload bytes に上限を設ける。streaming の大量投入が入力遅延や無制限メモリ増加を起こさないよう、投入前から予算と backpressure を掛ける。
   coalesce は未公開の同一世代への更新だけに限定し、Create / Remove や履歴の順序を壊さない。
7. CPU packet / 描画 job が完了してから CPU 資源を退役させ、GPU バッファ・descriptor・再利用領域は最終使用 fence まで保持する。
   retirement は全 scene を把握する renderer 所有箇所に集約する。

最初は packet を同じスレッドで即時適用してよい。この段階で描画結果と寿命契約を確認し、その後に consumer を RT へ移す。
収集・記録中は RenderScene への変更を止める。GT と RT を重ねるために、同じ RenderScene を複数 CPU render frame が同時変更する必要はない。

## 5. WorldPartition で先に決めること

World Partition は空間セルに加え、streaming source、Loaded / Activated、Data Layer、参照関係を扱う。
Zen でも「ファイルが読めた」と「ゲーム・描画・物理で利用可能」を分ける。
[Epic: World Partition](https://dev.epicgames.com/documentation/unreal-engine/world-partition-in-unreal-engine)

| 問題 | 現行コードの根拠 | 最小の対応 |
|---|---|---|
| 再ロード後の同一性 | EntityId は runtime slot-map。spawn-local ID 対応表は処理後に消える | 既存 EntityId を維持し、PersistentObjectId → resident EntityId の resolver を追加 |
| cell 間参照 | cook で ID を振り直し、参照解決は同一 spawn の局所 map | WorldObjectRef を永続化し、未ロード時は未解決として扱う。必要な hard group のみ同時常駐 |
| cell 所有と階層 | DestroyEntity は子孫を再帰破棄 | cell 所有集合と transform hierarchy を区別。初期版は跨 cell 親子を同居 group にする |
| 部分成功・停止時間 | SpawnCookedEntities は同期 parse / 作成 / 通知。失敗時に既生成 Entity が残り得る | decode / validate と、予算付き attach / activate を分け、失敗・cancel を rollback |
| 重複 subtree 処理 | 全 Entity の Ready が各々 recursive SyncEntity を呼ぶ | ReadyBatch、dirty roots の集約、親 transform を渡す一巡同期 |
| 全世界ロード | 現行 cook は参照資産を Hard import にする | manifest → cell は descriptor / soft 参照。選択された cell から必要依存だけを取得 |
| 資産を外しても残る | canonical CPU pin、GPU cache、材質 arena は通常の cell unload と連動しない | cell residency lease、共有参照、予算付き eviction を追加 |
| 座標精度 | WorldTransform.translation は Vector3f | cell / global 座標と描画 local float の境界を決める。全 math の double 化は前提にしない |

根拠:
[EntityId.h:8](E:/Zen/Engine/Sources/Engine/Public/ZnEngine/Entity/EntityId.h:8)、
[PrefabInstantiator.cpp:94](E:/Zen/Engine/Sources/Engine/Private/Entity/PrefabInstantiator.cpp:94)、
[EntityAssetCookCore.cs:195](E:/Zen/Engine/Sources/Editor/ZenEditor.Prefab/Cook/EntityAssetCookCore.cs:195)、
[World.h:95](E:/Zen/Engine/Sources/Engine/Public/ZnEngine/Entity/World.h:95)、
[PrefabInstantiator.cpp:142](E:/Zen/Engine/Sources/Engine/Private/Entity/PrefabInstantiator.cpp:142)、
[PrefabInstantiator.cpp:189](E:/Zen/Engine/Sources/Engine/Private/Entity/PrefabInstantiator.cpp:189)、
[RenderSceneBinder.cpp:245](E:/Zen/Engine/Sources/RenderIntegration/Private/RenderSceneBinder.cpp:245)、
[EntityAssetCookCore.cs:125](E:/Zen/Engine/Sources/Editor/ZenEditor.Prefab/Cook/EntityAssetCookCore.cs:125)、
[ResourceManager.h:35](E:/Zen/Engine/Sources/Engine/Public/ZnEngine/Assets/ResourceManager.h:35)、
[WorldTransform.h:22](E:/Zen/Engine/Sources/Engine/Public/ZnEngine/Entity/WorldTransform.h:22)。

PersistentObjectId は cell index や実行時 GPU slot にしない。編集時の cell 移動・再 cook・Prefab の複数配置でも同一性が保てる namespace を持つ。
全 transient Entity に GUID を付ける必要はなく、永続参照・save が必要な対象から導入できる。
アセットの Guid と、同じアセットを配置した「物体」の ID は別である。

提案する最小構成は WorldSubsystem としての WorldStreamingSubsystem、軽量な WorldManifest / CellDescriptor、CellRuntime である。
CellRuntime は request generation、所有 Entity / chunk、依存 lease、準備状態を持つ。
通常経路は Unloaded → Requested → Prepared → Attaching → Active → Retiring → Unloaded とし、途中の failure / cancel は未公開分を rollback する。
重い登録を分割した上で公開点を設け、必要な collision が未準備の領域へ gameplay を進めない。
CPU decode、GT attach、RT 登録、upload bytes、physics 準備、CPU / GPU residency を別々に予算管理する。

プレイヤーや移動物体はロード元 cell から独立して生存・所有移動できる必要がある。
Data Layer / HLOD は後から追加できるが、resident / active / visible を今から別概念にする。
HLOD と本体の切替は描画・影の二重登録や穴を避ける公開単位を持つ。
editor のオブジェクト記述・選択・Undo / save は、runtime cell の常駐状態とは切り離す。
大世界座標を採用する場合、camera-relative rendering だけでは GT の transform 合成や physics の精度問題は解決しない。
cell-local 座標・原点移動等をそれらの境界にも通す必要があり、目標の世界サイズと精度要求を決めて影響を評価する。

## 6. FastGeo 相当の追加方法

authoring の Entity / Component は残し、cook 時に適格な静的背景を StaticGeometryChunk に変換する。
chunk は mesh / material の依存表、instance transform / bounds、永続 object 対応、collision payload を持つ。
runtime では個々の背景 Entity を生成せず、描画・物理に一括登録する。
動く・壊れる・スクリプト状態が必要な物体は通常 Entity を使い、昇格が必要なら元 instance を無効化して同一永続 ID で引き継ぐ。

既存の「Component が描画へ載る入口は Binder 一本」という規約は維持できる。
その下に、全 producer 共通の登録・可視性・寿命規約を置き、chunk producer も同じ規約を通す。
chunk を SyncEntity に通すためだけに Entity を大量生成すると FastGeo の狙いを失う。
世代付き ChunkHandle と batch / range 操作を追加し、共通マスク、picking の object 対応、資産世代を扱う。

物理にも static collision chunk の投入経路が必要。通常の WorldPhysicsAttachment は Entity ベースであるため、描画だけを一括化しても物理の登録負担は残る。
一方、meshlet range の直書きだけで通常 mesh と同じ全機能が得られるとは限らない。影、RT/TLAS、GI、picking、必要な材質経路を検証してから適格対象を広げる。
[MeshFeature.h:185](E:/Zen/Engine/Sources/Renderer/Public/ZnRenderer/MeshFeature.h:185)、
[WorldPhysicsAttachment.h:165](E:/Zen/Engine/Sources/PhysicsIntegration/Public/ZnPhysicsIntegration/WorldPhysicsAttachment.h:165)。

**植生用 API を無変更で FastGeo の allocator にしない。** AcquireGpuInstanceRange は毎回配列末尾へ追加し、Release は穴を個別 CPU slot として返す。
再度の range 確保はその穴を使わないため、cell の attach / detach を繰り返すと high-water が増える。
さらに GPU 直書き範囲の CPU mirror はゼロなので、buffer 成長や dirty 過半による全量 upload 後に静的 chunk を復元する経路も必要。
植生の毎フレーム再生成という契約を、静的 chunk の一度きり upload にそのまま適用しない。
再利用可能な範囲または page allocator、世代、fence までの再利用保留、全量 upload 時の復元を用意する。
[MeshletScene.cpp:278](E:/Zen/Engine/Sources/Renderer/Private/VisBuffer/MeshletScene.cpp:278)、
[MeshletScene.cpp:322](E:/Zen/Engine/Sources/Renderer/Private/VisBuffer/MeshletScene.cpp:322)、
[GpuSceneArray.h:84](E:/Zen/Engine/Sources/Renderer/Public/ZnRenderer/GpuSceneArray.h:84)、
[GpuSceneArray.h:100](E:/Zen/Engine/Sources/Renderer/Public/ZnRenderer/GpuSceneArray.h:100)。

MaterialSystem の RegisterBlock も append-only で、古いブロックを回収しない。
RenderMeshSystem / RenderTextureSystem には cell の参照ゼロに基づく一般 eviction がない。
長時間の移動を支えるには、材質の世代付き所有ハンドルまたは安定割当、共有資産 lease、退役後の再利用が必要。
Skinning palette にも bump-only 区画があるため、キャラクタ出入りの対象に含める。
[MaterialSystem.cpp:24](E:/Zen/Engine/Sources/Renderer/Private/Material/MaterialSystem.cpp:24)、
[RenderMeshSystem.h:100](E:/Zen/Engine/Sources/Renderer/Public/ZnRenderer/RenderMeshSystem.h:100)、
[SkinningFeature.cpp:208](E:/Zen/Engine/Sources/Renderer/Private/Features/SkinningFeature.cpp:208)。

## 7. 導入順序と完了基準

| 段階 | 実施内容 | 変更範囲の目安 |
|---|---|---|
| 今 | 描画の単一 writer / freeze 契約、RenderSceneUpdate の入力契約、永続 ID 方針、cell と hierarchy の所有規則 | 主に結線境界・契約。全 Component や pipeline の置換は不要 |
| 境界導入 | 型別 Binder の出力を所有 packet 化し、最初は同期適用。Ready / Remove / reload も同じ入口へ | Binder、Bridge、描画 adapter、view 入力。型別抽出処理への修正は必要 |
| GT/RT overlap | consumer を RT へ移し、有限 queue、資源 lease、CPU/GPU retire を実装 | loop、view/UI 受渡し、資源管理。既存 Feature / RenderGraph は原則維持 |
| Cell streaming | まず通常 Entity 経路で非同期準備・予算付き attach・cancel / rollback・eviction | 新 subsystem / manifest / cell 管理 + spawn の分割 |
| FastGeo | 同じ cell lifecycle へ static render / collision chunk producer、batch allocator を追加 | cook と一括登録経路。gameplay の Entity モデルは維持 |
| 必要なら後段 | 複数 view の graph 構築まで並列化 | scene prepare 依存、graph import / resource state と共有 cache の監査 |

最初から全世界 snapshot、全 Component の Proxy 継承階層、全 Scene の二重バッファ、World の ECS 全面置換を導入する根拠はない。
一方で、ownership / identity / residency を決めずに各 Feature や streaming producer を増やすと、後から横断修正になりやすい。

実装時には次を完了条件として測定する。今回これらの試験を実行したという意味ではない。

- RT を意図的に遅延させつつ move / remove / hot reload / World 破棄を行い、古い packet が新しい object や cell に適用されない。
- cancel → 同 cell 再要求 → 旧 IO 完了を再現し、二重登録・漏れが起きない。
- 数千 instance の cell を繰り返し出入りさせ、warm-up 後の CPU / GPU 常駐量、材質・palette・range の high-water が予算内で安定する。
- cell 公開と解除の時間、最大 upload bytes、未公開 payload bytes、RT queue 遅延を記録し、対象プラットフォームのフレーム予算内に収める。
- main view と shadow / RT / picking / preview で同じ公開世代を参照し、無効な GPU resource / descriptor、履歴不整合、collision の穴がない。

静的コード調査から、改修箇所を既存の境界へ集中できると判断した。AAA 規模での処理時間・常駐量が成立するかは、上記の負荷試験で別途確認する。

## 7-1. 単一 writer / freeze 契約(実装済み 2026-09-20)

§7 の「今」の段のうち、描画の単一 writer / freeze 契約を実装した。スレッドは増やしていない。

**ゲート** = `ZnRenderer/RenderSceneWriteGate.h`(プロセスで 1 つ。3 状態)。対象は**ゲーム側の書き手**
(結線層 = RenderSceneBinder / PreviewScene、エディタ → 描画実体の直書き =
TerrainEditSession)。描画側の書き手(PrepareScene 配下の feature 更新)は対象外 = 将来 RT が所有する側。

| 状態 | 区間 | ゲーム側の書き込み |
|---|---|---|
| Frozen | `UiRenderer::DrawWindow` の RenderGraph 構築〜`Execute`(収集・並列記録がシーンを読む) | **assert**(契約違反) |
| SyncWindow | EngineLoop の遅延破棄 flush、`FlushChangedEntities`、`BeginFrame`(後ろ 2 つは自分で窓を開く。プレビューはセッションが開く) | 正規の場所 |
| Open | 上記以外 | 通るが**窓外書き込み**として site 別に数える(`stats.SceneWrites=N` でログ) |

**同期点へ寄せたもの**(通知はキュー/マークへ積むだけになり、適用は `FlushChangedEntities`):

- `OnEntityReady`: 即時 `SyncEntity` → `World::AddChangedEntity`(Subtree)。flush は描画より前なので同フレームで載る。
- 資産イベント(`OnResourceReady` / `OnAssetPathRegistered`): `Reload`(Resource の detach)だけ即時。
  GPU 実体の retire と影響 entity の再同期は flush の先頭で到着順に適用(変更リストより先 = 後続の SyncEntity が新世代を引く)。
- `SetSelectedEntities`: 後勝ちで保留し flush の末尾で適用(同フレームに生成された entity にも効く)。

**即時のまま残したもの**(entity の寿命に縛られる解放): `OnEntityDestroyed` / `OnComponentRemoving` / `Reset`。
遅延破棄は同期点から届くので窓内。`*Immediate` 破棄と `Reset`(BeginLoad / play 終了)は窓外として数えられる。

**フレーム末処理は描画側へ移した**(2026-09-20): 旧 `WorldRenderAttachment::EndFrame`(prevTransform 追従 + retire 済み
GPU 実体の破棄)は「描画がそのフレームを処理し終えた後」の仕事なので、ゲーム側の PostRender から外し
`RenderSystem::EndRenderFrame`(`UiRenderer::EndFrame` = 全窓の Execute 後に 1 回)が駆動する。RenderScene は ctor/dtor で
RenderSystem に登録され、生存する全 scene が巡回される(旧来は Active World とプレビューだけ)。retire 列の所有者は
元々 RenderSystem 配下のグローバルなので、シーンごとの bridge が drain する理由は無かった。これに伴い
`WorldRenderAttachment` / `RenderResourceBridge` / `PreviewScene` / `PreviewViewportSession` の `EndFrame` と、
`PreviewSessionSubsystem` / `AssetThumbnailSubsystem` の PostRender tick を削除した。overlap 時はこの関数がそのまま
RenderThread 側のフレーム末処理になる(GPU フェンスが守らない CPU 借用参照の寿命が、描画側の進行に紐づく)。

**窓外書き込みの現状**(Sponza + play/stop の実測。GT/RT overlap の段で片付ける対象):

- 定常フレームは**ゼロ**。
- `RenderSceneBinder::Reset`(play 終了・レベル全消し)と `*Immediate` 破棄(SceneSync): scene の寿命操作。packet 化時に Remove として流す。
- 未計測(エディタ接続が要る): SceneSync 経由の `*Immediate` 破棄、`TerrainEditSession`(ブラシ)、`PreviewScene` の環境設定。

ゲートが見ていないもの: feature の API を結線層を通さず直接叩く経路(テスト、`EngineLoop` の devpreview 空設定)、
scene 自体の生成/破棄、`RenderResourceBridge::Resolve*` の GPU 生成(SyncEntity 配下 = 窓内で呼ばれる前提)。

検証: RenderIntegrationTests に契約テスト 2 件(窓内外の計数 / freeze 中の即時書き込みが assert・繰り延べ API は assert しない)。

## 7-2. 描画入力のスナップショット(実装済み 2026-09-20)

§4-5「camera、描画設定、寸法、時刻、skin palette、debug/UI の描画入力も公開時に確定する」のうち、描画中に
ゲーム側の生状態を読んで(または書いて)いた 3 系統を、同期点で確定した値コピーに置き換えた。

| 入力 | 旧 | 新 |
|---|---|---|
| 視点・設定・時刻・scene | `RenderViewport` が `ViewportContext::Camera()`(client 所有の `CameraState*`)/ `Settings()` / `Scene()` を描画中に読む | `ViewportContext::CapturedView`(値)。EngineLoop が同期点で全 viewport に `CaptureView()`、`RenderViewport` はこれだけ読む。未確定のまま freeze 中に描くと assert(その場で確定して続行。テスト等の単発描画は自動確定) |
| DebugDraw | `DebugDrawPass` がグローバルキューの積みかけ配列を読み、フレーム末の `EndFrame` が寿命を進める | `DebugDrawQueue::PublishFrame(dt)`(同期点で 1 回): 配列ごと swap して公開し、timed だけ減衰して積みかけ側へ戻す。パスは `PublishedSegments()` を読む。`EndFrame` は廃止。公開後に積まれた線分は次フレームに載る(失われない) |
| ギズモ | `GizmoPass::AddPass` の中で `TransformGizmo::Update`(ホバー/ドラッグ解決 = 入力処理)を実行 = **描画がゲーム側状態を書いていた** | `Update` は EngineLoop の PreDraw(担当 view の確定済み描画入力で解く)。`PublishDrawState()` が見た目を `GizmoDrawState`(値)へ公開し、パスはそれだけ読む。view 情報の組み立ては `TransformGizmo::MakeFrameView` に一本化 |

skin palette は元から対象外: `ISkinnedPoseSource*` を読むのは binder の `BeginFrame`(同期点)だけで、描画側には
palette の値が push 済み。

**残り**(GT/RT overlap の段で要対応。今回は触っていない):

- ~~`ViewportContext::ViewHistory`(prev 行列・epoch)と `Viewport` 寸法: 描画側(`RenderViewport` / `UiRenderer`)が
  ゲーム側オブジェクトへ書いている。~~ **済(2026-11-15。§7-5 の段 1)**: 前フレーム行列は `ViewState::viewMatrices` へ、
  寸法の追従と履歴の無効化はフレームパケットの組み立て(ゲーム側)へ移した。描画は `ViewportContext` を読まない・書かない。
- ゲーム UI の `UiDrawList*` と ImGui: 記録ラムダがゲーム側の DrawList をポインタで読む。ImGui は UI 構築
  (コンソール実行を含む)自体が `DrawWindow` の中で走る。二重バッファ化と、UI 構築のゲーム側への移動が要る。
- パスが構築時に直接読む CVar。screenshot / capture 要求のキュー。
- PostRender の readback 消費(ピック等)は描画側 → ゲーム側の結果キューにする。

## 7-3. 残計画の精査: 公開されている AAA の構成 / O3DE との比較(2026-09-20)

対象 = §7-2 の「残り」(ViewHistory・UI 二重バッファ・readback 結果キュー)と、GT/RT overlap 段
(consumer の RenderThread 移設・RHI オーナースレッド移管・CPU リソースの退役順)。
AAA 側の根拠は公開講演/公開ドキュメントの粒度に限る(Destiny の multithreaded rendering〔GDC 2015〕、
Naughty Dog の fiber ジョブ+フレーム単位パイプライン〔GDC 2015〕、game / render / RHI の 3 段構成の公開解説)。

**読み方の注意**: 描画データの分離 / 差分更新か毎フレーム抽出か / ジョブ化 / GPU 駆動 / フレームの重ね方 は**別々の設計軸**で、
公開事例は軸ごとに選択が割れている(例: Naughty Dog の資料はカメラ・スキニング行列・描画メッシュ一覧を毎フレーム別構造体へ
コピーする構成で、保持型+差分更新ではない)。「業界はこの形に収束している」「この方式が新しい世代」という一般化は
この根拠からはできない。以下は「Zen の選択と同じ選択をしている公開事例がある」という対応表であって、優劣の主張ではない。
Zen がこの設計を採る理由は別に立つ: (1) World / Component を描画から切り離したまま保てる(結線層に依存が集まる)、
(2) WorldPartition のセル投入と同じ受け渡し境界を使える(§4 / §5)、(3) 同スレッドで先に検証できる順序で段階導入できる。

### Zen の選択と同じ選択をしている公開事例

| 公開事例に見られる選択(全事例に共通ではない) | Zen |
|---|---|
| sim → **extract(同期点)** → prepare → submit。描画は extract で確定したデータだけを読む | §7-1 の SyncWindow / Frozen、§7-2 の CapturedView・PublishFrame・GizmoDrawState |
| 保持型の描画シーン+差分更新(全量コピーしない) | RenderScene + binder の mark → flush |
| フレーム単位の入力パケット(視点・設定・時刻を値で持つ) | `ViewportContext::CapturedView`(今は viewport ごと。overlap 段でフレーム単位の 1 構造体へ束ねる) |
| フレーム末の後始末と CPU 資源の退役は描画側の進行に紐づく | `RenderSystem::EndRenderFrame` |
| 描画 → ゲームの結果は遅延キュー(readback) | 計画にあり(ピック/capture)。現状は GT が pipeline を直接 poll |
| UI はゲーム側で構築し、描画データだけ渡す | 計画にあり(ImGui は draw data の複製、ゲーム UI は DrawList の二重バッファ) |

### 計画に欠けているもの(overlap 段に入る前に決める)

1. **フレーム番号の分離**。今は `_frameCount` 1 本を GT(tick・CapturedView)、描画(view.FrameIndex・履歴パリティ)、
   RHI(`Device::FrameCount`・transient リング・`GpuUploadArray` の回収判定)が共有している。overlap すると
   「sim フレーム N+1」と「描画フレーム N」が同時に存在する = sim 番号 / 描画番号を別の値にし、どの消費者が
   どちらを読むかを決める。`Device::BeginFrame/EndFrame` は今 EngineLoop(GT)が呼んでいる → 描画側へ移す。
2. **GpuUploadManager の所有**。`GetUploads().Flush()` は EngineLoop(extract の末尾)と `UiRenderer::DrawWindow`
   (グラフ構築後)の 2 か所から呼ばれ、積む側も結線層(GT)と feature(描画)の両方。overlap では同一インスタンスを
   2 スレッドが触る。GT 用と描画用に分けるか、GT 側は「所有 payload を packet に載せるだけ」にして GPU 転送は描画側に寄せる(§4-4)。
3. **リソース生成スレッドの単一化はストリーミングの律速になる**。`AssertResourceOwnerThread` の契約のまま所有を RT へ移すと、
   テクスチャ/メッシュの生成が全部 RT に乗る。公開されている大規模タイトルは、ロード/ストリーミング側のスレッドから GPU 資源を
   生成できる(または専用のコピーキュー+生成スレッドを持つ)。選択肢は (a) 生成は RT のまま・1 フレームの生成予算を設ける
   (WorldPartition §5 の「RT 登録予算」と同じ枠)、(b) handle pool を再配置しない構造(チャンク式)へ変えて複数スレッド生成を許す。
   どちらを取るかで §5 のセル準備の設計が変わる。先回りの同期プリミティブ追加ではなく、契約の選択として決める。
4. **フラッシュ(バリア)プリミティブ**。scene/World の破棄(play 終了・プレビュー閉鎖)、swapchain リサイズ、
   パイプライン再構築、シャットダウンは「描画側が手持ちのフレームを処理し終えるまで GT が待つ」操作が要る。
   今は単一スレッドなので `WaitIdle`(GPU)だけで足りているが、overlap では CPU 側の待ち(RT のキューが空になるまで)が別に必要。
   `RenderSceneBinder::Reset` / `*Immediate` 破棄の窓外書き込み(§7-1)はこのバリアの内側へ入れる。
5. **GT が描画側オブジェクトを直接触る経路の棚卸し**。`FindViewportPipeline` → `RequestPick` / `TryConsumePick`、
   `RequestScreenshot` / `RequestViewportCapture` / `TryTakeViewportCapture`、`TerrainEditSession` の Readback 系、
   プレビューの `TryGetMeshStats`。要求はフレーム入力へ、結果は結果キューへ寄せ、GT が RT 所有物のメソッドを呼ばない規約にする。
6. **フレーム先行の上限と入力遅延**。GT が RT より先行できるのは 1 フレームまで(有限キュー。§4-6)。overlap は入力→表示の
   遅延を最大 1 フレーム増やすので、入力サンプリングを extract の直前へ寄せられるか確認する(今は FrameBegin)。
7. **単一スレッド実行へ戻すスイッチ**。`task.SingleThreaded` と同じ位置づけで、RT を使わず同一スレッドで packet を即時適用する
   モードを恒久的に残す(競合の切り分け・決定的再現・CI)。§4 末尾の「最初は同じスレッドで即時適用」をそのままモードとして残せばよい。
8. **extract の並列化**。Destiny 型は extract の間 sim を止めて全コアで抽出する。Zen の flush は entity ごとの `SyncEntity` を
   単一スレッドで回すので、セル一括投入(§5/§6)の規模では同期点が伸びる。ただし**今の binder は読み取り専用の抽出ではない**
   (`StaticMeshBinder::Sync` で確認): (a) コンポーネントへの書き戻し(`component.SetMesh` = 変更マークも積む)、
   (b) GPU 資産の解決(`bridge.ResolveMesh` = miss なら GPU 生成+アップロード)、(c) 描画ハンドルの即時取得
   (`AcquireMesh` の返値を binding に保持)+ピッキング ID の採番、を同じ関数の中で行う。並列化の前に、この 3 つを
   抽出から切り離す必要がある(下の「実装計画」の段 1)。
   また GPU 駆動経路があっても、`MeshFeature::CollectDrawPackets` は view ごとに全インスタンスのポインタ配列を作って
   全走査する(メッシュレット経路が描くインスタンスも走査は通る)。CPU 側の収集コストは残っている。

### 1・2・5 の実施状況(2026-09-20。スレッドは増やしていない)

**1. フレーム番号の分離 / フレームの括りの所有** — `RenderSystem::BeginRenderFrame` / `EndRenderFrame` が描画フレームを所有する:
`Device::BeginFrame/EndFrame`、アップロードページの回収、**描画フレーム番号**(`RenderFrameIndex()`)の前進。EngineLoop は Device を
直接進めない。番号は 2 系統 = sim(`EngineLoop::_frameCount`。`TickInfo::frameNumber`・`--*-frame` の自動化)と描画
(`ViewportContext::SetFrameCount` → `CapturedView.frameCount` → `view.FrameIndex`、binder の `BeginFrame`、readback リング)。
描画を発行しなかった tick では描画番号は進まない。`EndRenderFrame` は描画側(`UiRenderer::EndFrame`)が呼び、描画を 1 度も
発行しなかった tick だけ EngineLoop が後始末として閉じる。
*残り*: `BeginRenderFrame` の位置は暫定で tick の先頭。同期点の先頭へ移す前提は、同期点より前にゲーム側が GPU 作業を直接発行する
経路(下の 5 の地形ツール)がバリア経由になること — それらは今、この括りの内側で走ることに依存している(transient リングの寿命)。

**2. GpuUploadManager の所有** — 2 インスタンスには分けず、**位相で分ける**契約にした(`GpuUploadManager.h`)。描画側は描画中、
ゲーム側は描画が走っていない間(同期点かバリアの中)だけ触れる。同期点方式(描画は同期点の間は止まっている)と整合し、
両方の位相から同じ参照で積む feature(Skinning / Terrain)の結線を二重化せずに済む。回収(`RetireCompleted`)は描画フレームの
括りへ移動。契約から外れるゲーム側の利用は、GPU 実体の生成箇所(`RenderMeshSystem` / `RenderTextureSystem` /
`RenderTerrainSystem` の miss 経路)に置いた `RenderSceneWriteGate::NoteSharedServiceUse` が数える(描画側からも正当に呼ばれ得るので
assert はしない)。実測(Sponza + play/stop): レベルロード・play 開始の生成は全部同期点の中。窓外は起動時の
フォールバックテクスチャ 1 件だけ(初期化 = バリア相当)。

**5. ゲーム側が描画側の所有物を直接触る経路**

| 経路 | 対応 |
|---|---|
| GPU ピック(`FindViewportPipeline` → `RequestPick` / `TryConsumePick`) | (2026-11-15: 要求と結果の置き場は `ViewportContext` + `FrameResults` へ移した = §7-5。以下は移す前の記録)**受け渡し口へ移行**: `RenderSystem::RequestPick(viewportId,x,y)` → 描画側が viewport を描く直前に引き取る(`DispatchViewportRequests`)。結果は `BeginRenderFrame` が全パイプラインから回収 → `TryTakePickResult`。遅延は従来と同じ(要求から `MaxFramesInFlight` フレーム)。ゲーム側は `RenderPipeline` を呼ばない |
| viewport capture(`TryTakeViewportCapture` が Device のフェンス照会・mapped 読み・バッファ破棄をしていた) | (2026-11-15: 同上。以下は移す前の記録)**完成品の棚へ移行**: 描画側(`UiRenderer::BeginFrame/EndFrame`)が回収して写し取り、ゲーム側は取り出すだけ。要求(`RequestViewportCapture` / `RequestScreenshot`)は元から値を積むだけ |
| パイプライン / ViewState の破棄(`DestroyViewportPipeline` / `DestroyViewState`) | 寿命操作。ゲートで計数(描画中は assert)。バリアの内側へ入れる対象 |
| 地形ツールの即時 GPU 実行(`TerrainEditSession::ReadbackTexture`、`TerrainErosionBake::Begin` / `EnsureReadback`) | ゲーム側が GPU 作業を発行して CPU で待つ。ゲートで計数(描画中は assert)。バリアの内側で行う操作として残す |
| パイプライン / ViewState の生成(`GetOrCreate*` を viewport の所有者が呼ぶ) | 未対応。描画側(`RenderViewport`)も同じ関数で遅延生成するので gate を置けない。生成要求を入力へ載せる形にする |
| `RebuildStalePipelines`(プラグインの load/unload) | 未対応。`WaitIdle` 前提の稀な操作 = バリア操作 |

### 「RenderThread / RHIThread」という固定スレッドにするか(方針: しない)

game → render → RHI の固定スレッド 3 段は、API が単一スレッド前提(即時コンテキスト)でドライバ変換が重かった世代に、
段を別コアへ逃がすための形。D3D12 / Vulkan ではコマンド記録にスレッド親和性が無く、並列化は「ジョブで並列記録 → 1 回 Submit」で
得られる(Zen は実装済み)。Zen にとって固定スレッドに残る主な利得は **フレームの重ね(sim N+1 ∥ 描画 N)**で、それは固定スレッドで
なくても得られる(スレッドローカル状態を前提にできる単純さ等、固定スレッドの利点が他に無いという意味ではない。Zen の条件での判断)。

固定スレッドの代償: (1) 段数ぶんの遅延が構造に固定される、(2) 律速でない段のコアが遊ぶ(GPU 律速なら描画スレッドは待つだけ)、
(3) 「この処理はスレッド X でしか呼べない」制約がコード全体へ広がり、クロージャ投函と寿命管理(代理オブジェクト・遅延破棄)が増える。
公開事例でも、固定の描画スレッドを持たず**フレームをジョブグラフの段として流す**構成がある(Naughty Dog のフレーム単位
パイプライン、Destiny の extract/prepare/submit ジョブ)。

Zen の方針:

- 所有権は **スレッドではなく位相**で表す(§7-1 の SyncWindow / Frozen が既にそう)。「描画フレーム N」は extract 後に起動する
  **直列のタスク連鎖**(グラフ構築 → 並列記録 fork-join → Submit)で、同時に走る描画フレームは 1 本だけ。GT は連鎖の完了を
  次の extract の手前で待つ(= 先行 1 フレームの上限。これは遅延と単純さを優先した **Zen の選択**で、業界の定数ではない)。
  固定 OS スレッドは要らない。
- `AssertResourceOwnerThread` は「生成したスレッド ID」ではなく「描画フレーム連鎖の中(または初期化/バリア中)」を検査する形へ変える
  (連鎖は直列なので handle pool の単一 writer 性は保たれる。上の 3 の選択肢 (a) と両立)。
- **ブロックする呼び出しだけ専用スレッドへ隔離する**: frame latency ゲートの待ちと `Present`(計測で 2〜5 ms)。計算ではなく待ちなので
  ジョブワーカーを占有させない(§8 の blocking executor と同じ理由)。O3DE の `RHI::CommandQueue` スレッドがこの形。
- OS メッセージポンプはウィンドウを作ったスレッド(メイン)に残す。
- `TaskExecutionTarget::RenderThread / RhiThread`(列挙値のみ・未使用)はこの方針なら不要。使い始める前に削る。

以下、本節で「RenderThread」と書いている箇所は「描画フレームのタスク連鎖(+提出/Present スレッド)」と読み替える。

### コマンド変換のための 3 段目は要らない

公開されている構成には描画段の後ろに API 変換専用の段を持つものがある。Zen は D3D12 の並列コマンド記録が既にあり、
提出は 1 回の `Submit(Span)` なので、変換のために段を分ける利得は無い。分ける価値があるのは上記の「待ち」
(`stats.FramePhases` の RenderWait)だけで、それは提出/Present スレッドが受け持つ。

### O3DE(Atom)との比較

確認元 = `E:\o3de`(RPISystem.cpp / Scene.cpp / RHI FrameScheduler.cpp / RHI CommandQueue.cpp / DX12 CommandQueue.cpp)。

| 観点 | O3DE(Atom) | Zen(現状) | Zen(計画) |
|---|---|---|---|
| 描画専用スレッド | **無い**。メインスレッドが `SimulationTick` → `RenderTick` を連続実行 | 無い(同型) | RenderThread を持つ |
| sim と描画のフレーム重ね | しない | しない | する(1 フレーム先行) |
| フレーム内並列 | FeatureProcessor の Simulate を TaskGraph/Job で非同期起動し `PrepareRender` 冒頭で join。収集もジョブ。FrameScheduler が Execute グループを並列記録 | concurrent tick / 収集チャンク並列 / セグメント並列記録(同型) | 同左 |
| 提出 | `RHI::CommandQueue` が**専用スレッド**で ExecuteWork と Present を処理 | メインスレッドが Submit / Present | RenderThread が Submit / Present |
| ゲーム → 描画の書き込み | コンポーネントがメインスレッドから FeatureProcessor の API を直接呼ぶ(`MeshComponentController` → `SetTransform` / `AcquireMesh`)。安全を作っているのはジョブの依存関係と完了待ち(`Scene::Simulate` / `PrepareRender` 冒頭の join)+書き込み規約で、`TransformServiceFeatureProcessor::m_isWriteable` のようなフラグは**違反の検出**(`AZ_Error`)であって防止ではない | **同期点に限定**(§7-1。描画中は assert = これも検出であって防止ではない) | packet 化 |
| 描画入力 | View / ViewportContext をメインスレッドが直接更新 | 同期点で値コピー(§7-2) | フレーム単位の packet |
| GPU 資源の遅延解放 | フレーム遅延のコレクタ | fence ベース+`EndRenderFrame` | 同左+CPU 借用参照の退役 |

読み取れること:

- 今の Zen のスレッド構成は O3DE と近い(メインスレッド駆動+fork-join+並列記録)。確認した範囲で目立つ違いは提出スレッドの有無。
- 確認した範囲での主な違いは**抽出の担い手**(O3DE = コンポーネント自身が描画 API を呼ぶ / Zen = 結線層が同期点で写す)。
  ほかに更新の粒度、資産解決の場所、寿命管理、適用側の所有権も比較軸になるが、そこまでは突き合わせていない。
  どちらが新しい/優れているという話ではない。
- O3DE は sim と描画のフレームを重ねない構成なので、重ねる段の設計(所有 packet・寿命・フラッシュ)の直接の手本は O3DE の外にある。
  参考になるのは Simulate を早めに非同期起動して描画準備の直前で join する形(Zen の concurrent tick と同じ発想)と、提出スレッド。

### ゲートと §7-2 のスナップショットが保証していること / していないこと

- `RenderSceneWriteGate` は**既存の実行順序を検査する契約**で、排他ではない。「書いてはいけない期間を表現した」ことと
  「並行実行時に書き込みが起きないことを保証した」ことは別。並行実行の安全は、描画タスク連鎖の完了待ち(同期点の手前で GT が待つ)と
  受け渡しデータの所有権で作る。ゲートはその規約の違反を見つける道具として残る。
- §7-2 のスナップショットは「**内容が同期点で確定する**」ことは満たすが、「**消費完了まで生存する**」ことは満たしていない。
  どれも同じ場所を次の同期点で上書きする: `ViewportContext::_capturedView`(次の `CaptureView`)、
  `DebugDrawQueue::_published`(次の `PublishFrame` の swap)、`TransformGizmo::_drawState`、そしてスキニング
  (`SkinningFeature::SetPalette` は描画側の常駐配列 `_palettes` をその場で上書きし、ping-pong の flip と量子化窓も
  インスタンスを直接書き換える = そもそも packet ではなく、ゲーム側による描画側状態の直接変更)。
  「描画フレーム N が終わるまで次の同期点に入らない」排他の下でだけ成立する。所有 packet へ進む段で、これらは
  描画フレームが所有するデータ(packet に載せるか、描画側が適用するコマンド)へ移す。

### 実装計画(overlap 段の前にやること)

順序 = §4 末尾の「最初は packet を同じスレッドで即時適用」。各段は単一スレッドのまま検証できる。

1. **binder の出力を所有 packet にする(同スレッドで生成 → 即適用)**。binder は World / Component を読んで
   Upsert / Transform / Remove / Palette 等の所有データを出すだけにし、producer 側の ID(index+generation)だけを持つ。
   描画側の対応表が ID → `MeshHandle` 等を解決する。今 `Sync` の中にある 3 つの副作用を切り分ける:
   コンポーネントへの書き戻し(解決済み Resource の差し替え)は結線より前のゲーム側の段へ、GPU 資産の解決は適用側へ、
   ハンドル取得とピッキング ID の対応は適用側の対応表へ。
2. **完了基準 = 適用側が World / Component / ResourceManager を読まずに、packet と描画側の状態だけで完結する**。
   これが満たせれば並行実行へ進むための境界が具体的になる(満たせない箇所が、そのまま残作業の一覧になる)。
3. **同スレッドのまま寿命と順序を検証する**: 資産の寿命(packet が参照する資産世代が適用・描画完了まで生きる)、
   生成 → 更新 → 削除の順序と再利用 ID への遅着更新、カメラ・スキニング等の入力が packet 所有になっていること(上の節)。
   §7 末尾の完了条件(適用を意図的に遅らせて move / remove / hot reload / World 破棄)をここで回す。
4. その後に、描画タスク連鎖との並行実行(バリア = 欠けているものの 4、先行上限 = 6、単一スレッドへ戻すスイッチ = 7)。

## 7-4. binder の棚卸し(2026-09-21。所有 packet 化の入力)

確認方法 = `RenderIntegration/Private/Binders/*.cpp` の全 binder について `Sync` / `BeginFrame` / 選択系を通読
(Biome / PlacedInstances / FoliageScatter は `Sync` 本体と共有ヘルパ、Volume のうち Fog/Probe は grep のみ)。
**ここに書くのは今のコードの事実**。packet の語彙は下の「案」に分けてある。

### binder が `Sync` の中でしていること

凡例: **W** = Component への書き戻し / **R** = ResourceManager から正本を引く / **G** = bridge で GPU 実体・結線を解決
(miss なら GPU 生成+アップロード)/ **H** = feature ハンドルの即時取得と保持 / **Q** = 描画側の状態を読んで分岐 /
**X** = 他 entity を走査。

| binder(component) | W | R | G | H | Q | X | 描画側へ渡しているもの |
|---|---|---|---|---|---|---|---|
| Light(Point / Spot / Directional) | – | – | – | ✓ | – | – | 値だけの GPU レコード(`GpuPointLight` 等)+ castShadows |
| SkyAtmosphere / VolumetricCloud / VolumetricFog(大域) | – | – | – | –(単一レコード) | – | – | 値だけの params(`SetParameters` / `ClearParameters`) |
| FogVolume / ReflectionProbe | – | – | – | ✓ | – | – | 値だけの desc(grep 確認のみ) |
| Decal | ✓ `SetAlbedo/Normal/Orm` | ✓ | ✓ `ResolveTexture` → SRV | ✓ | – | – | 値の desc + **解決済み SRV index** ×3 |
| StaticMesh | ✓ `SetMesh` | ✓(mesh + slot material) | ✓ `ResolveMesh` / `ResolveMaterial` | ✓ + ピッキング ID 採番 | – | – | **`StaticMeshRenderResource` の生ポインタ** + `MeshMaterialBinding`(PSO ハンドル・param offset)+ transform |
| SkinnedMesh | ✓ `SetMesh` | ✓ | ✓ `ResolveSkinnedMesh` / material | ✓ ×2(mesh + skinning)+ ピッキング ID | ✓ `GetInstance`(source 比較) | – | 同上 + `SkinnedMeshRenderResource*` |
| Terrain | ✓ `SetTerrain` | ✓ | ✓ `ResolveTerrain` | ✓ + ピッキング ID | ✓ `GetInstance`(資産差し替え判定) | – | **`TerrainRenderResource` の参照** + transform + LOD 係数 |
| Ocean | ✓ `component.Material() = fresh`(**セッターを通さない直書き** = 変更マークが積まれない) | ✓ | ✓ `ResolveMaterial`(water PSO / param offset) | ✓ + ピッキング ID | ✓ `GetInstance` | – | 値の settings(解決済み PSO ハンドル入り)+ transform |
| FoliageScatter / FoliagePainted | ✓ `SetMesh` / `SetDensityMap` | ✓ | ✓ mesh / material / texture / **terrain の WorldData** | ✓ | ✓ `TryUpdateInPlace` の成否で Release→Acquire を分岐 | ✓ `FindTerrain` = World の全 entity を走査して最初の TerrainComponent を探し、その world transform も合成 | `FoliageScatterDesc`(値 + `StaticMeshRenderResource*` + SRV 群 + CPU 配列) |
| PlacedInstances | ✓ `SetPlaced` | ✓(placed + 型ごとの mesh) | ✓ | ✓ **1 component → N 範囲**(型の数) | ✓ `TryUpdateInPlace` | ✓(地形) | 同上(`placedRecords` 等の大きい CPU 配列を desc が値で持つ) |
| BiomeRuntime | ✓ `SetBiome` | ✓(biome + 種ごとの mesh) | ✓ mesh / material / terrain | ✓ **1 component → N 範囲**(レイヤ×種。並び位置で前回範囲を引き継ぐ)+ ピッキング ID | ✓ `TryUpdateInPlace` | ✓ `FindTerrain` | 同上(viability 命令列・曲線を desc が値で持つ) |

`BeginFrame` を持つのは SkinnedMesh だけ: `ISkinnedPoseSource`(ゲーム側)から palette / swept 境界を引き、LOD を選び、
`SetPalette` / `SetFrameBounds` / `SetLod` / `SetMesh` / `SetSkinnedFrameState` で**描画側の常駐状態をその場で書き換える**。
途中で `GetInstance` / `GetFrameState` として描画側の状態も読む(ping-pong の cur/prev SRV を MeshFeature へ中継するため)。

core(`RenderSceneBinder`)側: エディタアイコンの Acquire / Update / Release とピッキング ID、選択フラグの配布(`SetSelected`)。

### 棚卸しから分かること(事実)

1. **値だけで済む binder は少数**(Light、大域の Atmosphere / Cloud / Fog、FogVolume / Probe)。これらは今の desc がそのまま packet の中身になる。
2. 資産を参照する binder は全部、同じ 4 手順を `Sync` の中で直列に行う: 正本を引く(R)→ 差し替わっていれば Component へ書き戻す(W)→
   GPU 実体を解決する(G)→ その**生ポインタ / SRV index / PSO ハンドル**を feature へ渡す。描画側へ渡るのは
   「資産の ID」ではなく「解決済みの描画側実体への参照」。
3. **W の理由は 1 つ**: reload 追従(正本が差し替わったら Component の `TResourcePtr` を新世代へ向け直す)。描画の都合ではなく
   ゲーム側の資産参照の鮮度の問題で、結線の中でやる必然は無い(Ocean だけセッターを通さず直書きしている)。
4. **Q は 2 種類**ある: (a) 「前回と同じ実体か」の判定(`GetInstance` の `terrain` / `source` 比較)、(b) 描画側の都合で決まる
   更新可否(`TryUpdateInPlace` = 範囲の形が同じなら定数だけ差し替え)。(a) は binding 側に前回の資産世代を持てば読まずに済む。
   (b) は適用側の内部判断にできる(binder は「この desc にしたい」とだけ言う)。
5. **X(`FindTerrain`)は `Sync` のたびに World 全走査**。地形に乗る散布が多いと同期点のコストに直結する。抽出の並列化以前に、
   「この World の地形」は core が同期点ごとに 1 回解決して `EntityRenderState` 相当で配る形にできる。
6. **1 component → N 描画物**(PlacedInstances / Biome)。packet の対応表は「component → 1 ハンドル」ではなく
   「producer の ID(component + 連番)→ 描画物」で持つ必要がある。
7. スキニングの per-frame 入力は packet ではなく直接変更(§7-3 の「保証していること / していないこと」)。

### 段 1 の実装(2026-09-22): ライトの所有 packet 経路

- Renderer: `RenderSceneUpdate.h`(`RenderObjectId{index, generation}` / 種類ごとの状態 `PointLightState` / `SpotLightState` / `DirectionalLightState`
  (= ID + GPU レコード + castShadows。適用側は「無ければ作り、あれば置き換える」)/
  `RenderSceneUpdate{sequence, sceneEpoch, removes, pointLights, spotLights, directionalLights}`(種類ごとの配列。`removes` は ID の配列)/ `RenderSceneUpdateResult{sequence, rejected, unresolved}`)、
  `RenderSceneApplier`(RenderScene が所有。`RenderScene::Applier()` / `Epoch()`)。**適用側は `ZnEngine/` を include しない**。
- RenderIntegration: `RenderObjectIdAllocator`(core が所有。`RenderBindContext::objectIds` / `update` で binder へ)。
  `RenderSceneBinder::ApplyPendingUpdate` が同期点の末尾(`FlushChangedEntities`)・即時解放の直後(`OnEntityDestroyed` /
  `OnComponentRemoving`)・`Reset`・dtor で packet を適用側(当時は `RenderSceneApplier`。今は `RenderScene::ApplyUpdate`。§7-6)へ渡し、台帳の同期点を締める。
- `LightRenderBinder` は feature を呼ばず、種類ごとの状態と外す ID を積むだけ。持つのは `RenderObjectId` のみ。
- レビュー指摘(2026-09-21)への対応: **削除順序** = 適用順 removes → upserts 固定+解放 index は次の同期点まで保留(同 packet 内で
  再利用しない)。**scene 寿命** = `sceneEpoch` 不一致は丸ごと rejected。**sequence** = 正規 producer は単調増加(逆行は assert)、
  0 は「順序主張なし」(テスト/ツール)。lease / 解決失敗時のハンドル解放 / 材質 3 段 / unresolved の帰還は**資産系の段で**
  (ライトには資産が無い)。
- 検証: RenderIntegrationTests 16 件(新規 `LightPacketsApplyThroughSceneApplier` = 同 tick の Remove→再 Upsert・旧世代への遅着・
  世代不一致の棄却・Reset)。Sponza play/stop の Debug 実行で assert 0・絵は変更前と同一(目視)。

### packet の語彙(案。ライト以外は未実装)

producer 側 ID = `RenderObjectId { uint32 index; uint32 generation; }`(binder が採番。描画側の対応表が feature ハンドルへ解決)。
1 component が複数持てる。資産は **ID + 世代**で指し、GPU 実体への解決は適用側が行う(R は抽出側、G は適用側)。

| packet | 中身 | 今のどれに当たるか |
|---|---|---|
| `Upsert<Kind>`(Light / Decal / FogVolume / Probe / Mesh / SkinnedMesh / Terrain / Ocean / Scatter) | `RenderObjectId` + kind 別の**値 desc** + 資産参照(`{Guid, generation}` の列。mesh・slot material・texture・terrain)+ ピッキング ID + 選択フラグ | `Acquire*` / `Update*` / `SetMesh` / `TryUpdateInPlace`(新規か更新か、その場更新できるかは適用側が決める) |
| `SetTransform` | `RenderObjectId` + 行列 | transform だけの再同期(今は entity 全体を再導出して `Set*` し直している) |
| `Remove` | `RenderObjectId` | `Release*` |
| `SetSingleton<Kind>` / `ClearSingleton<Kind>` | 値 params | SkyAtmosphere / Cloud / 大域 Fog |
| `SkinFrame` | `RenderObjectId` + palette(所有配列)+ 境界 + LOD | SkinnedMesh の `BeginFrame` |
| `SetSelection` | `RenderObjectId` の列 | `ClearSelection` + `SetSelected` |
| `AssetRetire` | `{Guid}` | `ApplyAssetPathRegistered` の bridge `Invalidate*` |

抽出側に残るもの: World / Component の読み取り、正本の引き直しと Component への書き戻し(W。結線より前の段へ出す)、
「この World の地形」の解決(X を 1 回に)、binding(component → `RenderObjectId` 群 + 前回送った資産世代 + unresolved フラグ)。
適用側へ移るもの: G(bridge の解決)、H(feature ハンドル)、Q の (b)、ピッキング ID → `RenderObjectId` の対応。

**資産系(StaticMesh 以降)に進む前に確定する事項**(2026-09-21 レビューの 5 点を反映):

1. **資産の「指す」と「保持する」をつなぐ**: packet は ID だけでなく CPU データの保持を運ぶ。
   `RenderAssetLease{ Guid id; uint32 generation; shared_ptr<const void> keepAlive; }`。同スレッド段は `TResourcePtr` を包む。
   並行段では lease の解放を「描画フレーム完了後の結果キュー」経由でゲーム側へ戻す(ゼロ参照通知のスレッド前提を守る)。
   `keepAlive` 無しの packet は作れない(コンストラクタで要求)。これが入るまで「キューに積むだけで並行化できる」とは言わない。
2. **削除と再利用の順序**: ライト段で確定済み(removes 先・index の保留・`sceneEpoch`)。World / scene 破棄は加えて
   「キューを閉じて処理完了を待つ」バリア(§7-3 の 4)の内側でのみ行う。
3. **reload 後の解決失敗**: 現行どおり**描画ハンドルを外す**(`ReleaseMesh` して対応表を空にし unresolved へ)。旧表示の維持は
   旧世代の lease を持ち続けることとセットなので最初の版では採らない。`retiredAssets` の適用時、退役実体を参照する
   対応表の項目もその場で外す。
4. **材質は現行の 3 段を保つ**: `MeshUpsert{ mesh; overrides[slot] (optional); defaults[slot]; transform; pickingId }`。
   適用側の解決順 = overrides → defaults → fallback(`SlotMaterialResolve.cpp` をそのまま移す)。unresolved は
   「mesh か、いずれかの slot が未解決」で立て、結果にはどの資産が未解決かを含める。
5. **結果の sequence を判定に使う**: binding は `lastSentSequence` と `unresolved` を持つ。`result.sequence < lastSentSequence`
   の結果は捨てる。一致で unresolved を更新。Ready 通知が結果より先に届いたら binding をマークして次の同期点で再送し、
   その結果が返るまで unresolved は変えない(再送は新しい sequence なので古い結果は落ちる)。

そのほかの未決: ピッキング採番の置き場(抽出側に残せば `ResolvePickingId` は今のまま)、`SetTransform` を独立 packet にするときの
core の再導出粒度(細分化は資産系の後でよい)。

### 進め方(段 1 の内訳)

1. **値だけの binder から**(Light)。`RenderObjectId` と対応表、`Upsert` / `Remove` の生成 → 同スレッド即適用を通す。
   見た目と `RenderIntegrationTests` が変わらないことを確認。
2. W を結線の外へ出す(正本の引き直しを core の前段 1 か所へ。Ocean の直書きもここで解消)。
3. StaticMesh: 資産参照を `{Guid, generation}`(+同スレッド段階の lease)で運び、G / H を適用側へ。unresolved の帰還経路を作る。
4. 残りの資産系(Decal / Terrain / Ocean / SkinnedMesh / Scatter 系)。X の 1 回化、1 component → N の対応表。
5. `SkinFrame`(per-frame 入力の packet 化)。
6. 完了基準の確認 = 適用側のコードが World / Component / ResourceManager のヘッダを include せずにビルドできること。

## 7-5. Extract の基本設計の精査と、フレームパケットの設計案(2026-11-15)

状態: **精査 = 済み / 段 1 = 実装済み(下の「実装の状況」)/ 段 2 以降 = 提案**。§7-3 は公開講演を「講演の粒度」で参照していた。ここではスライド本体と
公式文書を読み直して照合した。コードの確認は 2026-11-15 の作業ツリー。

### 読んだ資料

| 資料 | 形 | この節で使ったこと |
|---|---|---|
| Destiny's Multithreaded Rendering Architecture(GDC 2015。話者ノート付きスライド全文) | [PDF](https://advances.realtimerendering.com/destiny/gdc_2015/Tatarchuk_GDC_2015__Destiny_Renderer_web.pdf) | extract / prepare / submit、フレームパケット、静的キャッシュ、可視性が抽出を決める |
| Parallelizing the Naughty Dog Engine Using Fibers(GDC 2015。スライド全文) | [PDF](http://www.swedishcoding.com/wp-content/uploads/2015/03/parallelizing_the_naughty_dog_engine_using_fibers.pdf) | フレーム単位のパイプライン、`FrameParams`、メモリの寿命 |
| Unity Rendering Engine Architecture(REAC 2021) | [PDF](https://www.enginearchitecture.org/downloads/reac2021_unity_rendering_engine_architecture.pdf) | メイン / 描画スレッド、GPU 常駐データと変更追跡 |
| Task Graph Renderer at Activision(REAC 2023)、Saber(REAC 2025) | [Saber PDF](https://enginearchitecture.org/downloads/REAC_2025_Saber.pdf) | frontend / backend の分担、インスタンスデータの分離、遅延フレーム数 |
| Epic 公式文書: Threaded Rendering / Parallel Rendering Overview / Graphics Programming Overview | [Threaded Rendering](https://dev.epicgames.com/documentation/en-us/unreal-engine/threaded-rendering-in-unreal-engine) | プロキシの所有、遅れの上限、フェンスと遅延削除(UE4 時代の記述が混じるので所有権の原則の根拠としてだけ使う) |
| Rendering Engine Architecture at Activision / Roblox(REAC 2021) | [REAC 2021](https://enginearchitecture.org/2021.html) | 写した後は不変・渡す量を減らす(Activision)。変更の無効化キュー + 全体の状態は丸ごと写す(Roblox) |
| Bitsquid: State reflection(開発ブログ) | 記事 | World ごとの型付きの変更の列をフレーム単位で渡す。描画は 1 フレームまで遅れる |
| 内製エンジンにおけるマルチスレッド設計方針のご紹介(CEDEC 2022。トイロジック) | スライド | フレームごとの入れ物・型で作る不変の FrameObject(作る → 書く → 登録で封じる)・型ごとの一覧・寿命つきアロケータ |
| rafx(Rust のレンダラ。文書) | 文書 | 機能ごとの型で具体化したフレームパケット(機能が自分の型を定義する) |
| Bevy: `ExtractSchedule` の文書、0.6 / 0.15 のリリース記事 | [ExtractSchedule](https://docs.rs/bevy_render/latest/bevy_render/struct.ExtractSchedule.html) | extract が唯一の同期点、保持型への移行 |

確かめられなかったこと: Destiny が提出中の登録 / 解除と静的キャッシュの読みをどう同期しているか(スライドに無い)。
Unity のスレッド構成の公式マニュアル(取得できず。REAC の講演で代用)。O3DE の公式文書の本文(§7-3 のローカルのソース確認は再確認していない)。
Bevy 0.15 の保持型の詳細(一部は要約経由)。

### 照合の結果: 基本の形は資料と合っている

| Zen の選択 | 同じ選択をしている資料 |
|---|---|
| 保持型の描画シーン + 変更だけ送る | UE(プロキシは描画側の所有。ゲーム側は作成後に触れない)。Unity(GPU に常駐データ + 変更の版番号で差分だけ送る)。Bevy 0.15(毎フレーム全消しをやめて保持型へ)。Saber 2025(インスタンスのデータを別の管理者へ分離) |
| 静的なデータは登録時に描画側へ写す | Destiny(登録時にキャッシュし、以後は読むだけ) |
| ゲーム側と描画側をまたぐのは同期点 1 か所 | Destiny(extract が「壁を越えてよい唯一の時」)。Bevy(extract が唯一の同期点) |
| 先行の上限を決め、追いつくまでゲーム側が待つ | UE(描画は 1〜2 フレーム遅れ。ゲームスレッドは Tick の終わりで待つ) |
| 固定の描画スレッドを作らず、ジョブの連鎖にする | Destiny、Naughty Dog |
| producer 側の ID と描画側のハンドルの対応表 | Bevy(MainEntity / RenderEntity) |
| 破棄はバリアと世代で守る | UE(フェンスと遅延削除) |

Destiny は動的データ(姿勢・スキニング)を「見えている物だけ毎フレーム取り出す」方式で、Zen は「変更を保持型シーンへ反映する」方式。
ここは違うが、UE / Unity / Bevy は Zen と同じ側。Destiny の方式は CPU の可視判定が前提なので、GPU でカリングする Zen には
そのままは合わない(この一文は考察で、資料の記述ではない)。

### 見つかった問題

**問題 1(大): フレームの入れ物が設計されていない。**

- 資料: Destiny は動的データを全部「フレームパケット」に置く(フレームごとに作り、提出後に捨てる。リングバッファから確保。
  prepare の後は書き込み禁止。view ごとの入れ物を中に持つ)。Naughty Dog は `FrameParams` を表示フレームごとに 1 つ持ち、
  全段を通す(16 個を回す。「そのフレームは完了したか」を問い合わせて、メモリの寿命をそれで決める)。導入前は
  「全員が同じ問題を別々に、しばしば間違って解いていた」。
- Zen(確認済み): 毎フレームの入力が別々の場所にある。視点・設定は `ViewportContext::_capturedView`(viewport ごと)、
  デバッグ線は scene ごとのキュー、ギズモはグローバル、スキニングは描画側の配列へ直接書き込み、ピック要求は `RenderSystem`、
  キャプチャ要求は `UiRenderer`、シーンの更新は `RenderSceneUpdate`(scene ごと。適用箇所は 5 つ = 同期点の末尾 /
  `OnEntityDestroyed` / `OnComponentRemoving` / `Reset` / デストラクタ)。§7-3 の表に「フレーム単位の 1 構造体へ束ねる」と
  あるだけで、中身・確保・完了の問い合わせは決まっていない。§7-4 の lease の返却は「描画フレーム完了後」だが、その完了を表す物が無い。

**問題 2(中。計画済み。優先度を上げる): 同期点の窓の中の仕事が重い。**

- 資料: Destiny「extract の間は sim を始められない。開発中ずっと減らし続けた、最も遅延に敏感な仕事」「extract は最小限の
  作業で写すだけ。変換は prepare で、次の sim と並行に」。Bevy「extract は並列にできない唯一の部分。計算をせず写すだけ」。
- Zen(確認済み): 窓の時間は直列のコストになる(下の「重ね方」のモデル A)。`Sync` は資産の引き直し・書き戻し・GPU 実体の生成・
  World の走査を窓の中で行う(§7-4 の表)。packet になっているのはライトだけ(`RenderSceneUpdate` の中身は `removes` と `lights`)。
- 方向は §7-4 の段 2〜4 のとおり。足すこと: 窓の所要時間に予算を置く(`stats.FramePhases` の Extract)。段 2〜4 が終わるまでは
  GPU 生成が窓に残るので、重ねても得は小さいと見積もる。

**問題 3(中): 毎フレームのスキニング入力が可視性を見ず、view を 1 つと仮定している。**

- 資料: Destiny「見えない物は何も取り出さない」。データは view ごと / フレームごと / オブジェクトごとに分けて持つ。
- Zen(確認済み): `SkinnedMeshBinder::BeginFrame` は全 binding を回してパレットと境界を作る。LOD はメインビューポートの
  カメラ 1 つ(`SkinnedLodView`)で決める。ループの中に可視判定は見当たらない。
- 段 5(`SkinFrame`)の設計に入れること: 既に計算している swept 境界で粗く判定して見えない物のパレットを飛ばす。
  LOD は全 view の最大の被覆率で決める。

**小さい点: view ごとの値が保持型シーンへ書かれる。** Destiny は view ごとのデータを view の入れ物に置く。Zen は
`PrepareViewFeatures` が view の描画の中から地形 LOD などシーン側の状態を更新する。sim と描画を重ねる妨げにはならないが、
view を並列に組む段(§7 の「必要なら後段」)で直す対象。

### 考察: Zen でフレームの入れ物が要る理由

「値が上書きされるから」ではない。§7-3 のとおり描画フレーム N が終わるまで次の同期点に入らないなら、同期点で確定した値は
描画 N の間は上書きされない。要る理由は次の 3 つ。

1. **置き場の寿命**。今のスナップショットはゲーム側のオブジェクトの中にある。`ViewportContext` は `dod::slot_map` の要素で、
   描画は `ViewportContext&` を受けて `GetCapturedView()` を読み、`History()` と寸法へ書く。sim N+1 が viewport を
   閉じると、描画 N が読んでいる置き場そのものが無くなり得る(slot_map はページ式で、足しても既存の要素は動かないが、閉じた枠は次の viewport に使い回される)。値の確定だけでは守れない。
2. **窓の外の仕事の入力**。GPU 実体の解決(§7-4 の G)を窓の外 = 描画の連鎖の先頭へ出すと、それは sim N+1 と並行に走る。
   そこで読む物は、ゲーム側の状態から切れた所有データでなければならない。
3. **完了の単位**。lease の返却、未解決の資産の帰還、ピックやキャプチャの結果は「描画フレーム N が終わった」に紐づく。
   フレームという物が無いと、機能ごとに別の完了判定を作ることになる(Naughty Dog が挙げた失敗の形)。

### 決めること: 重ね方のモデル

資料の間でも選択が割れている。**先に決める**(パケットの数と、同期点が待つ位置が変わる)。

| | モデル A: 描画 N が終わってから同期点 N+1 に入る | モデル B: 同期点 N+1 は描画 N の完了を待たない |
|---|---|---|
| 同じ選択の資料 | Bevy(extract の間はどちらの世界も止まる。描画が終わって次の extract を待つ) | UE(コマンドを積み続け、遅れが上限を超えたら待つ)。Naughty Dog(段は独立。入力は全部コピー) |
| 同期点が読んでよい物 | ゲーム側の状態と、**止まっている**描画側の状態 | ゲーム側の状態だけ |
| 生きているパケットの数 | 1 | 2(組み立て中 + 描画中) |
| フレーム周期(CPU) | max(sim, 描画) + 同期点 | max(sim + 同期点, 描画) |
| Zen の今の前提との関係 | §7-3 の方針(「次の extract の手前で待つ」)、`GpuUploadManager` の位相の契約、binder が描画側の状態を読む経路(§7-4 の Q)と**両立する** | 上の 3 つを先に全部なくす必要がある |

**勧め: A で始め、パケットは B へ移れる形(自己完結の所有データ)で作る。** A は Zen が §7-3 で既に選んでいる前提と両立し、
単一スレッドのまま検証できる。A の損は「描画の CPU 時間が sim より長いフレームでゲーム側が待つ」ことで、どの程度起きるかは
`stats.FramePhases` で測ってから判断する(未計測)。Destiny がどちらかはスライドからは断定できない(パケットは「二重バッファ」と
書かれている)。

### 入れ物の形: 資料の読み直し(2026-11-15 追記)

最初の案は「全部の入力を欄に持つ 1 つの固定 struct」だった。資料を通読し直して、次のとおり改めた。

- **どのエンジンも混成**(保持型 + 毎フレームの入力)。UE も `FScene` / プロキシは保持し、view は毎フレーム組み、ボーン行列は
  毎フレーム写す。「毎フレーム全部を渡す」エンジンは読んだ範囲に無い(Activision の backend data は描画の内部の受け渡しで、
  ゲーム側からの受け渡しではない)。違いは「どこに線を引くか」と「変更をどう届けるか」。
- **変更の届け方**: 保持型シーンへの変更は型付きの列で渡す(Bitsquid / Roblox)。Zen の `RenderSceneUpdate` がこれに当たる。
- **毎フレームの入力の形**: 機能ごとの型を、フレームの入れ物に型で置く(Destiny = 機能の種類ごとの struct、rafx = 機能の型で
  具体化、トイロジック = `CreateFrameObject<T>` → 書く → 登録で不変)。中央の 1 struct に全機能の欄を並べる形は取っていない。
- **規則**(Activision / Destiny): 写した後は変えない。渡す量は最小。extract は写すだけ(計算しない)。

**Zen の決定**: 機能ごとの固定の struct(`XxxFramePacket`)+ traits。入れ物は `FramePacketSet`。

- 型は自分の名前と範囲を宣言する(`kFramePacketName` / `kScope`。concept `FramePacketType` で縛る)。中央の enum・一覧・
  特殊化の登録は無い(機能を足すとき、入れ物のヘッダを触らない)。
- `FramePacket<T>` のように T で包む形にはしない。包んでも足せる物が無く(寿命と識別は入れ物が持つ)、名前が長くなり、
  型の中身が利用側の定義に散る。包むのは書き込みのハンドル(`FramePacketWriter<T>`)だけ。
- 範囲は 3 つ: フレームに 1 つ / viewport ごと / `RenderScene` ごと。`Create` / `Find` の引数は範囲で決まり、合わない呼び方は
  コンパイルできない。同じ型を同じキーで 2 回置くと失敗する(黙って上書きしない)。
- 作る → 書く → 登録(`Register` かスコープを抜ける)で封じる。登録前は引けない。登録後は変えられない。

### 設計: `FramePacketSet` と `XxxFramePacket`

**役割**: 描画フレーム 1 回ぶんの、ゲーム側 → 描画側の受け渡しの**唯一の入れ物**。同期点でゲーム側が組み立てて公開し、
描画の連鎖が消費し、`EndRenderFrame` の後で退役する。描画の連鎖は、これと描画側が所有する状態(`RenderScene` / `ViewState` /
パイプライン)**だけ**を読む。

**名前と置き場**: `FramePacketSet` / `XxxFramePacket`(**RenderIntegration**。`ZnRenderIntegration/FramePacket.h`。view の入力が Engine の `CameraState` を値で持ち、Renderer は Engine に依存しないため、ゲーム側と描画側の境界を持つ結線層に置く)。持ち主は `FrameHandoff`(位相と完了の連番。フレーム駆動側 = `EngineLoop` が 1 つ持つ)。既存の `RenderFrame`(パイプラインの
view 1 回ぶんの文脈)・`RenderFrameContext`(binder の `BeginFrame` の引数)と紛れるので `RenderFrame…` は使わない。

**位相**(検査は `RenderSceneWriteGate` を拡張する):

| 位相 | 誰が | できること |
|---|---|---|
| 組み立て(同期点の窓の中) | ゲーム側 | パケットへ書く。ゲーム側の状態を読む。モデル A では描画側の状態も読める |
| 公開 | ゲーム側 | 書き込みを閉じる。以後ゲーム側はパケットに触れない |
| 適用(描画の連鎖の先頭) | 描画側 | scene の更新を `RenderSceneApplier` へ流す。GPU 実体の解決。パケットは読むだけ |
| 構築・記録・提出 | 描画側 | view を組み、グラフを積んで実行する。パケットは読むだけ |
| 退役(`EndRenderFrame`) | 描画側 | `FrameResults` を確定し、パケットのメモリを捨てる |

**使い方**(ゲーム側の Camera などへのポインタは載せない。値だけ):

```cpp
// 型の定義(機能の側)
struct GizmoFramePacket final
{
	static constexpr const char8_t* kFramePacketName{ u8"GizmoFramePacket" };
	static constexpr FramePacketScope kScope{ FramePacketScope::Frame };
	GizmoDrawState state{};
};

// 組み立て(同期点の後・公開の前)
FramePacketSet& packets{ handoff.BeginBuild(simFrame, timeSeconds, deltaSeconds) };
{
	FramePacketWriter<ViewFramePacket> view{ packets.Create<ViewFramePacket>(viewportId) };
	view->outputWidth = width;   // 書けるのはここだけ
}                                // スコープを抜けると登録 = 以後は不変
packets.Create<GizmoFramePacket>()->state = gizmoState;
handoff.Publish();

// 描画側(読むだけ。無ければ null = その入力はこのフレームに無い)
const ViewFramePacket* view{ packets.Find<ViewFramePacket>(viewportId) };
const DebugLinesFramePacket* lines{ packets.Find<DebugLinesFramePacket>(scene) };
for (const ViewFramePacket& v : packets.All<ViewFramePacket>()) { … }
```

**今ある型**:

| 型 | 範囲 | 種類 | 中身 |
|---|---|---|---|
| `ViewFramePacket` | view | 入力 | viewport・出力の寸法・視点・scene と世代・フレーム番号・時刻・設定・履歴の世代 |
| `PostProcessFramePacket` | view | 入力 | ポストプロセスの基底(基底を持つ view に**毎フレーム**、持ち主の今の値の写しを置く。描画側は持ち越さない) |
| `DebugLinesFramePacket` | scene | 入力 | デバッグ線の写し |
| `GizmoFramePacket` | フレーム | 入力 | ギズモの見た目の写し |
| `SkinFramePacket` | scene | 入力 | スキニングの今フレームの値(LOD・ポーズの有無とパレット・量子化窓・境界。`SkinFrameUpdate`) |
| `GameUiFramePacket`(Ui モジュール) | window | 入力 | ゲーム UI の描画データ(DrawList の 4 つの配列の写し・倍率・原点) |
| `SceneUpdateFramePacket` | scene | 変更 | 保持型シーンへの変更(`RenderSceneUpdate`。いまはライトと解放) |
| `UiFontAtlasFramePacket`(Ui モジュール) | フレーム | 変更 | ゲーム UI のフォントアトラスの変わったページの画素(**変わったフレームだけ**) |
| `PickRequestFramePacket` | view | 要求 | ピックの座標(ある = 要求あり) |
| `CaptureRequestFramePacket` | view | 要求 | view の絵の読み戻しの要求(ある = 要求あり) |

範囲は 4 つ: フレームに 1 つ / viewport ごと / `RenderScene` ごと / ウィンドウごと。キーは次のとおり(2026-11-15 に scene をアドレスから世代へ変えた)。

| 範囲 | キー | 取り違えへの備え |
|---|---|---|
| viewport ごと | `ViewportId`(世代つきのハンドル) | 閉じた viewport の枠を使い回しても別の id |
| scene ごと | `FrameSceneKey`(`RenderScene::Epoch`。プロセス内で一意) | 破棄された scene と同じアドレスに別の scene が作られても別のキー。描画側は `ViewFramePacket::sceneEpoch` から作る(ポインタを読まない) |
| ウィンドウごと | `FrameWindowKey`(ウィンドウのアドレス。描画側は比べるだけ) | **備えなし**(ウィンドウに id が無い)。モデル A では公開から退役の間にウィンドウの生成・破棄が挟まらないので起きない。重ねる段で id を持たせる |

残した形と理由:

- `PostProcessFramePacket` は `ViewFramePacket` の欄にしない。`PostProcessSnapshot` は作った時点で全 slot の値を確保する(ヒープ)ので、
  欄にすると基底を持たない view でも毎フレーム確保が走る。「無い = 基底なし」を、置かないことで表す。
- `GizmoFramePacket` はフレームに 1 つ。ギズモは「エディタの選択」に 1 つの物で、view や scene の物ではない。どの view に描くかは
  view の側(パイプラインの `desc.showGizmo`)が決める。
- `ViewportContext` が指す物(scene・視点の client・ポストプロセスの基底)は、どれも所有しない参照: 持ち主が viewport より長く生かす
  (持ち主のデストラクタは先に viewport を消す)。基底を一時 `shared_ptr` にしたが、ほかの 2 つと揃えて戻した。
  視点は viewport が持たない(2026-11-15): `ViewportContext::SetViewClient` で「視点を答える client」を覚え、`ExtractFrame` が
  その client に視点(`Camera`)とカメラカットの番号(`CameraCutSerial`)を同じ時点で聞いて `ViewFramePacket` へ写す
  (番号は既存の `ConsumeCameraCut` へ渡す)。以前は client の `CameraState` へのポインタを viewport に覚えさせ(`SetCamera`)、カメラカットだけ別のループで
  client に聞いていた。視点の持ち主は client のまま(UE の viewport client と同じ側)。client を viewport より長く生かす約束は残る
  (持ち主は先に viewport を消す)。
- **向きの原則(種類ごと)**: 変更(保持型の状態)= ゲーム側が変わった物だけ push する(費用が変更の数で済む)。
  入力(毎フレームの値)= Extract が持ち主から pull する(中継の写しを置かない。写し忘れ・古い写しが起きない)。
  要求(1 回きり)= 置き場へ push する(後から聞ける相手がいない)。入力を中継の棚へ push する形(取り出したら消える)は取らない。

**種類(`FramePacketKind`。型が `kKind` で宣言する。2026-11-15 追加)**。物の性質で決める(渡し方の都合で決めない)。

| 種類 | 契約 | 入れ物の検査 |
|---|---|---|
| 入力(`Input`) | そのフレームの値そのもの。真実はゲーム側にあり、毎フレーム今の値を置く。1 フレーム届かなくても、次の入力だけで正しい状態になる | なし |
| 変更(`Change`) | 描画側が保持している状態(保持型シーン・GPU の資源)への変更。ちょうど 1 回、置いた順に適用する | 適用した側が `FramePacketSet::MarkApplied` で印を付ける。印の無い変更を残して `FrameHandoff::Retire` したら止める(`UnappliedChangeCount`) |
| 要求(`Request`) | 1 回だけの依頼。結果は別の道で戻る。描けなかったフレームでは落ちてよい | なし |

- 見分け方: 「描画側が、その値から作った物をフレームをまたいで持ち続け、次の入力だけでは元に戻せないか」。はい = 変更。
  入力が大きいことは変更にする理由にしない(重さは受け渡しの内側で減らす)。
- 変更を入力と同じ入れ物に載せるのは、最終形(モデル B = 描画側がフレームの頭で適用する)でも同じ: フレーム N の変更と入力が一緒に届き、
  描画側が「変更を適用 → 入力を読んで描く」の順で処理する。いま `ExtractFrame` が公開の直後に自分で適用しているのは、モデル A の間の形。
- 結線層が同期点の中で Feature を直接書いている種類(メッシュ・マテリアル・テクスチャ・地形など)は、変更の列へまだ移していない物
  (§7-4 の段 2〜4。モデル B へ進む条件)。
- 描かずに終わるフレーム(終了要求で `UiApplication::Tick` が早期 return・終了時に持ち越していた分)は、`Retire` ではなく
  `FrameHandoff::Discard`(検査なし・完了の連番を進めない)。描画側で適用する変更(フォントアトラス)が未適用のまま残るため。

これから足す型(案): ImGui の描画データ(window。構築をゲーム側へ移した後)、資産系(メッシュ・マテリアルなど。保持型シーンへの変更の側)。

**要求と結果の置き場(2026-11-15 に揃えた)**。要求は「ゲーム側 → 描画側」、結果は「描画側 → ゲーム側」で、往復の両端をゲーム側は
`ViewportContext`(viewport ごと・viewport と同じ寿命)の 1 か所で持つ。

| 段 | ピック | 撮影(viewport の絵の読み戻し) |
|---|---|---|
| 要求を置く(ゲーム側のコード) | `ViewportContext::RequestPick(x, y)`(後勝ち) | `ViewportContext::RequestCapture()`(受け取っていない結果がある間は置かない) |
| 要求を運ぶ(`ExtractFrame`) | `TakePickRequest` → `PickRequestFramePacket` | `TakeCaptureRequest` → `CaptureRequestFramePacket` |
| 描画側が処理する | `ViewState::picking` → `PickingPass` → 読み戻しのリング | `UiRenderer` が view を描いて読み戻す(読み戻し中の view への重ねての要求は捨てる) |
| 描画側が回収する | `RenderSystem::BeginRenderFrame` | `UiRenderer::BeginFrame` / `EndFrame` |
| 結果を配る(フレーム駆動側・1 点) | `CollectPickResults` → `FrameResults::picks` | `UiRenderer::CollectCaptureResults` → `FrameResults::captures` |
| 結果を受け取る(要求した側) | `ViewportContext::TryTakePickResult` | `ViewportContext::TryTakeCapture` |

- **結果が越える点は 1 つ**: `EngineLoop::DeliverFrameResults`(tick の頭 = `BeginRenderFrame` の直後。描画は走っていない)。
  回収済みの分を `FrameResults` に集め、`DeliverFrameResults(results, viewports)` が宛先の `ViewportContext` へ配る。
- **閉じた viewport**: 要求も、受け取っていない結果も、viewport と一緒に消える。閉じた後に届いた結果は配り先が無く捨てる
  (`ViewportId` は世代つきなので、同じ枠を使い回した別の viewport へは届かない)。以前の「宛先の id で配列を掃除する」処理は無い。
- **受け取り手のいない結果**は溜め込まない(viewport ごとに数件まで。古い順に捨てる)。
- 以前の形(不採用にした理由): ピックの要求と結果は `RenderSystem` の棚(描画側の物の中にゲーム側の棚があった)、撮影の要求と結果は
  `UiRenderer` の棚、Extract が引き取る撮影の宛先は `EngineLoop` の配列、結果を渡す点も 2 つ(ピック = tick の頭、撮影 = 退役時)だった。
  同じ性質の往復が、物ごとに別の場所・別の手順を持っていた。
- 配る点を tick の頭にしたのは、ピックの回収が `BeginRenderFrame`(tick の頭)にあるため(退役時にまとめると、ピックの結果が 1 フレーム遅れる)。
  撮影は、回収(描画フレームの中)から受け取り(次の tick)までの間に配ればよいので、どちらでも受け取りの時点は変わらない。
- テスト: RenderIntegrationTests `FrameResults.RequestsAndResultsLiveOnTheViewportContext`、`FramePacket.RenderViewport…`(ピックの往復を実デバイスで)。

**確保と寿命**:

- `FramePacketSet` がフレーム線形のアロケータを持つ(`monotonic_buffer_resource`)。`XxxFramePacket` のデストラクタは退役時に
  作った順の逆で呼ぶ(資産の lease のように解放が要る物を持てる)。大きい配列は `AllocateArray`(trivially destructible のみ)。
- モデル A では実体は 1 つ。組み立ての頭でリセットする(前のパケットは退役済み)。B へ移るときは 2 つを回す。
- **完了の問い合わせ**: `FrameHandoff::LastCompletedPacketId()`。「パケット X のデータを GPU / 描画が使い終えたか」は
  これで判定する(GPU 側の寿命は従来どおり RHI のフェンス)。
- 大きさを統計に出す(`stats.FramePacket`: バイト数・scene 更新の件数・skin frame の件数)。上限を置き、超えたら警告する
  (§4-6 の「payload bytes に上限」)。

**規則**:

1. 描画の連鎖は、パケットを通さずにゲーム側のオブジェクト(World / Component / `ViewportContext` / `ResourceManager` /
   ゲーム側の UI)を読まない・書かない。完了基準 = 適用側と `RenderViewport` がそれらのヘッダを include せずにビルドできること。
2. ゲーム側は、同期点の窓の外で描画側の状態に触れない。今の窓の外の書き込み(`OnEntityDestroyed` / `OnComponentRemoving` の
   即時適用)は「組み立て中のパケットへ Remove を積む」に変える。`Reset` と scene / view / パイプラインの生成・破棄は
   バリア(描画の連鎖の完了を待つ)の中で行う。
3. 適用の順は固定: scene の更新(removes → upserts)→ 毎フレームの入力 → view。
4. 結果は `FrameResults` だけで戻す。ゲーム側が描画側の物を poll しない。

**今ある物との対応**(「今」は確認済みの置き場):

| 入力 | 今 | 移した後 |
|---|---|---|
| 視点・設定・時刻・scene | `ViewportContext::_capturedView`(`CaptureView`) | `ViewFramePacket` |
| 出力の寸法 | 描画が `ViewportContext::GetViewport()` を読む | `ViewFramePacket::outputWidth/Height` |
| 前フレーム行列・履歴の世代 | 描画が `ViewportContext::History()` へ書く | 行列は `ViewState`、世代の要求は `ViewFramePacket::historyEpoch` |
| シーンの変更 | `RenderSceneUpdate` を 5 か所で即適用 | `SceneUpdateFramePacket` に積み、適用は連鎖の先頭 1 か所 |
| スキニングのパレット・境界・LOD | `SkinningFeature::SetPalette` 等で描画側の配列を直接書く | `SkinFramePacket`(未実装) |
| デバッグ線 | `DebugDrawQueue::PublishFrame` の公開配列 | `DebugLinesFramePacket` |
| ギズモの見た目 | `TransformGizmo::PublishDrawState` | `GizmoFramePacket` |
| ピック要求 / 結果 | `RenderSystem::_pickRequests` / `_pickResults`(要求の保持先は `ViewState::picking`) | 要求と結果の置き場 = `ViewportContext`。運ぶのは `PickRequestFramePacket` / `FrameResults::picks`(`ViewState::picking` は描画側の読み戻しのリングだけを持つ)= 済 |
| キャプチャ・スクリーンショット | `UiRenderer::_captureRequests` と完成品の棚 | 撮影: 要求と結果の置き場 = `ViewportContext`。運ぶのは `CaptureRequestFramePacket` / `FrameResults::captures` = 済。窓のスクリーンショット(`RequestScreenshot`)は window の型(未実装) |
| ゲーム UI・ImGui | 記録ラムダがゲーム側の DrawList をポインタで読む。ImGui は `DrawWindow` の中で構築 | window の型(未実装。構築はゲーム側の PreDraw へ) |
| CVar | パスが直接読む(`Renderer/Private` に 255 か所) | **パケットには載せない**。CVar の側で「描画が読む値」を公開時に切り替える(別項目) |

**段階**(どの段も単一スレッドのまま検証できる。各段の後に全テストと RenderChecks):

1. **器を通す**: `FramePacketSet` と `XxxFramePacket` を作り、視点・寸法・ピック・キャプチャ・デバッグ線・ギズモ・今の
   `RenderSceneUpdate`(ライト)を通す。組み立て → 公開 → 即消費で、絵は変わらない。`RenderViewport` の引数を
   `ViewportContext&` から `const ViewFramePacket&` へ変える。
2. **窓の外の適用をなくす**: 即時適用の 4 か所を「次の同期点へ繰り延べる / パケットへ積む」に変え、`Reset` と生成・破棄をバリアにする。
   完了基準 = `stats.SceneWrites` の窓外書き込みが、定常フレームだけでなく play / stop でもゼロ。
3. **遅らせて消費するモード**(検証用のスイッチ): パケット N を、sim N+1 が終わった後に消費する。スレッドは増やさずに
   「公開後にゲーム側が進んでも描画が壊れない」を確かめる。§7 末尾の完了条件(move / remove / hot reload / World 破棄)をここで回す。
   落ちた箇所が、パケットに載っていない入力の一覧になる。
4. **資産系の packet**(§7-4 の段 2〜4)と `SkinFrame`(段 5。問題 3 の可視判定と全 view の LOD を含む)。
5. **UI**: 構築をゲーム側へ移し、描画データをパケットへ載せる。
6. **CVar**: 描画が読む値を公開時に切り替える仕組み。
7. **重ねる**: 描画の連鎖をタスクにし、ゲーム側は同期点の頭で前の連鎖の完了を待つ(モデル A)。単一スレッドへ戻すスイッチは
   段 1 の「即消費」をそのまま残す。

**決まったこと(2026-11-15)**: 重ね方はモデル A。入れ物は `FramePacketSet`、機能ごとの入力は固定の型 `XxxFramePacket` + traits。

**実装の状況**:

- **段 1 のうち view の入力 = 済(2026-11-15)**。`FrameHandoff`(組み立て → 公開 → 退役。`LastCompletedPacketId`)と
  `ViewFramePacket`(viewport・出力の寸法・視点・scene と世代・フレーム番号・時刻・設定・履歴の世代)。
  `EngineLoop::PublishFramePacket` が draw item の発行の後・描画発行の直前に組み立てて公開し、`RetireFramePacket` が
  描画フレームを閉じた後に退役させる。`RenderViewport` の引数は `const FramePacketSet&` と `const ViewFramePacket&`(`ViewportContext` を受けない)。
  描画側が `ViewportContext` へ書いていた 2 つをなくした: 前フレームの視点行列(→ `ViewState::viewMatrices`)と、
  寸法の追従 + 履歴の無効化(→ 組み立て側)。ピック要求は組み立てが取り出し(当初は `RenderSystem::TakePickRequest`。いまは `ViewportContext::TakePickRequest`)、
  `PickRequestFramePacket` に載せ、`RenderViewport` が `ViewState::picking` へ置く。scene は `RenderSystem::IsLiveScene` で生存と世代を確かめてから使う。
  `UiRenderer` は viewport のレジストリを持たない(`SetFramePackets`)。
  テスト: RenderIntegrationTests `FramePacket.*`(位相と連番 / view の入力だけで描く・行列の履歴・ピック・破棄済み scene)。
- **段 1 の残り = 済(2026-11-15)**。
  - キャプチャ要求: 組み立てが引き取り、`CaptureRequestFramePacket` へ(当初は `UiRenderer::TakeViewportCaptureRequests`。
    いまは `ViewportContext::TakeCaptureRequest` = 上の「要求と結果の置き場」)。
    描画はパケットの要求だけを見る(そのフレームに描かれなかった viewport の要求は捨てる)。
  - デバッグ線: `PublishDebugDraw` の公開値を、view が描くシーンごとに写す(`DebugLinesFramePacket`。scene ごとに 1 つ)。`RenderView::GetDebugLines()` 経由で `DebugDrawPass` が読む(シーンのキューを描画が読まない)。
  - ギズモ: `TransformGizmo::PublishDrawState` の公開値を `GizmoFramePacket` へ写し、`RenderView::GetGizmoDrawStateOrNull()` 経由で
    `GizmoPass` が読む(グローバルの `TransformGizmo` を描画が読まない)。
  - scene の更新(ライト): `RenderSceneBinder::FlushChangedEntities(SyncPointApply::Deferred)` は所有 packet を適用せずに残す。
    組み立てが `TakePendingUpdate` で取り出して `SceneUpdateFramePacket` へ載せ、公開の直後に `ApplyFrameSceneUpdate` で適用して
    `CompleteUpdate` へ結果を返す(今は同じスレッド。重ねる段では描画の連鎖の先頭)。宛先の scene の生存と世代を確かめる。
    プレビュー・テスト・ツールは既定の `Immediate`(その場で適用)のまま。即時の適用箇所(破棄 / `Reset` / デストラクタ)は段 2 の対象。
  - 結果の受け渡し: 当初は `FrameResults` にまとめず、ピック = `RenderSystem::DeliverPickResults`(`BeginRenderFrame` の直後)、
    キャプチャ = `UiRenderer::DeliverCompletedCaptures`(パケットの退役時)の 2 点で渡していた。**2026-11-15 に `FrameResults` へまとめ、
    渡す点を 1 つ(tick の頭)にした**(上の「要求と結果の置き場」)。結果は読み戻しなので要求の数フレーム後に出る(パケット N の結果ではない)。
  - テスト: RenderIntegrationTests `FramePacket.*`(型で作る・登録で封じる・退役で壊す・位相と連番 / view の入力だけで描く・行列の履歴・ピックの要求と結果の受け渡し・
    デバッグ線とギズモが入力の値だけから描かれる・破棄済み scene)、`RenderSceneBinder.DeferredFlushHandsTheUpdateToTheFramePacket`。
  - draw item は `UiRenderer` がウィンドウごとに持ったまま(UI の段で window の型へ)。
- **Extract を 1 つの関数に = 済(2026-11-15)**。`EngineLoop::ExtractFrame` がゲーム側 → 描画側の受け渡しの唯一の点。
  tick の並びは「全位相の更新 → 遅延破棄の flush(同期点の窓)→ **PreDraw**(ゲーム側の準備: 可視化・ギズモ・ゲーム UI・
  viewport の矩形)→ **Extract**(`ExtractFrame`)→ 描画」。`ExtractFrame` の中の順は固定:
  1. 保持型シーンへの変更(`FlushChangedEntities(Deferred)`。窓の外で起きた破棄の解放もここ)
  2. 毎フレームの入力(`UpdateSkinnedFrames`)。続けて画面フェードの更新とデバッグ描画の公開
  3. viewport の寸法を draw item へ追従
  4. フレームパケットの組み立て(値を写すだけ)
  5. 積まれた転送の submit(`Uploads.Flush`)
  6. 公開 → scene の更新の適用 → 描画側へ渡す
  - 以前は同期点(flush 〜 `CaptureView` 〜 `Uploads.Flush`)と組み立て(`PublishFramePacket`)が PreDraw を挟んで 2 か所にあり、
    視点は `ViewportContext::CapturedView` に一度写してからパケットへ写していた。中間の置き場をなくし、`ViewFramePacket` へ直接写す。
    `ViewportContext` に残るのは「最後に描画へ渡した視点」の控え(`NoteSubmittedCamera` / `SubmittedCamera`。画面に出ている絵と同じ
    カメラで解く入力処理用。描画は読まない)だけ。
  - PreDraw を前へ出せた理由(確認済み): 可視化・ギズモ・ゲーム UI・draw item の発行は World とゲーム側の状態だけを読み、
    `FlushChangedEntities` / `UpdateSkinnedFrames` の結果を読まない。遅延破棄の flush は PreDraw の前に残した(破棄済みの物を
    可視化しない)。画面フェードの更新だけは `ExtractFrame` の中に残した: 暗転明けの先読み(`PrefetchView`)が、今フレームに
    結線されたメッシュを見る必要がある(flush より前に置くと、ロード直後に何も待たずに明ける)。
  - 残る不純物: `ExtractFrame` の 1〜2 は「写すだけ」ではない(資産の解決・GPU 実体の生成・World の走査。§7-4 の段 2〜4 と
    `SkinFramePacket` で減らす)。画面フェードの更新はゲーム側の仕事。
- **`PostProcessFramePacket` = 済(2026-11-15)。入力として渡す**。
  - 真実は view の持ち主の値(プレビュー窓の `State::postProcessBase`・サムネイルの `Stage::postProcessBase`)。`ViewportContext` は
    視点と同じく、持ち主の値へのポインタだけを持つ(`SetPostProcessBase` / `PostProcessBase`。Engine は Renderer の型を持てない)。
  - `ExtractFrame` は、基底を持つ view について**毎フレーム**、持ち主の今の値を `PostProcessSnapshot::CopyFrom`
    (Override フラグごとの写し)でパケットへ写す。`RenderViewport` はパケットの値をそのまま解決の基底に使い、何も持ち越さない
    (`ViewState::postProcessBase` は削除)。
  - 最初の実装は「変えたフレームだけ置き、描画側が `ViewState` へ写して保持する」形だった(`RenderSystem::SetViewPostProcessBase` の棚から
    取り出して消す)。これは入力を、写しの費用を理由に「描画側の状態への変更」へ作り替えた誤りで、真実がゲーム側から消える・
    その view を描かないフレームに置くと取りこぼす、という歪みがあったのでやめた。
  - **種類の見分け方**: 描画側が、その値から作った物(GPU の資源・保持型シーンの中身)をフレームをまたいで持ち続けるなら「変更」
    (ちょうど 1 回届ける)、持ち続けないなら「入力」(毎フレーム今の値を届ける。真実はゲーム側)。入力が大きいことは種類を変える
    理由にしない(重さは受け渡しの内側で減らす)。
- **段 2(窓の外の適用をなくす)= 結線層の分は済(2026-11-15)**。
  - 破棄 / component の取り外しの通知(`OnEntityDestroyed` / `OnComponentRemoving` / `RemoveEntity`): 同期点の窓の中なら
    その場で解放する。**窓の外なら描画シーンへ書かず、次の `FlushChangedEntities` の先頭へ繰り延べる**(呼んだ直後から
    `IsEntityBound` は false)。binder は component のポインタを持たず、解放は `ComponentHandle` だけで引くので、entity が先に
    消えていても解放できる(確認済み: `Binders/` に component / entity のポインタを保持するメンバは無い)。
  - 所有 packet 経路(ライト)の「外す」は、窓の中でも外でもその場では適用しない。積んだまま残り、次の同期点の packet に載る。
  - `Reset` / デストラクタ / `RenderSystem::DestroyViewState` / `DestroyViewportPipeline` は即時のまま、**バリア**
    (`RenderSceneBarrierScope`。`RenderSceneWriteGate`)の中で行う。バリア = 「描画の連鎖が手持ちのフレームを処理し終えてから
    行う寿命操作」。描画中に入ると assert。今は描画が同じスレッドで終わっているので待つ物は無く、重ねる段でここが完了待ちの置き場になる。
  - まだ窓の外で書く所(`stats.SceneWrites` に出る。未対応): 地形の編集セッション / 侵食ベイク(`TerrainEditSession::*` /
    `TerrainErosionBake::*`)、`PreviewScene::SetEnvironmentCube` / `SetEnvironmentTransform`、窓の外からの GPU 実体の解決
    (`Render*System::Resolve` の共有サービス利用)。viewport とパイプライン / view 状態 / scene の**生成**はバリアにしていない。
    play / stop を通した窓外書き込みゼロの確認はまだ(未計測)。
- **段 3(遅らせて消費する検証モード)= 済(2026-11-15)**。CVar `r.FramePacket.DeferConsume`(既定 0)。
  - 動き: 公開したフレームパケットを、**次の tick の sim の全位相の後・同期点(遅延破棄の flush と Extract)の前**に消費する
    (`EngineLoop::RenderPublishedFrame`)。重ね方のモデル A と同じ順で、スレッドは増やさない。表示は 1 フレーム遅れる。
  - 描画フレームの括り: このモードでは、描画の直後に次の描画フレームを開く(`BeginRenderFrame`)。Extract が積む転送と
    スキニングの入力は、次に描くフレームのもの。view の描画フレーム番号も Extract の時点の値を入れ直す。
  - 切り替え: 公開済みのパケットが残っていれば、CVar に関わらず先に消費する(モードを切った tick は 2 回描く)。
    終了時は持ち越したパケットを退役させ、開いたままの描画フレームを閉じる。
  - 確かめたこと: RenderCheck `frame-packet-defer`(動かない場面で、既定と On の絵が画素単位で一致 = 視点・表示モード・ライト)。
    Sponza の Play(240 フレーム)と途中の切り替えで assert / 警告の増加なし。
  - **まだ確かめていないこと**(このモードで回すべき残り): play / stop・レベルの切り替え・viewport の生成と破棄・リサイズ・
    スキンメッシュのある場面・エディタからの編集(ホットリロード、資産の差し替え)。動く場面の絵の比較(1 フレームずらした基準が要る)。
    ここで落ちた箇所が「パケットに載っていない入力」の一覧になる。
- **view の設定に当たる CVar の移し替え = 4 つ済(2026-11-15)**。エディタが「1 つの viewport の見え方」を変えるために書いていた
  グローバル CVar を、`RenderViewSettings`(= `ViewFramePacket::settings` で描画へ渡る)へ移した。グローバル系統は残していない。

  | 旧 CVar | view の設定 | メインビューポートのコマンド |
  |---|---|---|
  | `r.PathTracer` | `pathTracing` | `viewport.pathtracer [0|1]` |
  | `r.GI.ShowProbes` | `showGiProbes` | `viewport.giprobes [0|1]` |
  | `r.Terrain.WorldDataView` | `terrainWorldDataSlot` | `viewport.terrainworlddata <slot>` |
  | `r.VisBuffer.OcclusionDebug` | `occlusionDebug`(0 / 1 / 2) | `viewport.occlusiondebug [0|1|2]` |

  - パストレーサ: `RenderPipelineDesc::applyGlobalPathTracer`(プレビュー / サムネイルの opt-out)は不要になり削除。
    scene の準備(TLAS を作るか)は scene につきフレーム 1 回・最初に描いた view から決まるので、結線層が
    `FramePacketSet` の全 `ViewFramePacket` から「同じ scene を描く view のどれかが使うか」を求めて `RenderView::ScenePathTracerDemand` に載せる
    (入れたフレームから TLAS を作る挙動は同じ)。調整(`r.PathTracer.Bounces` など)は CVar のまま。
  - 選び方: 描画の CVar 232 個のうち、エディタ(C#)が viewport の操作として書いていたのがこの 4 つ。残りは次の 3 種で、CVar のままにした:
    エンジン全体のキルスイッチ / 品質段(ショーフラグと AND で効く。`r.Bloom` など)、開発用の調整(`r.SSR.*` など)、
    ポストプロセスの開発用の上書き(`r.DOF.FStop` など。値の真実はポストプロセスの解決)。
  - 残る候補(未着手): 個別のデバッグ表示の CVar(`r.DOF.DebugView` / `r.Fog.DebugView` / `r.MotionBlur.DebugView` / `r.LocalExposure.DebugView` /
    `r.Ocean.DebugView` / `r.River.DebugView` / `r.Shadow.Visualize` / `r.HistoryDebug` / `r.DebugLightingSpheres`)は性質としては view の表示モードだが、
    エディタからは書いていない(コンソールで使う開発用)。`r.Foliage.Wind.*` は view ではなく scene の設定だったので、`WindComponent` → `RenderScene::WindSettings` へ移した(2026-11-15。Foliage.md M4)。
  - 「1 回だけ実行する操作」だった CVar はコマンドへ(2026-11-15): `r.Debug.DumpSkyLightSh` / `r.Debug.DumpPassConstants` / `r.VisBuffer.DumpRaw` /
    `r.Shadow.Cache.Invalidate`。前の 3 つは描画側が CVar を書き戻していた(= CVar の書き込みを同期点まで溜める方式と両立しない)。
    名前は同じで、要求はコマンド → 描画が 1 回だけ引き取る。起動引数 `--cvars` では渡せない(`--exec-at` で渡す)。
  - 肌の既定のプロファイル(`r.SSS.RadiusCm` など 9 個)は 2026-12-02 に CVar から外した: 同じ値をプロファイル資産が持っていて、
    CVar は「資産を割り当てていない材質だけに効く全体の値」という二重の置き場になっていた。既定のプロファイルは固定の既定値にし、
    変えたい時は資産を割り当てる(SubsurfaceScattering.md §4)。`r.Effect.FixedDeltaTime` は CVar のまま(シミュレーション専用の
    別プロセスの起動オプションとして使っている)。
- **段 6(CVar の書き込みを同期点まで溜める)= 済(2026-11-15)**。
  - 方式: 値を 2 つ持たず、パケットにも流さない。描画がフレームの入力を読んでいる間(フレームパケットの公開 〜 退役)は、
    CVar への書き込み(`TCVar::Set` / `SetFromString` / `RestoreState`)を `ConsoleRegistry` の待ち行列に積み、退役の直後に積んだ順で適用する
    (`SetDeferWrites` / `FlushDeferredWrites`)。読む側は `Get()` のまま。変更通知(`SetOnChanged`)は適用の時に飛ぶ。
  - 繰り延べ中にゲーム側が読むと、書く前の値が返る。不正な値・ReadOnly・低優先は積む時に拒否する。積んだまま消えた CVar 宛ては捨てる。
  - 通常の順(公開してすぐ描いて退役)では、溜まるのは描画中にコンソールへ打った分だけ。検証モードと、重ねた時に効く。
  - 前提として、描画側が CVar を書く所をなくした(1 回だけの操作の CVar をコマンドへ。上の「view の設定に当たる CVar」の項)。
  - テスト: CoreTests `ConsoleTest.DeferredWritesApplyOnFlushInOrder` / `DeferredRestoreStateAndUnregister`。
- **段 5(UI)= ゲーム UI とフォントアトラスは済(2026-11-15)/ ImGui は未着手**。
  - ゲーム UI: `UiRenderer::BuildGameUiFramePackets`(`ExtractFrame` から呼ぶ)が、UI の paint 済みの DrawList をウィンドウごとに
    `GameUiFramePacket` へ値で写す。GameUi パスの記録はパケットの配列だけを読む(以前は記録ラムダがゲーム側の `UiDrawList` をポインタで読んでいた)。
  - フォントアトラス(FreeType): まだ渡していないページと書き換わったページの画素をページ全体で `UiFontAtlasFramePacket` へ写す。
    描画側(`UiFontAtlasUploader::Apply`)は `UiRenderer::BeginFrame` で反映する(窓が描けないフレームでも取りこぼさない)。
    以前はグラフの構築中に、ゲーム側のアトラスを直接読んでいた。
  - 確かめたこと: ゲーム UI のデモ(HUD・設定ウィンドウ・日本語)を既定と検証モード On で表示。途中のタブ切り替えで足された文字も出る。
  - **ImGui(コンソール・統計・デバッグ窓・窓ごとのフック)は描画の中で `NewFrame` → 構築 → 確定をしたまま**。構築をゲーム側へ移すには、
    OS メッセージの処理と描画(`UiApplication::Tick`)を分けること、確定した描画データの複製、動的フォントテクスチャの更新要求と
    その結果の書き戻しの受け渡しが要る。
- **スキニングの入力は今フレームの値そのもの(2026-11-15 に直した)**。最初の実装の `SkinFrameEntry` は差分だった
  (`lodChanged` + 切り替え用のマテリアル列・`setPalette = false` は「前の値のまま」)。結線層が「前に何を渡したか」
  (`binding.lod` / `paletteDriven` / `slotMaterials`)を覚える形で、1 フレーム届かないと描画側とずれる = 入力の顔をした変更だった。
  - いまの欄: `lod`(今フレームの LOD)・`posed`(ポーズの供給があるか)とパレット・量子化窓・境界。
  - LOD の切り替えは `ApplySkinFrame` が描画側の今の LOD(`SkinnedInstance::lodIndex`)と比べて行う。マテリアルの結線は全 LOD で共有なので、
    メッシュのインスタンスが持つ物(`MeshInstance::slotMaterials`)を使い回す(入力に載せない)。
  - ポーズが止まった時の戻しは `SkinningFeature::ClearPalette`(描画側の `palettePosed` を見て、ポーズが入っている時だけ書く)。
  - 結線層の `binding.lod` / `paletteDriven` / `slotMaterials` は削除。
  - テスト: RendererTests `SkinFrameUpdate.EntriesAreThisFramesValues`(LOD を渡すだけで切り替わる・同じ値では切り替えが起きない・
    ポーズなしで戻る・途中のフレームが届かなくても同じ結果)。
- **段 4 のうちスキニング = 済(2026-11-15)/ 資産系は未着手**。
  - `SkinnedMeshBinder::BeginFrame` を「求める」と「書く」に分けた。結線層はパレット・量子化窓・境界・LOD を求めて `SkinFrameUpdate`
    (所有データだけ)へ積み、描画シーンへは書かない。書くのは `ApplySkinFrame`(Renderer。`SkinningFeature::BeginFrame` → LOD 切替 →
    パレット → 窓 → 境界)。フレーム駆動側は `SkinFramePacket` に載せ、公開の後・scene の更新の後に適用する。
    プレビュー・テスト・ツールは既定の `Immediate`(その場で適用)のまま。
  - これに合わせて `ExtractFrame` の順を「組み立て → 公開 → 適用(scene の更新 → スキニング)→ 転送の submit」にした
    (適用が積む転送を、同じフレームの描画が読むため)。
  - 結線層は、境界と関節の表を読むために描画側の資源(`SkinnedMeshRenderResource`。作った後は変わらない)を同期点の中で読む(モデル A では可)。
  - 未対応: 可視判定でパレットを飛ばす・全 view の LOD(§7-5 の問題 3)。
  - 確かめたこと: レンダラのスキン関係 26 件・結線 37 件。スキンメッシュのキャラクターがいるレベルの Play を既定と検証モード On で 240 フレーム。
  - **資産系(メッシュ・マテリアル・テクスチャ・地形)は結線層が Feature の API を直接呼んだまま**。資産の寿命を保つ仕組み(lease)と、
    GPU 実体の解決を窓の外で行う段が要る(§7-4 の段 2〜4)。`RenderSceneBinder::BeginFrame` の中の、サンプラ設定の変更・
    Material Parameter Collection・Dynamic Material Instance の同期も直接書き込みのまま。
- 既知の前提: 公開してから描画が終わるまでの間(`UiApplication::Tick` の OS メッセージ処理を含む)に viewport を破棄する経路は無いものとしている
  (破棄されると、その viewport の入力で `GetOrCreateViewportPipeline` が呼ばれ得る。scene の破棄は `IsLiveScene` が防ぐ)。
  メッセージ処理を同期点の前へ移すか、viewport の生成・破棄をバリアにするのは段 2。

- **段 7(重ねる)= 実装済み・既定 Off(2026-11-16)**。CVar `r.FramePacket.Overlap`(既定 0)。順序は検証モード(`r.FramePacket.DeferConsume`)と
  同じで、描画 N を別のスレッド(描画の連鎖)で sim N+1 と並行に走らせる。ゲーム側は同期点 N+1 の頭で描画 N の完了を待つ(モデル A)。
  - **描画の連鎖** = `EngineLoop::RenderChain`(専用のスレッド 1 本。`KickRenderChain` で 1 フレームぶんを渡し、`WaitRenderChain` で待つ)。
    走らせるのは `UiApplication::DrawWindows`(全窓のグラフ構築・記録・Submit・Present・描画フレームを閉じる)。
    **TaskSystem のタスクにしなかった**: worker の上では `ParallelFor` が inline(直列)になり、描画の並列記録が効かなくなるため
    (§7-5 の「固定の描画スレッドを作らず、ジョブの連鎖にする」とは違う形。下の「判断が要る点」)。
  - **UI を 3 段に分けた**(`UiApplication`): `PumpMessages`(OS メッセージ。ウィンドウのスレッド)→ `BuildWindowUi`(ImGui の構築と確定 =
    ゲーム側の処理。コンソールの実行・デバッグ表示がゲーム側の状態を読む)→ `DrawWindows`(描画)。既定でも同じ 3 段を順に呼ぶ(`Tick`)。
    描画は確定済みの draw data を記録するだけで、ImGui の状態を読まない(カーソル形状も `BuildWindowUi` が決める)。
    重ねるモードでは、OS メッセージを tick の頭で処理する(入力が今 tick の sim に届く)。
  - **境界の待ち**: `RenderSceneWriteGate` が、同期点の窓とバリアへ入る前に、**次の tick へ持ち越した公開済みのフレームを片付ける**
    (`SetRenderChainWaiter` → `EngineLoop::CompletePublishedFrame`: 描画を終わらせる = 連鎖へ渡してあれば待ち、渡していなければその場で描く →
    退役 → 次の描画フレームを開く → 結果を配る)。同期点の頭(毎 tick)も同じ関数を呼ぶ。フレームの途中で自前の窓 / バリアを開く経路
    (プレビューの flush・viewport や World の寿命操作)も、これで描画と重ならない。
    検証モード(`r.FramePacket.DeferConsume`)にも同じ仕組みが効く = 「公開から描画の終わりまでの間に viewport を破棄する経路は無い」という
    前提(上の「既知の前提」)は要らなくなった: 破棄(バリア)の前に、持ち越したフレームを描き終える。描画の連鎖のスレッドは
    `MarkRenderChainThread` で印を付け、そこからの呼び出しは窓外書き込みに数えない。描画フレームの頭(`RenderSystem::BeginRenderFrame` =
    資産の準備・ストリーミング。ゲームスレッドが、描画の止まっている時に走らせる描画側の仕事)も `RenderChainWorkScope` で同じ印を付ける。
  - **寿命操作をバリアにした所**(今回足した分): scene の登録 / 解除(`RenderSystem::RegisterScene` / `UnregisterScene`)・
    スワップチェーンの作り直し(`UiRenderer::OnWindowResized`)・窓の追加(`UiApplication::AddWindow` / `UiRenderer::CreateViewport`)・
    プレイの開始 / 終了(`EngineLoop::EnterPlay` / `ExitPlay` = GameWorld の描画の添付を作る / 壊す)。viewport のパイプラインの破棄は元からバリア。
  - **RHI の持ち主の受け渡し**: 「資源の生成 / 破棄は持ち主のスレッドから」の契約は変えず、持ち主を移す入口
    (`Device::TransferResourceOwnerToCurrentThread`)を足した。描画の連鎖がフレームの頭で自分へ移し、ゲームスレッドが待ち終えた所で戻す。
    排他ではない(同時に 1 スレッド、は順序 = 待ちで守る)。**この契約の assert が、重ねた時の違反の検出器になる**
    (描画が走っている間にゲームスレッドが GPU 資源を作ると落ちる。プレイの開始がこれで見つかった)。
  - **結果の返却**: 描画側 → ゲーム側の結果(ピック・撮影・メッシュの準備)は、描画の完了を待った直後(同期点の頭)に配る。
    窓のスクリーンショットの完了通知も、描画が書き出して積み、ゲーム側が知らせる(`UiRenderer::DeliverScreenshotNotifications`)。
  - 確かめたこと: Sponza のプレイ(スキンメッシュのキャラクター・静的メッシュ約 400)を 300 フレーム、既定・検証モード・重ねるモードで
    エラー 0・assert 0。画は同じに見える(目視)。Sponza(編集表示)も重ねるモードで 240 フレーム。RenderCheck `frame-packet-defer` に
    重ねるモードの撮影を足し、動かない場面 3 組で既定と**画素まで一致**(差分 0)。窓外書き込みは最初の 60 フレームに
    `RenderTextureSystem::Resolve(create)` が 1 回(既定でも同じ。どこから来るかは未調査)、以後 0。
  - **確かめていないこと(重ねるモードを既定にする前に要る)**: データ競合が無いことの証明は無い(見たのは assert と実行結果だけ)。
    地形・川・海・植生・エフェクトのあるレベル、エディタに埋め込んだ実行(プレビュー・サムネイル・SceneSync)、窓のリサイズ / 最小化、
    レベル遷移、長時間の実行、Profile ビルド。この場面は sim が 0.4 ms しかなく、フレーム時間の得は測れていない。
  - **モデル A では要らないと分かった物**: 「同期点の中で Feature を直接呼ぶ結線」と「`RenderSceneBinder::BeginFrame` の直接書き込み」は、
    同期点の窓の中(描画は止まっている)なので、重ねても安全。packet 経路へ移す意味は、窓の時間を縮めること(モデル B へ進む時は必須)。

- **判断が要る点(2026-11-16。実装した側の見立てを添える)**:
  1. **描画の連鎖を専用スレッドにしたこと**。§7-5 は「固定の描画スレッドを作らず、ジョブの連鎖にする」(Destiny / Naughty Dog と同じ)と
     決めていたが、今の TaskSystem は worker の上の `ParallelFor` を inline にするので、タスクにすると描画の並列記録が直列になる。
     ジョブの連鎖にするには、TaskSystem に「worker の上からの fork-join」を足す必要がある。今の形(専用スレッド 1 本)のままでも
     モデル A は成り立つ。
  2. **毎フレームの直接書き込みを packet 経路へ移すか**(`RenderSceneBinder::BeginFrame` のサンプラの変更・Material Parameter
     Collection・Dynamic Material Instance)。モデル A では同期点の窓の中(描画は止まっている)なので安全で、移す意味は窓の時間を
     縮めること。モデル B(同期点が描画の完了を待たない)へ進むなら必須。未着手。
     **残りの結線(部品の結線 11 ファイル)は 2026-11-16 に packet 経路へ移した**(下の「残りの結線」)。
  3. **マテリアルの結線の PSO 以外の部分**(ロード直後の同期点に 14 ms 残る)。`BuildBinding` を「ゲーム側の資産を読む所」と
     「描画側へ書く所」に分ける設計が要る。今回は PSO だけを外へ出した。
  4. **重ねるモードを既定にする条件**。上の「確かめていないこと」を潰す順(エディタ埋め込み・地形 / 植生のあるレベル・リサイズ・長時間)と、
     データ競合を機械で探す手段(TSan は MSVC に無い)を決める必要がある。
  5. **重ねるモードの入力の遅れ**。OS メッセージは tick の頭で処理するので sim には遅れずに届くが、表示は 1 フレーム遅れる
     (検証モードと同じ)。フレーム時間が短くなる場面でなければ、体感は悪くなる。

**未決**:

- パイプラインの `RenderFrame`(view 1 回ぶんの文脈)を `ViewFrame` 等へ変えて語を空けるか。
- scene の識別を生ポインタ + 世代のままにするか、描画側の ID にするか(生成・破棄をバリアに限るなら前者で足りる)。
- プレビュー / サムネイルの scene(所有側が自前で flush している)を同じパケットへ入れる入口。
- CVar の切り替えの方式(全 CVar を二重に持つか、描画が読む物に印を付けるか)。

## 7-6. 資産の GPU への準備を、資産の読み込みの続きにする設計(2026-11-16。提案)

状態: **提案**。実装していない。方向(準備を資産の読み込みの続きにする)はユーザーと合意済み(2026-11-16)。
「決める事項」は未確定。§7-4 の棚卸し(2026-09-21)と packet の語彙の案を、今のコードで確かめ直して作り直したもの。

### 測った事実(2026-11-15。Debug・Sponza のプレイ・`stats.FramePhases 1`・300 フレーム)

| | Extract(同期点) | 参考: Sim / Render |
|---|---|---|
| 普段のフレーム(100 フレーム目以降) | 中央値 0.13 ms / 最大 0.27 ms | Sim 0.31 ms / Render 2.8 ms |
| ロード直後 | 1〜7 フレーム目が 21.3 / 63.7 / 6.1 / 0.3 / 6.7 / 6.2 / 2.8 ms | — |

- 普段のフレームでは同期点は問題になっていない。**問題は、結線が集中するフレームの跳ね**(ロード直後。ストリーミング中も同じ形で起きうる)。
- 跳ねの内訳(メッシュの生成・PSO の生成・テクスチャ・地形のどれか)は**測っていない**。段 0 で測る。

### 今のコードの事実(確認済み。調査 2026-11-15)

- 資産は 2 層: ゲーム側の資産(`ResStaticMesh` など。CPU のデータ。`ResourceManager` が持ち、`TResourcePtr` の参照カウントがある)と、
  描画側の GPU 実体(`StaticMeshRenderResource` など。`RenderMeshSystem` などがキー `RenderAssetKey{Guid, generation}` ごとに持つ)。
  `Renderer` は `ZnEngine/` を include していない(ゲーム側の型を知らない)。
- 同期点の中の重い仕事は、bridge(`RenderResourceBridge`)の解決が**キャッシュに無い時**に走る:
  - メッシュ: GPU バッファの生成 + ステージングへの同期 memcpy。直後に CPU の bulk を捨てる(`EvictCpuBulk`)。
  - マテリアル: パラメータブロックの登録 + **PSO の生成をその場で**(`MaterialShaderCache::GetOrCreate`)。テクスチャの解決も中で走る。
  - 地形: `ResolveTerrain` はメインスレッドで**ファイルを同期読み**する(`PrepareTerrain` はワーカーで読むが、GPU 生成はメイン)。
- **テクスチャだけは、すでに読み込みの続きとして準備している**: 生成待ちの一覧(`_pendingCreations`)を `RenderTextureSystem::BeginFrame` が進め、
  表示できるようになった物を変更の記録に載せる。結線層は同期点でその記録を読み(`CollectTextureResidencyChangesSince`)、該当する entity を結び直す。
  「使うと宣言されたテクスチャだけ準備する」入口もある(`PrepareDeclaredTexture`)。撮影は準備待ちが無くなるのを待つ(`PendingTextureCount`)。
- GPU 実体が表から外れるのは 2 つの時: (a) アンロード(参照 0 の正本だけ → `EvictUnloaded`)、(b) 再読み込み(`Invalidate` が
  **その Guid の全世代を、参照の有無に関係なく**退役させる)。(a) はゲーム側の参照カウントで守られている。(b) は
  「退役させたら同じ同期点の中で結線し直す」約束で補っている(結び直しに失敗すると表示が消える)。
- 世代が変わって参照が切れた古い資産(正本でない物)は `CollectGarbage` で delete されるが、**その時の通知は無い**。
- 未解決の資産は、資産の通知(Ready / Reloaded / PathRegistered)→ `CollectAffectedEntities` → 再 `Sync` で拾い直す(ポーリングなし)。
- 静的メッシュの未解決 → 再試行、再読み込み、マテリアルのスロットの順(上書き → 既定 → fallback)を確かめるテストは**無い**。

### 他のエンジンとの照合(2026-11-16。公式文書の範囲)

| | 準備を始める時 | 物体を出す時 | 準備の状態の置き場 |
|---|---|---|---|
| UE | 資産が読み込まれた時(資産自身が描画用の資源の初期化を描画スレッドへ頼む) | 準備ができてから(詳細は未確認) | 資産のオブジェクトが持つ描画用の資源 |
| rafx | 資産の読み込み(GPU への転送が終わるまで「読めた」にしない) | 表に出ている資産だけ引ける。無ければその物体は描かない | 資産の表(下の「rafx / hydrate を通読して分かったこと」) |
| Bevy | 変わった資産を同期点で取り出して準備する。できなければ次にやり直す | 準備済みの物を ID で引く | 描画側の世界の資産の表 |
| Zen のテクスチャ | 使うと宣言された時 / 読めた時。フレームをまたいで進む | 表示できるようになった通知で結び直す | `RenderTextureSystem` |
| Zen のメッシュ・マテリアル(今) | **結線した時、その場で同期に** | 同じ同期点 | 持っていない |

どのエンジンも、準備は**資産の読み込みの一部**で、物体は準備済みの資産だけを使う。描画側に「準備を待っている物体」を持つ物は無い。
Zen でこの形から外れているのは、メッシュとマテリアル(と地形の同期読み)だけ。

### rafx / hydrate を通読して分かったこと(2026-11-16)

読んだ版: rafx `master` @ `bcf91a2d`(2024-08-04)、hydrate `master` @ `b8ca3663`(2024-09-01)。どちらも MIT / Apache-2.0。
資産まわりの解説文書は無く、下はソースの読み取り(関数の所在は調査の記録にある)。実行はしていない。

| 点 | rafx / hydrate | Zen でどうするか |
|---|---|---|
| 準備と読み込みの関係 | 読み込みの完了の印(`ArtifactLoadOp`)を、GPU への転送が終わるまで持ち続ける。終わってから「読めた」になる | 同じ考え方。Zen は「読めた(CPU)」と「描画の準備ができた」を 2 つの通知に分ける(今の Ready の意味を変えないため) |
| 転送の進め方 | フレームごとに状態を見る(待たない)。**予算は件数とバイト数**(1 フレームに始めるのは 2 バッチまで・同時 1・1 バッチ 64 MiB) | 予算を**件数 / バイト数**で置く(時間で置かない)。読み込みの順が同じなら、準備が終わるフレームも同じになる = 再現できる |
| まだの資産を使う物体 | extract で資産を引いて、無ければそのフレームは描かない。代わりの見た目は無い。初期化時は明示的に待つ関数でブロックする | 結線層が待つ(描画側に待つ物体を持たない)。同じ |
| 再読み込み | **版ごとに別の読み込みハンドル**。依存を含めたハッシュで版が決まる(テクスチャが変わると、それを使うマテリアルも新しい版になる)。変わった物が**全部読めてから**、1 回の更新の中で間接ハンドルの指す先をまとめて切り替える。古い版はそれまで残る。切り替えを決めるのは資産の仕組み(描画側ではない) | 世代ごとのインスタンス + `TryGet` が「新しい世代が依存ごと揃うまで前の世代を返す」作りが、すでに同じ位置にある。**揃う条件に「依存も含めて描画の準備ができた」を足す**と、メッシュとマテリアルが別々のフレームに切り替わる瞬間を無くせる(段 3 で決める) |
| 資産の表の 2 つの枠(未 commit / commit 済み) | 版ごとにハンドルが別なので、同じハンドルに両方が入る場面は無いように読める(以前の資産の仕組みの名残と推測) | 取り入れない。状態は「なし → 準備中 → 準備済み / 失敗」で足りる |
| GPU の資源の寿命 | 参照を数える(`ResourceArc`)。最後の参照が切れてから、フレーム数を数えて破棄する(GPU の完了は見ない)。フレームパケットが資産の写し(参照)を持つので、描いている間は生きる | 数えない(「寿命」)。RHI の遅延破棄が既にあり、変更の順で守る |
| 失敗 | 読み込みの失敗は panic(やり直しも代わりの表示も無い。作者の TODO) | 失敗は結果で返し、古い表示を保って警告を出す |
| スレッド | ファイルの読みだけがワーカー。デシリアライズ・転送の準備・提出はメインスレッド | 同じ出発点でよい。ワーカーへ出すのは測ってから |
| フレームの重ね方 | 描画スレッドの前のフレームが終わるのを待ってから extract に入る(容量 1 のチャネル)。同時に生きるパケットは 1 組 | Zen のモデル A と同じ |
| 物体の扱い | CPU で可視判定 → **見えている物だけ**毎フレーム取り出す。物体ごとの GPU データは毎フレーム作り直す | 持ち込まない(常駐シーン + 変更だけ送る・GPU カリング。§7-5 の判断のまま) |

- 丸ごと持ち込まない理由: 物体の扱いが Zen と逆(上の最後の行)。README は「0.1.0 より前」としていて、可視判定は線形の走査、
  描画コマンドの記録は並列化されていない。描画側 → ゲーム側の結果の道・フレーム用のメモリ領域・種類の区別は無い。
- 取り入れる物は 2 つ: **予算を件数 / バイト数で置く**ことと、**再読み込みを依存ごと揃ってから切り替える**こと。

### 目標と、やらないこと

- 目標: メッシュとマテリアルの GPU への準備を、テクスチャと同じ流れ(資産の読み込みの続き・フレームと独立)に揃える。
  その結果として、同期点の中では「World と Component を読む・値を求める・所有データへ写す」だけになる。
- やらないこと: スレッドを増やす / 適用を別スレッドへ移す(モデル B)。ただし B へ移れる形にする
  (ゲーム側は描画側の状態に触れない・渡す物は所有データ)。
- 取らなかった形: 「結線した時に準備を頼み、描画の頭で同期に準備し、まだの物は描画側で待たせる」(この節の最初の案)。
  重い仕事が同期点から描画の頭へ移るだけで、そのフレームの長さは変わらない = 跳ねが消えない。描画側に待ち一覧という新しい状態も増える。

### 設計

```text
ゲーム側                                             描画側
────────────────────────────────                     ──────────────────────────────────────
① 資産が読めた(Ready)+ 使うと宣言されている
     └→ 準備の要求 {キー, 種類, CPU の中身への参照} ──→ ② 準備(フレームと独立に進む。予算つき)
        (準備待ちの表が資産のピンを持つ)                  資産の表: なし → 準備中 → 準備済み / 失敗
③ 結果を受け取る(tick の頭。FrameResults)       ←── 準備が終わったキー / 失敗したキー
     ├ ピンを外す・CPU の bulk を捨てる
     └ 「描画の準備ができた」を通知 → 該当する entity を結び直す
④ シーンの変更 {RenderObjectId, 資産のキー, 値} ────→ ⑤ 適用(キーで引くだけ。必ずある)→ 描く
```

1. **資産の状態を、描画側の資産の表が持つ**(`RenderMeshSystem` など。テクスチャの表と同じ)。
   状態は「なし → 準備中 → 準備済み / 失敗」。数(参照カウント)は持たせない。
2. **準備を始めるのは、資産が読めて、使うと宣言されている時**。
   - 宣言するのは結線層: その資産を参照する component を見た時(資産がまだ読めていなくても宣言はできる)。
   - 資産が Ready になった時、宣言済みなら準備を要求する(種類 = 変更。`AssetPrepareFramePacket`)。同じキーは 1 回だけ。
   - 読めた資産を全部準備しない理由: 描かない資産(サーバ用の strip・当たり判定だけの参照など)まで GPU に載せないため。
     テクスチャの「使うと宣言された物だけ」と同じ扱い。
3. **準備はフレームと独立に進む**。今 bridge がキャッシュに無い時にやっている仕事を、描画側の準備の段へ移す。
   - GPU の生成と転送の発行は、描画側の決まった位置で行う(テクスチャの `ProcessPendingCreations` と同じ `BeginFrame`)。
   - 1 フレームに進める量に予算を置く。単位は**件数とバイト数**(時間ではない。読み込みの順が同じなら結果が再現する)。
     物体は準備ができてから出るので、予算は「いつ出るか」を変えるだけで、絵の正しさを変えない。
   - CPU 側の仕事(ファイルの読み・コピーの準備)をワーカーへ出せるかは、段ごとに確かめる(未確認: GPU の生成・PSO の生成の並行化)。
4. **準備ができたら、結果でゲーム側へ返す**(`FrameResults` に足す。tick の頭の 1 点で配る)。
   ゲーム側は、準備待ちのピンを外し、CPU の bulk を捨て、「描画の準備ができた」を資産の通知として流す
   (今の Ready / Reloaded と同じ経路 → `CollectAffectedEntities` → 再 `Sync`)。
5. **結線層は、準備済みの資産だけを状態に載せる**。まだなら「未解決」のまま待つ(今の「資産が読めていない」と同じ扱い)。
   - 状態は資産を**キーで指す**(`RenderSceneUpdate` に種類ごとの状態を足す。ライトと同じ形)。
     例: `StaticMeshState{ object, meshKey, materials[], transform, pickingId, randomSeed }`。生ポインタを載せない。
   - 結線層は Feature を呼ばない。持つのは `RenderObjectId`・送ったキー・資産のピン。
6. **適用側**(`RenderSceneApplier`)は、キーで資産の表を引いて結ぶだけ。準備済みの物しか送られてこないので、引けないのは契約違反。
   描画側に「待っている物体」は持たない。
7. **その場で準備する経路を残す**(プレビュー・テスト・ツール。いまの即時適用 `SyncPointApply::Immediate` と同じ扱い):
   要求した時点で準備まで終わらせる。フレーム駆動(`EngineLoop`)は使わない。

物が出るまでの最短: 資産が読めた tick に要求 → その描画フレームで準備 → 次の tick の頭に結果 → その同期点で状態を送る → その描画で出る。
今より 1 フレーム遅れる(テクスチャが表示できるようになるまでの遅れと同じ種類)。

### 寿命

規則は 1 つ: **GPU 実体の寿命 = その世代のゲーム側の資産(`ResXXX` のインスタンス)の寿命**。描画側で数えない
(2026-11-15、ユーザーの指摘: 「GPU 側には要らない。CPU 側で守れるはず」)。

| 決まり | 中身 |
|---|---|
| 使っている間 | **結線(binding)**が、送った世代の資産をピン(`TResourcePtr`)で持つ。component が指す先を替えても、結線が「外す / 差し替える」変更を送るまでは資産が消えない |
| 準備している間 | **準備待ちの表(ゲーム側)**が、要求した資産のピンを持つ。準備の結果が返るまで放さない。結線が先にピンを放しても(entity が消えた等)、準備が読んでいる CPU のデータは消えない。パケットの中にはピンを入れない(参照 0 の処理がメインスレッド前提のため、描画側で放さない) |
| 外す時 | 資産のインスタンスが消える時(`CollectGarbage` の delete・正本のアンロード)に、「このキーを外す」を**変更**として送る。適用の順は、同じフレームのシーンの変更の**後** |
| 安全な理由 | 結線は、資産を放す前に「もう使わない」変更を送っている。変更は順に適用されるので、外す時点でそのキーを指す物は描画側に残っていない。描画 N が古い実体で描いている間に外れることも無い(外す変更はパケット N+1 に乗る) |

- 足す物: 資産のインスタンスが消える時の通知(正本でない古い世代の delete には、いま通知が無い)。
- やめる物: 再読み込みの時に `Invalidate` で全世代を退役させること。「退役させたら同じ同期点の中で結線し直す」約束。
- 前提: GPU 実体を使う物には、必ずゲーム側の持ち主がいる(component の結線・`WorldPartitionRenderSink` の cell の保持など)。
  描画側が自分の都合で GPU 実体を長く使う経路(レイトレの BLAS のキャッシュなど)が、この前提に収まるかは段 2 で確かめる。
- 準備中に資産が消えるのを防ぐ形は、UE の 2 段階の破棄(外す命令を描画スレッドが処理するまで、目印で破棄を待たせる)と同じ考え方。

### 再読み込み(世代が変わる)

- 新しい世代が Ready になったら、新しいキーで準備を要求する。
- 準備ができた通知で結線が結び直され、同じ `RenderObjectId` へ新しいキーの状態を送る。**それまでは古い世代のまま描き続ける**。
- 古い世代の GPU 実体は、結線が古い資産を放し、その資産が消えた時に外れる。
- 新しい世代の読み込み・準備に失敗した時は、古い表示が残る。失敗は警告としてログに出す(今は表示が消えるので気づきやすいが、残る形では気づきにくい)。

### 決定性と、待つ側の扱い

- 準備がフレームと独立になると、物が出るフレームは実行ごとに変わりうる。撮影(RenderCheck・`viewport.screenshot`・サムネイル)は、
  テクスチャと同じく「準備待ちが無くなるまで待つ」で決定性を保つ(`PendingTextureCount` に当たる問い合わせを、メッシュとマテリアルにも足す)。
- ロード画面の「描く物が揃ったら明ける」先読みも、資産が準備済みかを見る。
- 同じフレームに確実に出したい用途(プレビュー・テスト・ツール)は、上の 7 の「その場で準備する経路」を使う。

### 以前の案から変えた所

| 以前の案 | この設計 | 理由 |
|---|---|---|
| §7-4: 変更(Upsert)が資産の参照と保持(lease)を運び、適用側が解決する | 準備は資産の読み込みの続き。変更はキーだけ。保持はゲーム側のピン | 準備は資産ごとに 1 回。寿命を数える場所をゲーム側の 1 か所にする |
| §7-4: 未解決は結果で返し、binder が再送する(`lastSentSequence` で古い結果を捨てる) | 準備済みになった通知で結び直す(今の資産の通知と同じ経路) | 新しい往復を作らず、テクスチャと同じ流れに乗る |
| §7-4: 解決に失敗したら描画ハンドルを外す | 古い資産が生きている間は GPU 実体も生きるので、古い表示を保つ | 「再読み込み」 |
| 最初の §7-6: 結線した時に要求 → 描画の頭で同期に準備 → まだの物は描画側で待つ | 資産が読めた時に要求 → フレームと独立に準備 → 準備済みだけを結ぶ | 跳ねが消えない・描画側に待ち一覧が要る・他のエンジンにもテクスチャにも無い形だった |
| 最初の §7-6: GPU 実体に数を持たせる | 持たせない | 「寿命」 |
| 最初の §7-6: CPU の中身は結線のピンだけで守る | 準備の結果が返るまで、準備待ちの表がピンを持つ | 重ねた時、準備中に entity が消えると CPU のデータが消える |

### 段取り

- **段 0: 測る**。同期点の内訳を出す(資産の通知の処理 / entity の再 `Sync` のうち、メッシュ・マテリアル・テクスチャ・地形の解決 /
  Feature への書き込み / 転送の submit)。どこが 64 ms なのかで、段 2 と段 3 の順を決める。
- **段 1: 今の挙動を固定するテスト**(経路を移す前)。静的メッシュの、未解決 → Ready で現れる・再読み込みで差し替わる・
  マテリアルのスロットの順・解除。
- **段 2: 静的メッシュの形状**。資産の表の状態・使う宣言と準備の要求・準備の段・結果の返却と通知・キーを運ぶ状態と適用・
  結線のピンと準備待ちのピン・資産が消える時の通知と「外す」変更・準備待ちの数の問い合わせ・その場で準備する経路。
  マテリアルはこの段では今のまま(同期点で解決して、`MeshMaterialBinding` の値を状態に載せる。値だけの POD なので運べる)。
  `WorldPartitionRenderSink` と `SkinnedMesh` は MeshFeature を直接呼んでいるので、この段では触らず、同じ表を共有できることだけ確かめる。
- **段 3: マテリアル**(PSO・パラメータブロック・テクスチャの焼き込み)。ゲーム側の資産を読む部分(パラメータ・参照するテクスチャ)と、
  描画側へ書く部分が 1 つの関数に混ざっているので、いちばん重い。設計はこの段の前に別に書く。
- **段 4: 残りの種類**(スキンメッシュ・地形・海・デカール・散布系)。地形の同期読みと `FindTerrain` の全走査(§7-4 の X)はここ。
- 完了の基準: 同期点の中から bridge の `Resolve*` が呼ばれない(その場で準備する経路を除く)。結線が集中するフレームでも、
  同期点の時間が entity の数に比例する小さい値になり、準備の段が予算を超えない(段 0 の数字と比べる)。RenderChecks と全テストが変わらない。

### 実装の状況

- **段 1 = 済**(RenderIntegrationTests `StaticMeshBinding`)。
- **段 2a(準備を同期点の外へ)= 済(2026-11-15)**。`RenderMeshSystem` の準備の待ち行列(`EnqueuePreparation` /
  `ProcessPreparations` = 描画フレームの頭 / `TakePreparationResults`)、`RenderResourceBridge::FindOrRequestMesh`(準備済みなら返し、
  まだなら要求を積む。準備待ちの表が資産をピンで持つ)、要求は `MeshPrepareFramePacket`、結果は `FrameResults::preparedMeshes` →
  `RenderSceneBinder::OnMeshPreparationResults` →「描画の準備ができた」を資産の Ready と同じ経路で流す。
  予算 `r.AssetPrep.MaxMeshesPerFrame`(件数。既定 0 = 無制限)。
- **段 2c(状態をキーで運ぶ)= 済(2026-11-16)**。静的メッシュの結線は Feature を呼ばない。同期点では
  `RenderSceneUpdate` の静的メッシュの節に積むだけ: `states`(`StaticMeshState` = 資産のキー・材質の結線・姿勢・ピッキング ID・乱数の種)、
  `transforms`(姿勢だけの変更)、`removes`、`selection`(選択中の一覧そのもの)。結線が持つのは `RenderObjectId` と、
  送った世代の資産のピン(`boundMesh`)。
- **適用側の形(2026-11-16。下の「適用側の形」)**: 中央の `RenderSceneApplier` をやめ、各 Feature が自分の節を適用する。
- **段 2b(寿命)= 済(2026-11-16)**。
  - 資産のインスタンスが消える時の通知を足した(`ResourceManager::AddDestroyedListener`。`CollectGarbage` が delete する直前。
    Guid・型・世代)。結線層(`RenderSceneBinder`)は静的メッシュの通知を同期点まで繰り延べ、bridge に積む
    (`QueueMeshRetire`)。フレーム駆動は `MeshRetireFramePacket`(変更)に載せ、**全 scene の更新を適用した後**に
    `RenderMeshSystem::Retire(キー)`(BLAS は即時破棄・据え置いた TLAS は使わせない)。scene の更新(`RenderSceneUpdate`)には
    載せない(資産の表は全 scene の共有物で、scene 宛ての変更ではない)。その場の適用は `ApplyPendingMeshRetires`。
  - 再読み込みで静的メッシュの全世代を退役させるのをやめた(`RenderResourceBridge::InvalidateMesh` を削除)。新しい世代が
    準備済みになるまで、古い世代で描き続ける。別の資産へ指し替えた時だけ、読めるまで描画物を外す。
  - 準備の途中の再読み込みでも、古い世代の要求は取り消さない(準備待ちの表が資産を生かしている。結果は普通に返る)。
  - 正本のアンロード(`UnloadUnreferenced`)でも、静的メッシュは同じ通知で世代ごとに退役する(外れたインスタンスはフレーム末に消える)。
    `EvictUnloaded` は静的メッシュをその場では退役させない(描画物の「外す」が描画側へ適用される前に GPU 実体を外さない)。
    スキンメッシュ・テクスチャ・材質の結線は今までどおり `EvictUnloaded` が Guid 単位で外す。
  - 準備に失敗した世代は覚えておき、頼み直さない(待つ側が毎 tick 要求を積まない。`RenderResourceBridge::RequestMesh` が
    `Ready / Preparing / Unavailable` を返し、World Partition のセルの準備は `Unavailable` を待たない)。
  - 確かめた前提: BLAS は GPU 実体のポインタをキーに `RenderMeshSystem` が持ち、`Retire` で一緒に破棄される。
    据え置いた TLAS は `InvalidateSerial` で無効になる。
- 段 2 でまだ新しい経路に乗っていない物: `ResolveMesh` をその場で呼ぶほかの呼び手(植生・配置・バイオーム・エフェクト)。
  GPU 実体の表は共有していて、寿命の規則(資産が消えたら退役)は同じに効く。これらは資産の Ready /
  差し替えの通知で結び直す今の作りのままなので、古い世代の資産が消える前に新しい世代へ移っている(これらの呼び手を通すテストは無い。実機も未確認)。
- 選択の印は、描画物を作り直しても結線が続いていれば付いたまま出る(結線が選択中の component を覚え、新しい ID で一覧を送り直す)。
  参照を空にして結線ごと外した時は、今までどおり選択は落ちる。
- 未確認: 実機(Sponza のプレイ・`r.FramePacket.DeferConsume` の両方)と、同期点の時間の前後比較。

### 同期点の内訳(段 0 の計測。2026-11-16)

CVar `stats.SyncPoint <ms>`: 所要時間がその値以上だった同期点(`FlushChangedEntities`)の内訳をログに出す(資産の通知 / entity の結線 /
資産の解決の種類ごとの時間と回数 / PSO の時間と新規の数)。Sponza のプレイ(Debug・PSO のディスクキャッシュあり・1 回)で、
ロード直後のいちばん重い同期点:

| | 合計 | マテリアルの解決 | うち PSO | 残り(再結線の処理) |
|---|---|---|---|---|
| 段 3a の前 | 41.6 ms | 27.8 ms / 1269 回 | 14.7 ms / 新規 34 本 | 約 14 ms |
| 段 3a の後 | 21.4 ms | 14.3 ms / 389 回 | 0.6 ms / 新規 0 本 | 約 7 ms |

切り分け用の CVar `r.AssetPrep.Deferred`(既定 1。0 = フレーム駆動でも同期点の中で作る)。
メッシュの解決は 0.01 ms 未満(段 2 で外へ出た)。普段の同期点は 0.15〜0.2 ms。PSO を外へ出した後に残るのは、マテリアルの結線の PSO 以外の
部分(パラメータブロックの登録・テクスチャの焼き込み)と、資産 1 個ごとの再結線。

### 段 3a: マテリアルの PSO を同期点の外で作る(2026-11-16)

- `MaterialShaderCache` に「作らずに頼む」動作を足した: `BeginDeferredCreation` 〜 `EndDeferredCreation` の間の `GetOrCreate` は、
  キャッシュに無い PSO を作らず、生成の要求を積んで無効なハンドルを返す(シェーダのバイト列は写しを持つ = 資産の寿命に依らない。
  同じ PSO の要求は 1 回)。作るのは描画フレームの頭(`MaterialShaderCache::BeginFrame` → `ProcessDeferredCreations`。
  予算 `r.AssetPrep.MaxPipelinesPerFrame`、既定 0 = 無制限)。作れなかった PSO は覚えて頼み直さない(今までの失敗時と同じく既定へ倒す)。
- `MaterialBindingCache::FindOrRequest`: 結線がまだ無い時に、PSO を選ぶ部分だけ(`SelectPipelines`。`BuildBinding` から切り出した)を
  「作らない」状態で走らせ、足りなければ結線を作らずに待つ。揃うと `CollectPipelineReady` が Guid を返し、結線層が資産の Ready と同じ通知で
  結び直す。その場で作る経路(プレビュー・テスト・ツール = `ResolveMaterial`)は今までどおり。
- 使うのは、通知で結び直せる結線だけ: メッシュの slot(`ResolveSlotMaterials` = 静的メッシュ・スキンメッシュ)と World Partition の受け手。
  エフェクト・川・地形 / 海・ボリュームは `ResolveMaterial`(その場で作る)のまま。
- **PSO を待つ間、物は出さない**(既定のマテリアルで一瞬出るのを避ける): まだ無い描画物は作らず、ある描画物は今の状態を保つ。
  撮影の「落ち着いた」判定にも、PSO の準備の残りを足した。
- 残り(段 3 の本体 = 未着手): 結線の PSO 以外の部分を同期点の外へ出すには、`BuildBinding` の「ゲーム側の資産を読む所」と
  「描画側へ書く所」を分ける設計が要る(上の表の 14 ms)。

### スキンメッシュの準備と寿命(2026-11-16)

静的メッシュと同じ規則にした: 準備は描画フレームの頭(`RenderMeshSystem::EnqueueSkinnedPreparation`。予算は静的メッシュと共有)、
結線は準備済みの物だけを使い(`RenderResourceBridge::FindOrRequestSkinnedMesh`)、GPU 実体は世代ごとで、その世代の資産が消えた時に
退役する(`RetireSkinned`)。再読み込みの間は古い世代で描き続ける。Guid 単位の即時回収(`InvalidateSkinnedMesh`)は結線層から消えた。
RenderIntegrationTests `SkinnedMeshBinding`(新規。出現・毎フレームの入力・再読み込みで消えない・古い世代の退役・解除)。

### 適用側の形(2026-11-16)

最初の実装は、中央の `RenderSceneApplier` が全種類の ID → ハンドルの表を持ち、種類ごとの `switch` で Feature を呼んでいた。
2 つの歪みがあった: (1) 種類が増えるたびに中央のクラスが伸びる、(2) 描画物の ID が 2 系統(ゲーム側が振る `RenderObjectId` と、
描画側が `AcquireMesh` で返す `MeshHandle`)あり、スキンメッシュの結線と World Partition の受け手は後者を直接使っていた
(sim と描画を重ねると、ゲーム側からは取れない番号)。次の形に直した。

| 項目 | 形 |
|---|---|
| ゲーム側が見る ID | 種類ごとの型の ID(`TRenderObjectId<Tag>` = `StaticMeshObjectId` / `SkinnedMeshObjectId` / `PointLightObjectId` …)。空間は**種類ごと**で、種類は型で区別する(取り違えはコンパイルエラー)。採番台帳はゲーム側(`RenderObjectIds`。ロックなし)。ハンドル(`MeshHandle` など)は描画側の内部の物 |
| packet | `RenderSceneUpdate` は種類ごとの節: `pointLights` / `spotLights` / `directionalLights`(`RenderObjectChanges<State>` = removes + states)、`staticMeshes`(+ transforms + selection)、`skinnedMeshes`(+ selection) |
| 適用 | `RenderScene::ApplyUpdate` が宛先の世代と連番を確かめ、節を宣言順に各 Feature の `ApplyChanges` へ渡す。ID → ハンドルの表(`RenderObjectTable`)は Feature が持つ。`RenderSceneApplier` は削除 |
| スキンメッシュ | 作る / 外す / 資産の差し替えは `SkinnedMeshState`(`SkinningFeature::ApplyChanges` が MeshFeature のインスタンスとスキニングのインスタンスを両方作る)。毎フレームの入力(`SkinFrameEntry`)は同じ ID で指し、結線は描画シーンを読まない(GPU 実体への参照は結線が持つ) |
| World Partition の受け手 | `StaticMeshComponent` の結線と同じ節・同じ台帳を使う。`PrepareCell` がメッシュの GPU への準備まで待ち、`AddCell` / `RemoveCell` は packet に積むだけ |
| 守り方 | presubmit の規則 `render-integration-no-feature-handle-api`: `RenderIntegration/` から Feature のハンドルの入口を呼ぶ行を拒否する。ほかの種類は `render-binder-no-feature-access`(下の「残りの結線」) |

資料の照合(§7-5)の外にある点(根拠はコードと、今回読んだ他のエンジンのソース):
- **ゲーム側が採番する ID(ロックなし)**: 照合で確かめたのは Bevy の対応表までで、「誰が番号を振るか」は見ていなかった。
  Godot(4.2。`core/templates/rid_owner.h`)は、番号を呼び手のスレッドで確保して中身をサーバー側で作る形で、確保・引く・解放の全部で
  スピンロックを取る。rafx(`rafx-framework/src/render_features/render_objects.rs`)は Feature ごとの置き場が発行し、置き場全体を
  RwLock で守る(ID の値に Feature の番号を持つ)。Zen は、採番台帳をゲーム側だけが触り、表を描画側だけが触る = どちらもロックが要らない。
  必要な約束は「packet を順に適用する」「同じ packet の中で番号を使い回さない」の 2 つ。
- **種類ごとの節を Feature が適用する形**: 資料に直接の裏付けは無い(近いのは Bitsquid の「World ごとの型付きの変更の列」)。

### 残りの結線(2026-11-16)

静的メッシュ・スキン・ライト以外の部品の結線(`RenderIntegration/Private/Binders/` の 11 ファイル)も、Feature を呼ばずに
`RenderSceneUpdate` の節へ積む形にした。結線が持つのは描画物の ID だけで、描画側の Feature への参照は持たない。

| 種類 | 節(`RenderSceneUpdate`) | 適用 | 備考 |
|---|---|---|---|
| 空・環境光の倍率・風・雲・霧 | `environment`(`SceneRecordChange<値>` = 値か「無し」) | `RenderScene::ApplyUpdate` | 場面に 1 つ。「最後に同期した物が勝つ」「最後の 1 個が外れたら無し」は結線が決める |
| 局所の霧 / 反射プローブ / デカール | `fogVolumes` / `reflectionProbes` / `decals`(`RenderObjectChanges<State>`) | 各 Feature の `ApplyChanges` | 値だけ。デカールのマテリアルは解決済みの値(PSO のハンドル)で載る |
| ポストプロセス | `postProcess`(Volume / カメラ / レイヤ。鍵は entity の raw) | `PostProcessVolumeFeature::ApplyChanges` | Effect は Snapshot へ直接書く作りなので、結線が**ゲーム側にレイヤの写し**を持ち、写しごと送る |
| 海 / 地形 / 川 / 道路 | `oceans` / `terrains` / `rivers` / `splineMeshes`(`SelectableObjectChanges<State>`) | 各 Feature の `ApplyChanges` | 地形は使う世代の保持(`TerrainGenerationRef`)を載せる。適用側が、違う世代なら作り直す。川と道路は断面列を所有して運ぶ |
| 髪 | `hair`(グルーム + インスタンス) | `HairFeature::ApplyChanges` | グルームの中身は資産から写した所有データ(作る時の 1 回)。共有の参照数は結線が数える |
| エフェクト | `effects` | `EffectFeature::ApplyChanges` | 定義(カーネルのバイト列など)は、作る時と資産の差し替えの時だけ所有コピーで載せる。メッシュはキー |
| 植生(散布 / ペイント / 焼き込み配置 / 実行時生成) | `foliage`(4 つの結線が同じ節と同じ台帳を使う) | `FoliageFeature::ApplyChanges` | メッシュはキー。「形が同じならその場で定数だけ差し替える / 違えば取り直す」は適用側が決める |

決めた規則:
- **選択は差分で運ぶ**(`RenderObjectSelection{ID, 選択中か}`。states の後に適用)。静的メッシュは「今の選択の一覧」だが、植生は 4 つの結線が
  同じ節へ積むので、一覧の入れ替えにすると互いの選択を消す。適用側は描画物ごとに「選択中か」を覚え、作り直した時に付け直す。
- **外す時は、同じ packet に残っているその ID の状態を捨てる**(`ReleaseRenderObject`)。節の適用は「外す → 状態」の順なので、
  同じ同期点で「状態を積む → 外す」と積むと、外すが先に空振りして描画物が残る。ポストプロセス(鍵が entity)も同じ。
  静的メッシュ・スキン・ライトの結線は、この後始末をしていない。ライトは「変えて → 隠す」「作って → 壊す」を 1 つの同期点で試して
  描画物が残らないことを見た(core が、隠れた / 壊れた entity を同期しないため)。静的メッシュとスキンは未確認。
- **元データを載せない更新**(焼き込み配置の、変わっていないセクタ。`FoliageScatterState::sourceUnchanged`)は、適用側で取り直せない。
  範囲の形が変わる条件(メッシュ・スロット結線 = 型の署名、インポスタの有無)は結線が先に見て、変わる時は元データごと送り直す。
  約束が破れた時、適用側はエラーを出して前の状態を保つ(assert)。
- 守り方: presubmit の規則 `render-binder-no-feature-access`(`Binders/` から、これらの Feature・`GetMeshletScene`・
  `SetWindSettings` を引く行を拒否する)。

変えていない物(この段の外):
- **資産の GPU への準備は同期点のまま**: 地形(`ResolveTerrain`)・マテリアル(`ResolveMaterial`)・植生とエフェクトのメッシュ(`ResolveMesh`)・
  密度マップ(`ResolveTexture`)は、結線が bridge を同期で呼ぶ。準備を同期点の外へ出すのは §7-6 の本線(静的メッシュ・スキン・マテリアルの PSO まで済み)。
- **グルームとエフェクトの GPU 実体の生成は適用の時**(同期点の中から、packet の適用へ移っただけ。準備の予算には載っていない)。
- **地形の世代の保持の数え方は非アトミック**(`TerrainGenerationRef`)。packet が保持を運ぶので、packet の適用と破棄が保持の数を動かす。
  モデル A(描画が止まっている時だけゲーム側が触る)では競合しない。モデル B へ進む時は直す必要がある。
- `RenderResourceBridge` は地形の退役の時に `TerrainFeature::ReleaseAllFor` / `FoliageFeature::InvalidateWorldData` を直接呼ぶ(既存)。
  `PreviewScene` は空のパラメータと環境キューブを直接書く(既存)。

確かめたこと: ビルド、presubmit 違反 0 件、RenderIntegrationTests 57 件(新規 `RenderSceneBinder.ValueObjectKindsBindThroughThePacketPath` =
霧・プローブ・デカール・海の出現 / 上書き / 選択 / 隠す・戻す / 同じ同期点での「状態 → 外す」/ 破棄)。既存のテストのうち、風・髪・ポストプロセスは
結線を通して描画側の結果を見ているので、そのまま packet 経路の確認になっている。
RendererTests の関係 211 件・EditorRuntime 13・WorldPartition 15・Scripting 84・Physics 108 も通過(全テスト 25 本の通しは回していない)。
実機(Debug): Sponza のプレイ 300 フレームと、地形のあるレベル(`PL_DistantShadows`)200 フレームを、既定と重ねるモードで実行して
エラー 0・assert 0。`PL_DistantShadows` の定点の撮影は、変更前の画と**画素まで一致**(3 回)。ただしビルド直後の最初の 1 回だけ
0.32% 違った(以後の 3 回は一致。RenderCheck `distant-shadows` で出た 1 回きりの不一致と同じ出方で、原因は未特定)。
確かめていないこと: 川・道路・海・エフェクト・植生 4 種・髪・デカール・ポストプロセスの**画**(実機で撮っていない)。地形・川・道路・
エフェクト・植生 4 種は、結線を通すテストも無い(資産が要る)。エディタでの選択の輪郭(地形・川・道路・植生)。RenderChecks は回していない。

残っている物:
- ハンドルの入口(`AcquireMesh` など)は公開のまま。描画側のほかの Feature(植生・海・川・地形)と RendererTests が使うため。
  ゲーム側から呼ばせない事は、型ではなく presubmit の規則で守っている。
- Feature の内部のインスタンスの置き場は `MeshHandle` で引く slot map のまま(メッシュレット・レイトレが使う)。表は 1 段残るが、
  Feature の中に閉じている。
- `PreviewScene` のキーライトは `AcquireLight` を直接呼んでいる(既存。規則は追加行だけに当たるので通る)。
- スキンメッシュの毎フレームの入力は、全部のパレットを毎フレーム作る(可視判定で飛ばさない。LOD は視点 1 つ。§7-5 の問題 3)。

### 決める事項

| # | 決める点 | 推奨 |
|---|---|---|
| 1 | 再読み込みの間の表示 | 古い表示を保つ |
| 2 | 準備の予算の既定 | 有限。単位は件数 / バイト数(時間で置かない)。ロード画面の先読み中は外す。値は段 0 の計測から決める |
| 3 | 段 2(メッシュ)と段 3(マテリアル)の順 | 段 0 の計測で決める。PSO の生成が大半ならマテリアルを先に |
| 4 | 準備の状態の置き場 | 描画側の資産の表(テクスチャ・rafx と同じ)。数は持たせない |
| 5 | 準備する資産の範囲 | 使うと宣言された物だけ(テクスチャと同じ) |
| 6 | 物が出るのが今より 1 フレーム遅れること | 受け入れる(テクスチャと同じ)。同じフレームに要る用途は、その場で準備する経路を使う |
| 7 | 再読み込みを、依存ごと揃ってから切り替えるか | そうする(「描画の準備ができた」を、依存も含めて揃った時に流す)。細部は段 3(マテリアル)の設計で決める |

### 未確認

- 64 ms の内訳。計測は Debug の 1 場面だけ(Profile・大きいレベルは未計測)。
- GPU バッファの生成・PSO の生成をワーカーで並行にできるか(RHI の「生成と提出は決まったスレッドから」という運用との関係)。
- UE が、準備の済んでいない資産の物体の生成を待つ仕組みと、PSO を事前に作る仕組み(文書で確認していない)。
- rafx / hydrate は静的に読んだだけ(実行していない)。準備中に参照が切れた資産の後始末と、転送の提出が描画スレッドの提出と
  重なる時の排他は、読み切れていない。

## 7-7. モデル B へ進む: 目標・最終形・判定基準(2026-11-16 提案。**2026-11-19 合意。B0 と、B1 の (1)(2) を実装**)

経緯: §7-5 は「モデル A で始め、B へ移れる形で作る」、§7-6 は「B はやらない」としていた。2026-11-16 にユーザーが
**「UE のように、モデル B まで行く」**と決めた。この節は、コードを書く前に合意する 1 枚。
ここまでの実装は、目標を決めないまま形を足して、書いた直後に作り直すことを繰り返した(§7-6「適用側の形」「残りの結線」)。
以後は、この節の判定基準で形を測る。

### 目標

- 同期点 N+1 は、描画 N の完了を待たない。ゲーム側は sim と同期点を続けて走らせ、描画側は自分の速さで packet を消費する。
- 先行の上限は 1 フレーム: 同期点 N+2 の公開の手前で、描画 N の完了を待つ(生きている packet は「組み立て中 + 描画中」の 2 組)。
- フレーム周期(CPU)= max(sim + 同期点, 描画)。モデル A は max(sim, 描画) + 同期点。
- 手本にする原則(Epic の公式文書 Threaded Rendering。§7-5 で読んだ範囲): 描画側の物は描画側が所有し、ゲーム側は作った後に触れない。
  ゲーム側は変更を積むだけで、遅れが上限を超えたら待つ。破棄はフェンス(バリア)と遅延削除で守る。

### 判定基準(これを満たさない形は採らない)

| # | 基準 | 確かめ方 |
|---|---|---|
| 1 | ゲーム側は、描画側が所有する物(`RenderScene` / Feature / `RenderXxxSystem` / `MaterialSystem` / `GpuUploadManager` / `Device`)を**読まない・書かない・ポインタを持たない**。同期点の窓の中でも同じ。例外はバリア(描画を止めてから行う寿命操作)だけ | ゲートを「同期点の窓の中の、描画側の読み書き」も数える形へ拡張し、0 件にする(段 B0) |
| 2 | ゲーム側 → 描画側は `FramePacketSet` だけ、描画側 → ゲーム側は `FrameResults` だけ | 基準 1 の計数が 0 なら成り立つ |
| 3 | packet に載るのは値・キー・所有バッファだけ(描画側の参照カウントやポインタを載せない。適用側が無視する欄を持たない) | 型を読む。packet 用の状態の型は、Feature の記述の型を流用しない |
| 4 | 種類を 1 つ足す時に触るのは、その種類のファイルと、一覧 1 か所まで | 種類を足す手順を書いて数える |
| 5 | 同じ概念の入口は 1 つ(作る / 外す・選択・資産の準備・Feature への書き込み) | 入口を表にする |
| 6 | 単一スレッドへ戻すスイッチで、同じ絵が出る(画素まで一致) | RenderCheck `frame-packet-defer` |

### 今のコードを基準に当てた結果(確認済みの事実。2026-11-16 の作業ツリー)

| 経路 | 今 | 基準 | B での形 |
|---|---|---|---|
| 部品の結線 → Feature の呼び出し | packet 経路(`Binders/` 11 ファイル + 静的メッシュ・スキン・ライト) | 1 は満たす。**3・4・5 を満たさない**(下) | 形を直す(段 B1) |
| 結線 → bridge の同期の解決(`ResolveMesh` 4 / `ResolveMaterial` 4 / `ResolveTerrain` 3 / `ResolveTexture` 2 か所) | 同期点の中で GPU 実体を作る | 1 に反する | 準備の要求(キー)へ。結果は `FrameResults` |
| 結線が描画側の実体を読む(`resource->SubMeshes()` = スロット数、`terrainResource->WorldData()`、スキンの境界と関節の表、`FindOrRequest*` の戻りのポインタ) | 同期点の中で読む | 1 に反する | ゲーム側の資産(`ResXxx`)から読む。描画側でしか決まらない値(bindless の番号)は、適用側がキーから引く |
| 地形の世代の保持(`TerrainGenerationRef`。非アトミック)を結線と packet が持つ | 持つ | 1・3 に反する | キーで指す。保持は描画側の中だけ |
| マテリアルの結線(`MaterialBindingCache::BuildBinding`) | 同期点の中で `MaterialSystem` のパラメータ領域へ書く(PSO だけ外へ出した) | 1 に反する | 「資産を読む所(ゲーム側)」と「描画側へ書く所(適用)」に分ける |
| `RenderSceneBinder::BeginFrame` の直接書き込み(サンプラ・Material Parameter Collection・Dynamic Material Instance) | 毎フレーム、同期点の中で描画側へ書く | 1 に反する | packet の変更にする |
| `RenderSystem::BeginRenderFrame`(資産の準備・ストリーミング・結果の回収) | ゲームスレッドが、描画の止まっている時に走らせる | 1 に反する | 描画の連鎖の先頭へ移す |
| `GpuUploadManager` | 位相で分ける契約(ゲーム側は描画が止まっている間だけ触る) | 1 に反する | ゲーム側は触らない(上の 2 つが済めば、触る経路が無くなる) |
| GPU 資源の生成(`AssertResourceOwnerThread`) | 持ち主のスレッドを毎フレーム付け替える(`TransferResourceOwnerToCurrentThread`) | 1 を満たせば不要 | 生成は描画の連鎖だけ。付け替えは初期化とバリアだけ |
| 焼き込み配置の「定数だけの更新」 | 結線が、描画側の条件(インポスタの有無)を先読みする | 5 に反する(同じ判断が 2 か所) | 適用の失敗を `FrameResults` で返し、結線が元データごと送り直す |
| `PreviewScene`(空・環境キューブ・キーライトを直接書く)、`PreviewViewportSession`(自前の同期点の窓) | 直接書く | 1 に反する | packet 経路か、バリア操作のどちらかに決める |
| 地形ツールの即時 GPU 実行(`TerrainEditSession` / `TerrainErosionBake`) | ゲートで計数。描画中は assert | バリアなら 1 の例外 | バリア操作のまま(エディタの低頻度の操作) |
| scene・viewport・窓・プレイの寿命操作 | バリア(描画の完了を待つ) | 満たす | そのまま |
| 毎フレームの入力(視点・スキニング・デバッグ線・ギズモ・UI・要求) | `XxxFramePacket` | 2 を満たす | そのまま。ゲーム UI の全コピーは未実装 |
| `FramePacketSet` の実体 | 1 組 | — | 2 組を回す |

部品の結線の packet が満たしていない点(§7-6「残りの結線」を書いた後の見直し):
- 基準 3: `TerrainState` が保持を運ぶ。`FoliageScatterState` は使わない `desc.mesh` を、`EffectPartState` は使わない Span を持つ。
- 基準 4: 種類を足すと 6 か所を直す(`RenderSceneUpdate` の欄・`IsEmpty`・`Clear`、`RenderScene::ApplyUpdate`・`UpdateObjectCount`、`RenderObjectIds`)。
- 基準 5: 選択の運び方が 2 つ(静的メッシュ = 一覧、ほか = 差分)。「外す時に残りの状態を捨てる」をする結線としない結線がある。
  Feature の古い入口(`AcquireDecal`・`LayerFor` など)が `ApplyChanges` と並んで公開されている。

### 段取り(どの段も、単一スレッドとモデル A のままで検証できる)

| 段 | 内容 | 終わりの条件 |
|---|---|---|
| B0 | ゲートを基準 1 の物差しにする: 同期点の窓の中でも、ゲーム側からの描画側の読み書きを場所ごとに数える(`stats.SceneWrites` の拡張) | 上の表の「1 に反する」経路が、数として全部出る |
| B1 | packet の形を基準 3・4・5 に合わせる(下の「決める点」の 3 を決めてから) | 種類を足す手順が基準 4 を満たす。選択と後始末の流儀が 1 つ |
| B2 | 資産の準備を要求にする: メッシュ(植生・エフェクト)・地形・テクスチャ・マテリアル。結線は描画側の実体を読まない | B0 の計数から、bridge の同期の解決と実体の読みが消える |
| B3 | `BeginFrame` の直接書き込みを packet にする | 同上 |
| B4 | `BeginRenderFrame` を描画の連鎖の先頭へ移す。`GpuUploadManager` と GPU 資源の生成を描画側だけにする | B0 の計数が 0(バリアを除く)。`TransferResourceOwnerToCurrentThread` を毎フレーム呼ばない |
| B5 | packet を 2 組にし、待つ位置を「同期点の頭」から「公開の手前」へ移す(CVar。既定は Off) | 基準 6。Sponza と地形のあるレベルで、フレーム周期が式どおりに変わる |

B2 が最も大きい(§7-6 の本線の続き)。B5 は B0 の計数が 0 になるまで入れない。

### 他のエンジンとの照合(2026-11-16)

最初に出した「決める点」の勧めは、照合せずに書いた(うち 1 つは「照合していない」と書いたまま勧めた)。ユーザーの指示
「他のエンジンにも照らし合わせは必ずするようにして」を受けて、実ソースとスライド本文で照合した。
読んだ物: Godot 4.2(`E:\godot`)、O3DE(`E:\o3de`)、rafx(スクラッチに取った複製)、スライド本文(Destiny 2015 / Naughty Dog 2015 /
Unity REAC 2021 / Activision REAC 2021 / Roblox REAC 2021 / Saber REAC 2025)。UE は §7-5 で読んだ公式文書の範囲。
読み方: 3 つの調査役が読んで行番号つきで報告し、要の 4 点(Godot の `sync` → `draw`、rafx の容量 1 のチャネルと待ち、Activision の
「2 つの backend data」、O3DE の登録)だけ自分で本文を開いて確かめた。ほかの行は報告による。

| 観点 | Godot 4.2 | O3DE | rafx | スライド | UE(公式文書) |
|---|---|---|---|---|---|
| 重ね方 | 別スレッドは既定で Off(実験扱い)。有効時は `draw` の前に `sync()` で前の描画を待つ = モデル A | 重ねない(sim と描画をメインスレッドで続けて走らせ、ジョブを待つ) | 次の extract の頭で前の描画を待つ = モデル A | **モデル B**: Activision(backend data が 2 つ。書き終えたら渡して、すぐ次を書く)、Naughty Dog(段は別のフレームを同時に処理。`FrameParams` 16 個)。Unity(描画スレッドは次のフレームに重なってよい。メインは提出が全部済んだら進む)。Destiny・Roblox は同期の間ゲーム側を止める | モデル B(コマンドを積み、遅れが上限を超えたら待つ) |
| 先行の上限 | 1 フレーム | — | 1 フレーム(packet は 1 組) | Activision 2 組、Saber「2 フレームの遅れ」 | 1〜2 フレーム |
| ゲーム側 → 描画側 | 全種類で 1 本の**順序のある**コマンド列。引数は値で写す(`Vector` は参照カウント付きの共有) | Feature を**直接呼ぶ**(キューなし。重ねないから成り立つ) | 描画物は共有の置き場へ直接(RwLock)。可視性の物はコマンドの列を extract の頭で適用 | Naughty Dog「状態は毎フレームこの構造体へ写す」。Roblox「変更を取り出す」。Destiny「extract だけが壁を越えてよい」 | 順序のあるコマンド |
| ゲーム側が描画側を読む | getter はキューを往復して待つ。ゲーム側に写しは持たない | 直接の getter | — | Destiny・Roblox「描画の仕事はゲーム側の物に触れない」(逆向きは書かれていない) | 触れない |
| 種類の一覧 | **閉じた enum** + 種類ごとの固定の API(1 種類で約 10 か所) | **登録制**(gem が足す。3 か所) | **登録制**(プラグイン。上限 64) | Activision は固定の集合(「硬さがある」と自分で書いている)。Saber「必要に応じて足せる」。Destiny・Roblox は機能ごとの結線(登録制かは書かれていない) | プロキシの派生(開いている) |
| GPU 資源を作るスレッド | 初期化はキュー経由で描画スレッド。テクスチャだけ、RD バックエンドは呼んだスレッドで直接(デバイスが中でロック) | どのスレッドからでも(プールにロック) | メインスレッド(要求をチャネルで受けて作る) | Activision「backend = デバイスを所有するスレッド」。Roblox「描画スレッドが描画の構造を作る」 | — |
| 描画のスレッド | 専用スレッド | 無い(提出と Present だけ別スレッド) | 専用スレッド | Activision・Roblox・Unity は専用。Naughty Dog・Destiny はジョブ | 専用 |

照合から分かったこと:
- **モデル B の実例は UE・Naughty Dog・Activision**。ソースを読めた 3 つ(Godot・O3DE・rafx)は、どれも A か、重ねない。B は少数派で、
  実装の手本にできるソースは手元に無い(スライドと文書だけ)。B の実例に共通するのは「次のフレームぶんを書く置き場が、描画中の物と別にある」
  「全部を写す」の 2 つ。
- **「種類ごとの集合を、外す → 状態の固定順で適用する」形は、読んだ範囲に無い**。あるのは、順序のある列(Godot・UE・Bitsquid)か、直接の呼び出し
  (O3DE・rafx)。今の `RenderSceneUpdate` の節は Zen だけの形で、「外す時に残りの状態を捨てる」後始末はその形から出た物。
- **種類の一覧は割れている**。閉じた側(Godot・Activision)は、触る場所が多い / 硬い、という形になっている。Zen は両端が既に開いている:
  結線は登録制(`ComponentRenderBinderRegistry`)、毎フレームの入力は「機能が自分の型を定義して置く。中央の一覧は無い」(`FramePacketSet`。
  範囲に `Scene` がある)。閉じているのは間の `RenderSceneUpdate` だけ。
- **GPU 資源を描画側だけで作る形には実例がある**(Activision・Roblox・Godot の既定)。ローダーのスレッドから作る実例(Godot のテクスチャ・O3DE)は、
  デバイスかプールがロックを持つ。
- **不変のバッファを参照カウントで共有して運ぶ実例がある**(Godot の `Vector`)。基準 3 の「所有バッファ」は、写しに限らなくてよい。

### Bevy との照合(2026-11-17 追記)

読んだ物(どれも自分で本文を開いた): 実ソース(MIT / Apache-2.0。スクラッチに取った複製。2026-11-15 の main)の
`bevy_render/src/pipelined_rendering.rs`・`bevy_extract/src/extract_plugin.rs`・`sync_world.rs`・`extract_component.rs`、
PR #6503(パイプライン化)・issue #5082(Extract のコマンドを遅らせる)・issue #12144 と PR #14449 / #15320(保持型の描画 World)・
PR #15756(ID の型分け)の本文。PR のコメント欄の議論と `bevy_pbr`(メッシュ固有の Extract)は読んでいない。
O3DE は、sim と描画を重ねる設計の議論を検索したが見つからなかった(公式文書と sig-graphics-audio を検索しただけ。無いとは言い切れない)。

| 観点 | Bevy | Zen の最終形との関係 |
|---|---|---|
| 重ね方 | **モデル A**。描画の World ごと、容量 1 のチャネルで描画スレッドと受け渡す。メインは描画の World が戻るのを待ってから Extract する(`renderer_extract`。「両方のスケジュールが終わったら Extract」) | モデル B の実例ではない。持ち主を丸ごと受け渡すので、ロックも二重の置き場も無い |
| Extract の中の書き込み | entity への変更はコマンドに積むだけ。Extract のスケジュールはコマンドを適用しない(`auto_insert_apply_deferred: false`)。適用は描画スレッドのスケジュールの先頭(`apply_extract_commands`) | 「同期点で閉じ、描画の連鎖の先頭で積んだ順に適用」と同じ位置。**モデル A でも、適用を同期点から出している** |
| そうした理由(#5082) | コマンドの適用は高く、両方の World を排他で握る。大きい場面で Extract が長くなる。代案「World の間に明示の同期点を置く」は採らなかった | 同期点を短くする、という同じ理由 |
| 作る / 消す | `SyncToSubWorld` の付け外しを観測して記録(Added / Removed / ComponentRemoved)を 1 本の配列に積み、Extract の頭で積んだ順に適用(`entity_sync_system`)。ここは両方の World を握ったまま直接書く | 作る / 消すも順序のある 1 本の列。ただし描画側の ID を描画の World が発行するので、同期点の中で直接書く必要がある。Zen はゲーム側が採番するので、ここも描画側へ出せる |
| 値の運び方 | 既定の `extract_components` は、同期した entity の値を**毎フレーム全部**取り直してコマンドで入れ直す(変更の絞り込みは、読んだファイルには無い) | Zen は変更だけ運ぶ。Bevy のメッシュ固有の経路がどうしているかは未確認 |
| 保持型にした理由(#12144・#14449) | 以前は描画の World の entity を毎フレーム全部消して作り直していた(メインと同じ ID を保つため)。やめた動機は ECS の都合(entity を基礎にする計画の妨げ)で、描画の速さではない | 保持型の理由としては参考にならない |
| 保持型にして起きた事(#15756) | メインの ID と描画側の ID が別になり、取り違えのバグが出た。メイン由来の表の鍵を `MainEntity` 型にして型で分けた。#14449 自身も欠点に「どちらの World の entity か紛らわしい」を挙げている | Zen は ID をゲーム側の 1 種類だけにし、描画側のハンドルは Feature の表の中に隠す。種類ごとの型(`TRenderObjectId<Tag>`)も既にある |
| 遅延 | 描画律速の時に入力の遅れを減らすため、メインの開始を遅らせる段(フレームペーシング用)を用意している | モデル A でも遅延は論点になっている |

照合から分かったこと:
- **「コマンドに積み、描画側で積んだ順に適用する」は、Bevy がモデル A のまま、同期点を短くするために選んだ形**。モデル B のためだけの形ではない
  = B1 は、モデル A のままでも同期点の短縮として効く。
- **ゲーム側が採番する ID は、Bevy に無い利点を持つ**(作る / 消すを同期点の外で適用できる。ID が 1 種類で取り違えが無い)。
- **モデル B の、読めるソースは今回も増えなかった**(Godot・O3DE・rafx・Bevy のどれも A か、重ねない)。

### コマンドの書き方の確認: ラムダが要る場面があるか(2026-11-17 追記)

問い: 結線に見せる入口を「Feature のメソッド + 値の引数」に絞って足りるか。自由なラムダでないと書けない物があるか。

**Zen の今の適用コードを洗った結果**(`RenderObjectChangesApply.cpp` の全部・`RenderScene::ApplyUpdate`・`EngineLoop.cpp` の「6. 適用」を読んだ):
- 描画物の更新(適用の関数 15 本 + 場面の記録 5 つ)は、どれも「状態 1 つ → その種類の Feature の処理 1 つ」で、**ラムダでないと書けない物は 0**。
  運ぶ値は今の `XxxState`(所有バッファ入り)がそのまま引数になる。
- 追加の仕組みが要る物:
  - 描画側の文脈を引数に取る適用が 4 本(静的メッシュ = メッシュの表 / スキン = `MeshFeature` とメッシュの表 / エフェクト = メッシュの表 /
    植生 = `MeshletScene` とメッシュの表)。Feature が参照を持つか、メソッドの第 1 引数に文脈を受ける。
  - 宛先が Feature でない物: 風(`RenderScene` 自身)、メッシュの準備の要求と退役(`RenderMeshSystem` = scene でなく system の物)。
    B2 で資産の表(マテリアル・テクスチャ・地形)が増える。宛先の引き方は「scene の Feature」と「system の物」の 2 段が要る。
  - 2 つの Feature にまたがる物は 1 本(スキン → `MeshFeature`)。今も `SkinningFeature` の中にある。
- **ラムダでも解けない物**: 結線が bridge から値を読んでいる呼び出しが 30 種類ある(`ResolveMesh` / `ResolveMaterial` 各 4 か所、`ResolveTerrain` 3 か所など)。
  これは描画側の読みで、書き方の話ではない(B2。結果は `FrameResults` で返す)。
- 未確認: オーバーロードしたメソッドの数。`EngineLoop` の直接書き込み(粗い検索で 34 行。分類していない。B3)。

**Epic の公開文書**(UE 5.9 の Threaded Rendering / Parallel Rendering Overview / Graphics Programming Overview。調査役が本文を取得して引用を報告。
自分では本文を開いていない。4.27 の頁は 403 で読めず。ソースは読んでいない):
- マクロは「2 つのスレッドの主な通信手段」で、「入れたコードを持つ、仮想の Execute を持つローカルクラスを作る」。文書に出る名前は旧式
  (`ENQUEUE_UNIQUE_RENDER_COMMAND_XXXPARAMETER`)だけで、ラムダの形・捕まえてよい物の規則・実行順は書かれていない。
- 例に出る使い方は、資源の初期化(`InitResource` を呼ぶコマンド)、毎フレームの動的データを写して渡す(「描画スレッドが写しを所有し、消す責任を持つ」)、
  更新の処理をコマンドにする、の 3 つ = 場面の更新に限らない汎用の道具として書かれている。
- 規則は約束で守る形: 「ゲームスレッドは、作って登録した後のプロキシのメモリに触れない」「描画スレッドはコンポーネントのメモリに触れない」
  「データは、どちらのスレッドの持ち物かが明らかな別の構造体に分ける」「競合は網羅的にはテストできない。事象の順を説明できなければ競合を作っている」。
- 先行は「1 フレーム(通常の構成)」「1〜2 フレーム」。ゲームスレッドは Tick の終わりで、描画が追いつくまで止まる。全部を待つ `FlushRenderingCommands` は
  エディタの操作用で、「プレイ中に描画が完全に追いつくまで待つのは受け入れられない」。

分かったこと: Zen の描画物の更新に、ラムダが要る場面は無い。UE の文書も「ラムダだから成り立つ」とは書いておらず、任意のコードを運ぶ汎用の道具として
説明している。訂正: 前に会話で出したラムダ形の例と「4.22 でラムダに替わった」は記憶によるもので、読めた文書には無い。

### 決める点(照合の後。合意してから B0 に入る)

**3 と 4 は、下の「最終形」の節で置き換えた**(3 は調べて取り下げ、4 は「種類ごと」から「全種類で 1 本」へ)。7 の「B1 で直す」の中身も同じ節。

| # | 決める点 | 勧め | 照合 |
|---|---|---|---|
| 1 | 先行の上限 | 1 フレーム | Godot・rafx は 1。Activision は置き場 2 つ(= 1 フレーム先行)。UE は 1〜2、Saber は 2 |
| 2 | GPU 資源を作るスレッド | 描画側だけ + フレームごとの予算。ローダーから直接作る形は、律速が測れてから(その時はプールをチャンク式にしてロックを持つ) | 描画側だけ = Activision・Roblox・Godot の既定。ローダーから = Godot のテクスチャ・O3DE(どちらもロックあり) |
| 3 | 種類の一覧の持ち方 | **閉じた構造体をやめ、種類ごとの変更を `FramePacketSet` の Scene 範囲の型にする**(機能が自分の型を定義して置く。中央の一覧なし)。前の勧め「閉じた一覧を 1 か所に」は取り下げる | 開いている = O3DE・rafx・UE・Saber。閉じている = Godot・Activision(触る場所が多い / 硬い)。Zen の両端と `FramePacketSet` は既に開いている。**未確認**: 同期点の外の適用(即時の解放・`Reset`・デストラクタ・テスト)を `FramePacketSet` に載せられるか。B1 の最初に調べる |
| 4 | 変更の並べ方 | **種類ごとの、順序のある列にする**(作る / 置き換える・外す・選択を、積んだ順に適用)。前の勧め「固定順のまま、後始末の規則を決める」は取り下げる | 順序のある列 = Godot(全種類で 1 本)・UE・Bitsquid。今の固定順は読んだ範囲に無い。全種類で 1 本にするか種類ごとにするかは、種類をまたぐ順序の依存があるかで決まる(髪のグルーム → インスタンスは同じ Feature の中。ほかは B1 で洗う) |
| 5 | 描画の連鎖 | 専用スレッドのまま | Godot・rafx・Activision・Roblox・Unity・UE が専用。ジョブの連鎖は Naughty Dog・Destiny |
| 6 | packet の大きいデータ | 不変のバッファは、スレッド安全な参照カウントで共有してよい(髪のグルーム・エフェクトのカーネル)。描画側の持ち物の参照(`TerrainGenerationRef`)は載せない | Godot は `Vector`(参照カウント付き)をコマンドに積む。Naughty Dog は毎フレーム写す |
| 7 | 今日の「残りの結線」の実装(未コミット) | 残す。B1 で 3・4・6 の形へ直す | 基準 1 は満たしていて、テストも通っている。ただし 3 と 4 の形が変わるので、節の型と適用のコードは書き直しになる(結線の中身 = 値の作り方は残る) |

### 最終形: 変更は 1 本の、順序のあるコマンド列(2026-11-16 提案。2026-11-19 合意。実装の状況は下の「実装の状況」)

上の「決める点」の 3 と 4 は、この節で置き換える。3(種類ごとの変更を `FramePacketSet` の Scene 範囲の型にする)は、調べて取り下げた:
- `FramePacketSet` は「同じ型は範囲のキーごとに 1 つ」で、置く側に一覧は無いが、**適用する側は型を名指しして順に呼ぶ**
  (`EngineLoop::ExtractFrame` の「6. 適用」= scene の更新 → 準備の要求 → 退役 → スキニング、が手書き)。種類ごとの型にすると、
  この手書きの一覧が 17 行になるだけで、基準 4 は満たせない。
- `FramePacketSet` は RenderIntegration にあり、Feature(Renderer)からは見えない。Feature が自分の型を引く形は、層が逆になる。

#### 調べて確かめた事(確認済みの事実)

| 問い | 答え | 根拠 |
|---|---|---|
| 同期点の外の適用は何があるか | (1) 結線の破棄と `Reset`(バリアの中)。(2) `SyncPointApply::Immediate`(既定の引数)= テストと、`PreviewViewportSession`・`AssetThumbnailSubsystem`。フレーム駆動(`Deferred`)は `EngineLoop` だけで、エディタ World とゲーム World の 2 つを名指ししている | `RenderSceneBinder.cpp:104-107`・`:859-883`・`:544-548`、`PreviewViewportSession.cpp:866`、`AssetThumbnailSubsystem.cpp:499-514`、`EngineLoop.cpp:3053-3063`・`:3130-3176` |
| 種類をまたぐ順序の依存はあるか | 描画物どうしには無い。各 Feature の適用が受け取るのは、自分の節と、資産の表(`RenderMeshSystem`)・`MeshFeature`・`MeshletScene` だけで、ほかの種類の描画物の表を引かない。順序が要るのは (a) 髪のグルーム → インスタンス(同じ Feature の中)、(b) 資産 → 描画物(準備済みの資産だけを指す)、(c) 描画物 → 資産の退役、(d) 変更 → 毎フレームの入力(スキニング) | `RenderScene.cpp:139-209`、`RenderObjectChangesApply.cpp`、`FramePacket.h:512`・`:544` |
| 解放した番号を「次の同期点まで保留」しているのは何のためか | 節の適用が「外す → 状態」の固定順だから。適用の完了を結線へ返す往復(`CompleteUpdate` → `CommitSyncPoint`)も、このためにある。積んだ順に適用するなら、世代つきの ID だけで足り、保留と往復は要らない | `ComponentRenderBinder.h:62-66`、`RenderSceneBinder.cpp:584-588` |
| Godot 4.2 の列の実装 | 型を消したコマンド(仮想の `call()`)を 1 本のバイト列に積み、積んだ順に呼んで、呼んだ後にデストラクタを呼ぶ。作る時は、呼んだ側が ID(RID)を確保して、初期化をコマンドで積む。更新は粒の細かいコマンド(`instance_set_base` / `instance_set_transform` / `multimesh_set_buffer` / `multimesh_instance_set_transform`)。適用の失敗は描画側でログを出して戻るだけで、ゲーム側へは返さない(`ERR_FAIL_NULL`) | `E:\godot` の `core/templates/command_queue_mt.h`(`CommandBase` / `_flush`)、`servers/server_wrap_mt_common.h`(`FUNCRIDSPLIT`)、`servers/rendering/rendering_server_default.h`、`servers/rendering/renderer_scene_cull.cpp:511-513` |

#### 形

**保持型の物(描画シーンの描画物・場面の記録・資産の表)への変更は、全種類・全 scene で 1 本の、順序のあるコマンド列で運ぶ。**
照合: Godot(上の表。自分で読んだ)、UE(公式文書の範囲: 描画コマンドを積む)、rafx の可視性(コマンドの列を extract の頭で適用。調査役の報告)。
毎フレームの入力(視点・スキニング・デバッグ線・ギズモ)と要求(ピック・撮影)は、今の `XxxFramePacket` のまま。

| 項目 | 規則 |
|---|---|
| コマンド | 値だけの小さい struct。**その種類の Feature が、自分のヘッダで定義する**(宛先の Feature を型で宣言する)。適用は Feature のメンバ(`Apply(const XxxCommand&)`)。中央の一覧は無い |
| 列 | 型を消して 1 本の線形バッファに積む(適用の関数とデストラクタの関数を一緒に持つ)。列の型は Renderer に置く。積めるのはゲームスレッドだけ(ロックなし) |
| 積む時 | いつでもよい(同期点の中に限らない)。宛先の scene は、コマンドごとに世代つきで持つ(破棄済みの scene 宛ては、適用の時に捨てる) |
| 渡す時 | 同期点の締めで、積まれた列を `FramePacketSet` の 1 つの packet(フレーム範囲・変更)へ移して公開する。ゲーム側は、すぐ次の列へ積み始める |
| 適用 | 描画の連鎖の先頭で、**積んだ順に、ちょうど 1 回**。その後に毎フレームの入力を読む(順序の規則は「コマンドが先、入力が後」の 1 つだけ) |
| ID | ゲーム側が種類ごとの型で採番する(今のまま)。解放した番号はすぐ再利用してよい(世代で見分ける)。保留と、適用の完了を返す往復は無くす |
| 1 種類のコマンド | 基本は `Set`(無ければ作り、あれば置き換える)と `Remove`。選択できる種類は `SetSelected`。**載せるデータが違う更新は、旗でなく別のコマンドにする**(姿勢だけ・定数だけ・入力だけ) |
| 資産 | 同じ列に積む(準備の要求・退役・マテリアルの値)。資産 → 描画物 → 退役の順は、**積む順で成り立つ**: 結線は準備済みの資産だけを指し、差し替えか取り外しを積むまで資産をピンで生かすので、退役は必ずその後に積まれる。準備の結果だけは `FrameResults` で戻る(要求と結果は、もともと往復する物) |
| 失敗 | 適用の失敗は、描画側でログ(契約違反は assert)。その描画物は「無い」ままにして、表の枠は残す。同じ ID の次の `Set` が、もう一度作るのを試す。ゲーム側へは返さない |
| 同期点の外 | 寿命の操作(scene・結線の破棄、`Reset`)はバリア: 描画を待ち、積まれた列をその場で適用してから行う。テストとツールは、描画スレッドを持たない構成で同じ「その場で適用」を使う(= 基準 6 の単一スレッドの経路と同じコード)。プレビューとサムネイルの scene は、同じ列に積む(自前の即時適用をやめる) |
| 大きいデータ | コマンドが所有する(move で渡す)。複数の描画物が共有する不変のバッファ(髪のグルーム・エフェクトのカーネル)は、スレッド安全な参照カウントで共有する |

これで消える物: `RenderSceneUpdate` の節と `IsEmpty` / `Clear`、`RenderScene::ApplyUpdate` の手書きの振り分け、`RenderObjectIds` の一覧と
`CommitSyncPoint`、`CompleteUpdate`、「外す時に残りの状態を捨てる」後始末(3 つの実装と、無い 4 か所)、`hasDefinition` / `forceReacquire` /
`sourceUnchanged` / `requestCapture` / `hasSelection` の旗、髪とポストプロセスの固定の適用順、`EngineLoop` の適用の順の手書き。
種類を足す時に触るのは、その種類の Feature と結線のファイル、Feature の登録(`RenderScene`。今もある)、結線の登録(今もある)。
受け渡しのための共有ファイルは 0 になる(今は 7 か所。上の「6 か所」は `CommitSyncPoint` の数え漏れ)。

Godot と変える所: Godot は呼び手がどのスレッドでもよい(列にロック)。Zen はゲームスレッドだけが積む(ロックなし。ワーカーが作った値は、
同期点でゲームスレッドが積む = 今と同じ)。Godot は戻り値を待つコマンドを持つ。Zen は持たない(基準 1: ゲーム側は描画側を読まない)。

取らなかった形:
- scene ごとに 1 本: 資産は全 scene の共有物なので、「全 scene の変更の後に退役」を段として手で書くことになる(今の `EngineLoop` と同じ)。
  1 本なら積む順で成り立つ。照合先(Godot・UE)も 1 本。
- 種類ごとに 1 本: 種類をまたぐ順序は要らないので動くが、適用する側が種類を列挙することになる(上の取り下げの理由と同じ)。

#### 全種類を当てた表

| 種類 | コマンド | 収まるか | 残る事 |
|---|---|---|---|
| ライト(点・スポット・平行) | `Set` / `Remove` | 収まる | — |
| 静的メッシュ | `Set` / `SetTransform` / `Remove` / `SetSelected` | 収まる | 選択を一覧の入れ替えから描画物ごとへ。マテリアルの持ち方(下の ※1) |
| スキンメッシュ | `Set` / `Remove` / `SetSelected`(ポーズは入力のまま) | 収まる | 同上 |
| 空・環境光・風・雲・霧(場面に 1 つ) | 記録ごとに `Set` / `Clear` | 収まる | 「最後に同期した物が勝つ」は結線のまま |
| 局所の霧・反射プローブ・デカール | `Set` / `Remove`、プローブは `RequestCapture` | 収まる | 上限を超えた時の扱いを「次の `Set` で試す」に揃える(今は霧だけ)。デカールは ※1 |
| ポストプロセス(volume・カメラ・レイヤ) | 記録ごとに `Set` / `Remove`(鍵は entity の値) | 収まる | 鍵だけ ID でなく entity の値(3 つの記録を描画側が entity で突き合わせるため) |
| 海 | `Set` / `Remove` / `SetSelected` | 収まる | ※1 |
| 地形 | `Set`(資産はキー)/ `Remove` / `SetSelected` | **今は収まらない** | 地形の GPU 実体の表が結線層(`RenderResourceBridge`)にあり、packet が保持(`TerrainGenerationRef`)を運んでいる。表を描画側へ移す(※2) |
| 川・道路 | `Set`(断面列を所有)/ `Remove` / `SetSelected` | 収まる | ※1 |
| 髪 | `CreateGroom` / `RemoveGroom` / `SetInstance` / `RemoveInstance` | 収まる | グルームの中身は参照カウントの共有バッファへ。順序は積む順 |
| エフェクト | `Create`(定義)/ `Rebuild`(定義)/ `SetInstance` / `SetRendererMaterial` / `SetRendererMesh` / `SetInput` / `Remove` | 収まる | ※1 |
| 植生(散布・ペイント・焼き込み配置・実行時生成) | `Create`(メッシュのキー・元データ・形を決める値・定数)/ `SetConstants` / `Remove` / `SetSelected` | **条件つき** | `FoliageScatterDesc` を「元データ」「形を決める値」「定数」に分ける。形を決める値(インポスタの有無 = 部品の値 `ImpostorDistance > 0`)が変わる時は、結線が `Create` を積む(描画側の判断の先読みではなく、コマンドの型の約束になる)。接地の高さ場は、地形の GPU の値を結線が読んで書き換えている(`FoliageScatterBinder.cpp:215-225`)→ 地形のキーとずらし量で運ぶ(※2) |

- ※1 **マテリアル(5 種類)**: 今は、結線が同期点の中で `MaterialSystem` へ書いて、PSO のハンドルとパラメータの位置を packet に載せている。
  B では、コマンドがマテリアルのキーを運び、適用側が引く形になる。**キーの形(資産 + 頂点の経路 + 上書きの有無)と、Dynamic Material Instance の
  扱いは、この節では設計していない**。§7-6 の続き(段 B2)で、別に設計して照合する。
- ※2 **地形の資産**: メッシュ(`RenderMeshSystem`)と同じ形 = 表は描画側、鍵は Guid + 世代、準備は要求と結果。これも B2。

#### まだ確かめていない事

- 植生の「形が違う」条件の全部(`TryUpdateInPlaceWithMesh` の中。読んだのはインポスタの有無と元データの旗だけ)。
- サムネイルとプレビューが、同じ tick の中で「結線 → 描画」を前提にしていないか(列に積む形だと、適用は次の描画の頭になる)。
  → 確かめた(下の「B1 (4)」): 更新は同期点より前の tick なので、同じフレームに収まる。
- `RenderSceneUpdate` の中身を直接見ているテストの数(列を型で数える / たどる口へ書き直す量)。
- レベルを開いた時のコマンドの数と時間(今の節の配列と同じ量を運ぶので、増えない見込み。未計測)。
- UE は公式文書の範囲。rafx の行は調査役の報告。

#### 段取りの直し

B1 を次に置き換える: (1) 今の挙動を固定するテストを足す(「状態を積む → 外す」が同じ同期点に並ぶ場合。ライト・静的メッシュ・スキン・
World Partition の受け手には後始末が無く、外した物が残る読みになる = **再現は未確認**)。(2) 列と、ライト・髪・静的メッシュの 3 種類
(値だけ / 順序が要る / 資産と選択がある)を移す。(3) 上の表のとおりに残りを移し、`RenderSceneUpdate` を消す。(4) プレビューとサムネイルを
列へ。地形と植生の高さ場とマテリアルは B2。B0・B2〜B5 は変えない。

### 合意した事(2026-11-19)

ユーザーの「やって」で、次の形で進める事にした。
- 最終形は、上の「1 本の、順序のあるコマンド列」。
- 結線に見せる入口は **「Feature のメソッド + 値の引数」**(`commands.Push<u8"名前">(&Feature::Method, 値...)`)。自由なラムダの入口は作らない
  (要る場面が出たら、Renderer の中だけに置く。上の「コマンドの書き方の確認」)。「コマンド = 値だけの struct + `Apply`」の表記は、この形で読み替える。
- マテリアルのキーの設計は B2 へ回す(B1 の間は、解決済みの値 = PSO のハンドルとパラメータの位置を、コマンドの引数に載せたままにする)。
- 順番は B0 → B1 (1) 固定テスト → B1 (2) 列 + ライト・髪・静的メッシュ → B1 (3)(4) → B2 以降。

### 実装の状況(2026-11-19)

**B0(ゲートを基準 1 の物差しにする)= 実装済み。**
- `RenderSceneWriteGate` に「同期点の窓の中の利用」の表を足した。`NoteRenderSideAccess(site)` = ゲーム側が描画側の持ち物を読んだ / 書いた所で呼ぶ
  (assert しない。数えるだけ)。`NoteWrite` / `NoteSharedServiceUse` も、窓の中では同じ表に数える。バリアの中・描画の連鎖のスレッド・
  `RenderChainWorkScope` の中は数えない。窓の中の計数は `SetInWindowCounting(true)` の間だけ(既定は数えない = 呼び出しの多い入口の負荷を 0 にする)。
- 入口: 結線層の bridge(`RenderResourceBridge`)の、描画側に触る 31 の入口の全部。毎フレームの直接書き込み(サンプラ設定・
  Material Parameter Collection・Dynamic Material Instance)も bridge の入口なので、ここで出る。
- 「描画の連鎖が別にあるのに、ゲームスレッドが描画側の仕事を走らせた」も数える(`RenderChainWorkScope` の site 付きの形 →
  `NoteRenderWorkOnGameThread`)。付けた所: `RenderSystem::BeginRenderFrame`・`EngineLoop::ExtractFrame` の適用・結線層のその場の適用。
  描画の連鎖が無い(単一スレッド)時は数えない(基準 6 の経路は、全部が同じスレッドで正しい)。
- 出力: `stats.SceneWrites N` が、窓外書き込み(`[SceneWrites]`)に加えて、窓の中の利用(`[SceneAccess]`。site ごとの回数と合計)を出す。
- 数として出ない物(型の話なので、数えられない): packet が保持(`TerrainGenerationRef`)を運ぶ事、結線が bridge から受け取ったポインタの先を読む事
  (bridge の入口の回数としては出る)、GPU 資源の持ち主のスレッドの付け替え。

**B1 (1) 固定テスト = 実装済み。再現した。**
`RenderSceneBinder.StateThenRemoveBeforeApplyLeavesNoObject`: 「状態を積む → 外す」が適用の前に並ぶと、節を固定順(外す → 状態)で適用していた形では、
外したライトが残った(移行の前のコードで失敗を確かめた: 0 を期待して 1。番号の再利用を重ねると 1 を期待して 2)。
実行時にこの並びが起きるのは、同じ同期点までの間に「足す → 外す」が続く経路(World Partition のセルを足してすぐ外す、など。ライトの結線だけでは、
1 回の同期点の中で World の状態が変わらないので起きない)。コマンドへ移した後は通る。

**B1 (2) 列と、ライト・髪・静的メッシュ = 実装済み。**

| 物 | 場所 |
|---|---|
| 列 | `ZnRenderer/RenderCommandList.h`(`RenderCommandList` / 1 つの scene 宛てに積む口 `RenderSceneCommands` / 名前の型 `RenderCommandName`)。型を消したコマンドを、64 KiB のブロックに積んだ順で置く(置いた後は動かさない)。積めるのは値だけ: ポインタ・`Span`・`StringView`・非 const 参照の仮引数は `static_assert` で弾く |
| 置き場 | `RenderSystem::PendingCommands()`(ゲームスレッドが積む。全 scene で 1 本)。`TakePendingCommands` / `ApplyCommands` / `ApplyPendingCommandsNow`(バリア・その場の適用) |
| 受け渡し | `RenderCommandsFramePacket`(フレーム範囲・変更)。`PublishRenderCommands`(同期点の締めで列ごと移す)→ 公開 → `ApplyRenderCommands`(scene の更新・資産の退役・スキニングの入力より前) |
| 宛先の引き方 | scene の Feature = `kFeatureName` の型キー(`RenderScene::FindFeatureByKey`)。`RenderScene` 自身も宛先にできる。宛先の scene が破棄済み / 世代違いなら、適用せずに捨てる |
| ライト | `PointLightFeature::Set` / `Remove`(Spot・Directional も同じ) |
| 静的メッシュ | `MeshFeature::SetStaticMesh` / `SetStaticMeshTransform` / `RemoveStaticMesh` / `SetStaticMeshSelected`。資産の表は Feature が参照で持つ(`SetMeshSystem`)。選択は一覧の入れ替えをやめて、描画物ごとの印にした |
| 髪 | `HairFeature::CreateGroom` / `RemoveGroom` / `SetInstance` / `RemoveInstance`。固定の適用順と「外す時に残りの状態を捨てる」後始末は無くなった(積む順で成り立つ) |
| 結線 | `LightBinder` / `GroomBinder` / `StaticMeshBinder` / `WorldPartitionRenderSink` が `context.commands.Push<u8"名前">(&Feature::Method, 値...)` で積む |
| 消した物 | `RenderSceneUpdate` のライト 3 つ・静的メッシュ・髪の節と状態の型、各 Feature の `ApplyChanges`(この 3 種類の分) |

**B1 (3) 残りの 12 種類と、`RenderSceneUpdate` の削除 = 実装済み(2026-11-20)。**

保持型の物への変更は、全種類がコマンド列だけを通る。`RenderSceneUpdate`(節)・`RenderScene::ApplyUpdate`・`SceneUpdateFramePacket` /
`ApplyFrameSceneUpdate`・結線の core の `TakePendingUpdate` / `CompleteUpdate`・各 Feature の `ApplyChanges` は消した。

| 種類 | コマンドの宛先(Feature のメソッド) |
|---|---|
| スキンメッシュ | `SkinningFeature::SetSkinnedMesh` / `RemoveSkinnedMesh` / `SetSkinnedMeshSelection`(選択は一覧の入れ替えのまま) |
| 空・環境光・雲・霧(場面に 1 つ) | 元からある設定のメソッドをそのまま積む: `SkyAtmosphereFeature::SetParameters` / `ClearParameters`、`SkyLightFeature::SetProceduralScale`、`VolumetricCloudsFeature` / `VolumetricFogFeature` の `SetParameters` / `ClearParameters` |
| 風 | `RenderScene::SetWindSettings`(宛先が scene 自身のコマンド。「無し」= 既定値を積む) |
| 局所の霧・反射プローブ・デカール | `VolumetricFogFeature::SetFogVolume` / `RemoveFogVolume`、`ReflectionProbeFeature::SetProbe` / `RemoveProbe`、`DecalFeature::SetDecal` / `RemoveDecal` |
| ポストプロセス | 元からある書き手をそのまま積む: `PostProcessVolumeFeature::UpsertVolume` / `RemoveVolume` / `UpsertCamera` / `RemoveCamera` / `SetEffectLayer` / `RemoveEffectLayer` |
| 海・地形・川・道路 | `OceanFeature::SetOcean` / `RemoveOcean` / `SetOceanSelected`。地形・川・道路(`SplineMeshFeature`)も同じ 3 つ組 |
| エフェクト | `EffectFeature::SetEffect(EffectState)` / `RemoveEffect`(状態の型は `EffectFeature.h` へ移した) |
| 植生(4 つの結線が共有) | `FoliageFeature::SetScatter(FoliageScatterState)` / `RemoveScatter` / `SetScatterSelected`(状態の型は `FoliageFeature.h` へ) |

移行で変えた事と、その理由:
- **同じ scene の中の相手は、Feature が参照で持つ**。コマンドは「メソッド 1 つ + 値の引数」なので、適用の時に相手を引数で渡せない。
  `SkinningFeature::BindScene(MeshFeature, 資産の表)`・`FoliageFeature::BindScene(MeshletScene, 資産の表)`・`EffectFeature::SetMeshSystem` を
  `RenderScene` が作る時に呼ぶ(静的メッシュの `MeshFeature::SetMeshSystem` と同じ形)。`FoliageFeature` は `kFeatureName` を宣言して登録した。
- **選択は、作るコマンドの後に積む**。節の頃は「状態 → 選択」の固定順だったので、結線は「番号を採る → 選択を積む → 状態を積む」と書いていた
  (海・地形・川・道路・植生の 7 か所)。積んだ順に適用すると、無い ID への選択は何もしないので、「作る → 選択」に書き直した。
- **「外す時に、残っている状態を捨てる」後始末は消した**(`ReleaseRenderObject` の `erase_if`、ポストプロセスの `RemovePostProcessRecord`)。
  節の固定順(外す → 状態)を補うための物で、積んだ順なら要らない。固定テスト `RenderSceneBinder.FogVolumeStateThenRemoveBeforeApplyLeavesNoObject` を足した。
- **番号の台帳の保留を消した**(`CommitSyncPoint` と「次の同期点まで再利用しない」)。外した番号は、すぐ次の描画物に使ってよい:
  「外す(古い世代)→ 作る(同じ番号の新しい世代)」は積んだ順に届き、適用側の表(`RenderObjectTable::Prepare`)は世代で遅着を弾く。
- **ポストプロセスの Effect のレイヤ**: 節の頃は、同じ同期点で同じ Entity の Effect が続くと、積んである 1 件を上書きしていた。コマンドは
  1 件ずつ写しを持つ(同じ Entity の Effect が N 個同期されると、写しも N 個。最後の 1 つが残る)。Effect は Entity に数個なので、そのままにした。
- noexcept のメソッド(空・雲・霧の設定、風)も積めるように、`Push` に noexcept のメソッドのポインタを受ける口を足した。

まだ残っている物(B1 (4) 以降):
- 宛先は scene の Feature(と scene 自身)だけ。system の物(資産の表)を宛先にする口は未実装 = メッシュの準備の要求と退役は、今の packet のまま。
  適用の順は「コマンド → 準備の要求 → 退役 → スキニングの入力」。
- 適用する場所は今までと同じ(公開の直後に、同期点の中でゲームスレッドが適用する)。描画の連鎖の先頭へ移すのは B4 / B5。
- 入口の `static_assert` は引数の型そのものしか見ないので、構造体の中のポインタや `Span` は弾けない。今ある物は 2 つ:
  エフェクトの Part の記述(`EffectPartDesc` の `Span`。使わない約束で、適用側が所有バッファへ張り直す)と、植生の記述の
  メッシュの欄(`FoliageScatterDesc::mesh`。使わない約束で、メッシュはキーで運ぶ)。植生の元データは所有の配列で運んでいる。

**B1 (4) プレビューとサムネイルを同じ列・同じ同期点へ = 実装済み(2026-11-20)。**

プレビュー窓(`PreviewViewportSession`)とサムネイル(`AssetThumbnailSubsystem`)の World は、自分で flush / 適用しない。フレーム駆動側
(`EngineLoop`)が、エディタ / ゲームの World と同じ同期点・同じ手順で流す。その場の適用(`SyncPointApply::Immediate`)を使うのは、
テストとツールと、バリア(結線の破棄・`Reset`)だけになった。

| 物 | 形 |
|---|---|
| World の一覧 | `WorldRenderAttachment::Live()`(生きている描画添付。作った順。ゲームスレッド専用)。フレーム駆動側は名指しの 2 つ(エディタ / ゲーム)→ そのほか、の順に同じ手順を回す |
| 遅延破棄の flush | 遅延破棄の同期点(`EngineLoop` の PreDraw の前)で、全部の World |
| 結線の flush | `ExtractFrame` の 1 で、全部の World を `Deferred` で。コマンドは 1 本の列に積まれ、同じ `PublishRenderCommands` → `ApplyRenderCommands` で適用される |
| スキニングの入力 | 持ち主は「ポーズの供給元と LOD の視点」だけ頼む(`WorldRenderAttachment::RequestSkinFrame`。毎フレーム、同期点より前)。求めるのは同期点(`BeginFrame(Deferred)`)。`SkinFramePacket` は scene ごとに置き、適用は全部を回す |
| 資産の準備・退役・結果 | `MeshPrepareFramePacket` / `MeshRetireFramePacket` を全部の World について置く。準備の結果(`OnMeshPreparationResults`)も全部の World へ配る = プレビューも、メッシュの GPU 実体とマテリアルの PSO を「頼んで待つ」経路になった |
| プレビューのステージ(`PreviewScene`) | 空・キーライト・雲なし・GI ベイク対象外・環境キューブとその向きは、結線と同じ列へのコマンド(キーライトの番号は、結線と同じ台帳から採る)。scene を作る / 壊すはバリア |
| サムネイルの撮影の待ち | 準備を頼んで待っているメッシュ(`RenderResourceBridge::PendingMeshPreparationCount`)と PSO 待ちのマテリアル(`PreparingMaterialCount`)が、2 フレーム続けて 0 になるまで撮らない(1 回の 0 では、その後の同期点が次の準備を頼むことがある) |

確かめた事(上の「まだ確かめていない事」の 2 つ目): プレビューとサムネイルの更新は PreRender の tick で、`ExtractFrame` より前。同じ tick の同期点が
拾うので、「結線 → 描画」が同じフレームに収まる順は変わらない。変わったのは、メッシュと PSO が頼んでから数フレーム後に出る事(上の撮影の待ちで吸収)。
実機(エディタ + Debug のランタイム。重ねない / 重ねる の両方): 静的メッシュ・スキンメッシュ・マテリアル・エフェクト・プレハブのプレビューが出る。
サムネイルは 3 件送信。assert なし。

この段で見つけて直した、以前からの問題:
- **窓を持たない viewport の撮影(サムネイル)が、メインの窓が隠れている間は止まっていた**。相乗り先がオーバーレイ窓(= メインの窓)固定で、
  エディタが別のタブ(アセットの編集)を前に出すとその窓は描かれない。撮影の要求は消費されるので、サムネイルは時間切れで中止になっていた
  (アセットを開いた時のサムネイルは、いつもこの状態)。相乗り先を「そのフレームに描く窓」から選ぶ形にした(`UiRenderer::BeginFrame` に描く窓の一覧を渡す。
  オーバーレイ窓が描かれるならそれ、隠れていれば最初に描く窓)。
- **重ねるモードで、プレビューの scene を作ると assert**(GPU 資源の持ち主のスレッドの契約違反)。scene の生成はフレームの途中(エディタの要求の処理)に
  起きるので、`PreviewScene` の ctor / dtor をバリアで囲った。

残っている物:
- プレビューのコントローラが描画側を直接触る所は、そのまま: エフェクトのプレビュー(`EffectFeature` の `SetStatsEnabled` / `SetSimulationPaused` /
  `SetHiddenParts` / `RequestSnapshot` と、統計・スナップショットの読み出し)、環境キューブの解決(`Bridge().ResolveTextureCube`。資産の準備 = B2)。
- 既定の環境(`Engine/Content/Preview/DefaultEnvironment.cooked.znasset`)は、手元の cooked が古くて読めない(decode 失敗の警告。この段の前から)。

### やらないこと

- 複数の view を並列に組む(別の課題。§3.3)。
- 描画側の中の段の分割(extract / prepare / submit を別スレッドにする)。
- エディタの即時 GPU 操作(地形ツール)を packet にする。

## 8. ジョブシステム: 短期・長期・待機の扱い

2026-09-12 追記。以下も設計提案であり未実装。

推奨は、共通の task / dependency API の下で、フレーム用 CPU work、背景 CPU work、blocking work の実行方針を分けること。
長期処理は AsyncOperation のような寿命・進捗・cancel を持つ上位処理として表し、その内部を短い job と外部完了 event に分解する。
「数秒かかるセルロード」を一つの worker 関数として数秒占有させる必要はない。

| 区分 | 例 | 推奨する扱い |
|---|---|---|
| フレーム用 CPU | アニメ評価、カリング、描画 command 記録 | 短く分割、依存 graph、フレームの実行余力を確保 |
| 背景 CPU | 展開、decode、cell 準備 | 分割して継続。同時実行数と未処理 bytes に上限 |
| blocking / 分割不能 | 同期 file API、外部 SDK の重い一呼び出し | 小さな専用 executor に隔離。CPU-heavy なものの同時実行は特に制限 |
| 外部完了待ち | 真の非同期 I/O、GPU fence | 完了 event → continuation。待ちのために CPU worker を一つずつ占有しない |
| 所有スレッドでの確定 | World attach、描画資源生成、scene 更新 | GT / RT の指定された公開点で予算付き適用 |

フレーム／背景の区分は優先度と直交する。背景の cell 処理でも、プレイヤー到着が迫れば urgency は上がる。
必要な前提タスクにも要求の urgency を伝え、待ち時間を短くする。ただし重要度を上げても実行中の長い関数は途中で止まらない。
背景を永久に飢餓状態にしない方針と、先読み距離・締切に応じた投入制御も必要である。

### 8.1 Zen の既存実装は生かせる

TaskSystem は LaunchAfter、WhenAll、TaskEvent、TaskGraph、TaskPipe、GT / RT / RHI の named target を既に持つ。
これらを共通 API とし、下位の実行区分・待機規則を拡張する。fiber scheduler の全面導入を最初の条件にしない。
[TaskSystem.h:212](E:/Zen/Engine/Sources/Core/Public/ZnCore/Tasks/TaskSystem.h:212)。

TaskPriority の High / Normal / Background* は一つの ThreadPool にあり、次の取り出し順を変える。
work.function() は return まで実行される。全 worker が長い Background 関数を開始した後に High を投入しても、その関数を job scheduler が中断することはない。
OS の thread preemption と job scheduler の task 選択は別である。
[ThreadPool.cpp:193](E:/Zen/Engine/Sources/Core/Private/Tasks/ThreadPool.cpp:193)、
[ThreadPool.cpp:223](E:/Zen/Engine/Sources/Core/Private/Tasks/ThreadPool.cpp:223)。

したがって CPU worker の総数を管理しつつ、背景 job を実行できる worker 数を制限し、一部はフレーム用として確保する構成を推奨する。
背景を許す worker もフレーム job を優先できるが、切替は現在の job の終了・明示 yield 点になる。
最初は既存 ThreadPool を使った少数の背景 pool でもよい。ただし両 pool が個別に全 CPU 分の worker を作らない。
GT / RT、物理・外部ライブラリの内部 worker、blocking executor も含めて全体の runnable CPU 負荷を調整する。
pool 分離だけではメモリ帯域・cache 競合までは分離できない。

**二つの TaskSystem を作るだけでは隔離が完成しない。** 現行 TaskGroup::Launch / ParallelFor / TaskPipe::Launch は、呼び手が何らかの worker なら Worker 宛処理を inline 実行する経路を持つ。
新しい実行区分を追加するときは、その判定に pool / execution domain の適合性を含め、フレーム worker 上で背景・blocking work が inline 実行されないようにする。
[TaskSystem.cpp:1280](E:/Zen/Engine/Sources/Core/Private/Tasks/TaskSystem.cpp:1280)、
[TaskSystem.h:531](E:/Zen/Engine/Sources/Core/Public/ZnCore/Tasks/TaskSystem.h:531)、
[TaskSystem.cpp:1341](E:/Zen/Engine/Sources/Core/Private/Tasks/TaskSystem.cpp:1341)。

### 8.2 Wait / fiber / coroutine

Zen の worker 上の Wait は、現在の pool の別 work を実行する。その対象に長い Background work があると、待っていた処理が完了しても、拾った work が戻るまで Wait から戻れない。
また現行実装は、待ち対象が未完了で実行可能 work がない場合に check 失敗するため、外部 I/O 完了を待つ汎用的な worker Wait としては使えない。
GT / RT 等の外部スレッドからの通常 Wait が同じように背景 job を拾うわけではない。
[TaskSystem.cpp:240](E:/Zen/Engine/Sources/Core/Private/Tasks/TaskSystem.cpp:240)、
[ThreadPool.cpp:177](E:/Zen/Engine/Sources/Core/Private/Tasks/ThreadPool.cpp:177)。

基本は依存関係・continuation とする。worker 内の同期 Wait は原則避け、残す場合は子 task 等の適切な依存集合と実行区分に制限した契約を別途用意する。
単に低優先度を除外するだけでは、循環依存や再入による問題は解消しない。
UE も依存 graph を推奨し、5.5 で無関係な仕事を拾う BusyWait を非推奨として、待機時の standby worker 起床へ移行した。
Zen に oversubscription をそのまま導入する提案ではなく、任意の仕事を拾う Wait を安全性・レイテンシの根拠にしないための参考である。
[Epic: Tasks System](https://dev.epicgames.com/documentation/unreal-engine/tasks-systems-in-unreal-engine?lang=en-US)。

fiber は scheduler が認識する待ちで実行を中断し、worker を解放する手段になる。coroutine は長期処理を非同期の段階として記述しやすくする。
いずれも計算ループや通常の blocking syscall を自動的に短い処理へ変換しない。計算の分割点・await/yield 点・再開先を明示する必要がある。
まず既存 TaskEvent / continuation で成立させ、深い同期 call chain の維持が必要な場合に fiber の費用を評価する。

### 8.3 WorldPartition への適用

```text
CellLoadOperation（複数フレームにまたがる状態・所有データ）
  I/O 発行 → 完了 event
  → 背景 CPU の decode / validate jobs
  → GT の予算付き attach
  → RT の資源準備・描画更新投入
  → 必要な準備完了を確認して Active
```

operation が cell request generation、資源 lease、未公開 bytes、進捗、cancel を持つ。
実行開始後の中断は協調的な cancel 確認と次段の抑止で行い、実行中関数を強制終了しない。
frame arena やスタック参照を複数フレームの continuation に持ち越さない。短命 task と長命 operation は同じ API を利用できるが、データ寿命は異なる。

現行 ResourceManager は一つの専用 thread で file read と decode を連続実行し、GT の PumpLoads で確定する。
この所有権分離は保持し、WorldPartition 導入に合わせて I/O と decode の段階を分ける。
IoService 側には worker に同期 I/O を逃がす実装があるが、現時点の DirectStorage backend は未実装である。
[ResourceManager.cpp:64](E:/Zen/Engine/Sources/Engine/Private/Assets/ResourceManager.cpp:64)、
[IoService.cpp:8](E:/Zen/Engine/Sources/Io/Private/IoService.cpp:8)。

AsyncReadHandle の coroutine 再開は Complete の呼出側で直接行われる。co_await の後が自動的に GT / RT へ戻る契約はないので、scheduler への再投入・再開 target を明示する。
named target も API があるだけで自動実行はされない。EngineLoop は現在 GT を登録しているが、利用開始時には適切な frame 境界へ予算付き Pump / commit を組み込む必要がある。
[AsyncAssetLoader.cpp:31](E:/Zen/Engine/Sources/Asset/Private/AsyncAssetLoader.cpp:31)、
[EngineLoop.cpp:457](E:/Zen/Engine/Sources/Entry/Private/EngineLoop.cpp:457)。

先行改善は、実行区分と inline / Wait の適合規則、背景並列数と bytes の上限、GT / RT の予算付き公開、協調 cancel の順に行う。
job の細分化は固定の件数だけで決めず、queue 待ち時間、job 実行時間の上位分位・最大値、frame critical path、保持 bytes を計測する。
大量の極小 job の allocation が支配的になった場合に、TaskGroup / ParallelFor の短命状態を slab / arena 化する。TaskSystem 全体の置換はその前提ではない。
