# RenderThread / WorldPartition / FastGeo に向けた設計評価

2026-09-12。状態: **現行コードの調査と提案。未実装**。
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
