# エンティティ組み立ての単一入口(EntityAssembly)

2026-09-14。「ランタイムコンテンツの経路が 2 本ある」設計負債への対処。

## 問題

World にコンテンツが入る経路は 2 つある。

| 経路 | 入口 | 値の運び方 | 完成通知 |
|---|---|---|---|
| エディタ接続(SceneSync) | `EditorRuntime/SceneSyncWorldApplier` | ZTFS v2(名前キー doc)をエンティティ単位の差分で | **無かった**(binder の変更フラッシュだけ) |
| cooked(スタンドアロン / `SpawnPrefab`) | `Engine/PrefabInstantiator` | C++ タグ付きバイナリを一括で | `World::NotifyEntityReady` |

型名の振り分け(native / スクリプト / 未知)、同型 upsert、スクリプトのアンカー(`ScriptComponent`)追加と
`ScriptComponentSink` 通知が両方に別々に書かれ、片方だけ直る事故が起きていた(C# スクリプトが cooked に
入らない、PIE で動くのに exe で動かない)。さらに SceneSync は完成通知を出さないため、物理/アニメーションの
結線(`OnEntityReady`)がエディタ World では成立せず、各サブシステムが走査や直接 Bind で回避していた。

## 解決

### 1. 組み立ては `ZnEngine/Entity/EntityAssembly.h` の 1 か所

```
ResolveComponentType(world, typeName)   → native TypeInfo / script / unknown
UpsertNativeComponent(entity, type)     → 実型一致があればそれ、無ければ生成
ApplyNamedFieldDocument(component, type, ztfsDoc, resources) → ZTFS v2 を reflection で適用 + MarkChanged
DetachNativeComponent(entity, type)
AttachScriptComponent(world, id, entity, scriptType, fields) → アンカー upsert + sink->OnScriptAttached
DetachScriptComponent(world, id, entity, scriptType)          → アンカー破棄(managed は WorldObserver 経由)
```

- SceneSync の `AttachComponent` / `DetachComponent` はこれを呼ぶだけ(エディタ id ⇄ native id の写像と
  メッセージ→操作の対応だけを持つ)。
- cooked の `PrefabInstantiator` は native を `UpsertNativeComponent` + `LoadTagged`、スクリプト record を
  `AttachScriptComponent` で結線する。
- 残る差分は**値の運び方だけ**(ZTFS v2 名前キー doc vs C++ タグ付きバイナリ)。これは設計上の差
  (cooked の意味論の真実は C++ TypeInfo)なので統合しない。
- スクリプトの型存在確認: SceneSync は `ResolveComponentType` で sink に問い合わせる(未知型は skip =
  古いランタイムに寛容)。cooked は record が明示的にスクリプトなので問い合わせず、managed が
  ゲームアセンブリ後着でも record を保持する。sink が無い運転ではアンカーだけ残る。

### 2. SceneSync にも完成通知

- 新メッセージ `SceneEntityReadyMsg { entityId }`(`EditorLinkMessages.h`。C# は `EntityReadyMsg`)。
  エディタは Spawn + 全 AttachComponent の後(スナップショット・新規作成・削除の Undo)に送る。
  既存エンティティへの AddComponent では送らない(`OnComponentAdded` 観測で足りる)。
- ランタイムは `SceneSyncWorldApplier::EntityReady` → `World::NotifyEntityReady`。これで
  `WorldPhysicsAttachment` / `WorldAnimationAttachment` / `RenderSceneBinder` の結線契約が
  エディタ World でも cooked と同じになる(エディタ World にも物理ボディが立つ = PIE 開始時ではなく
  ロード時に形状キャッシュが温まる)。

### 3. 編集中の World はシミュレーションしない(完成通知の副作用対策)

エディタ World にも Ready が届くと `WorldPhysicsAttachment` が剛体とキャラクターを立てる。以前は tick が
無条件に Step していたため、編集中の Player(CharacterVirtual)が床の形状構築を待つ間に落下し、その汚れた
transform が PIE の複製に持ち込まれて「Sponza の床を突き抜けて落ちる」になった(2026-09-14 実測)。
`WorldPhysicsAttachment` は `BeginPlay`〜`EndPlay` の間だけ tick で Step し、編集中は結線の完了
(`PollBindings` = 形状構築の Poll + pending 再試行)だけを進める。`Step()` の直接呼び出しは常に進む
(テスト/手動駆動)。回帰テスト: `PhysicsTests/WorldPhysicsAttachmentTest.TickDrivenSimulationRunsOnlyWhilePlaying`。

## テスト

- `EngineTests/EntityAssemblyTest.cpp`: 振り分け、upsert 非重複、ZTFS 適用(Struct 入れ子)、壊れた doc の拒否、
  スクリプトのアンカー upsert と sink 通知、sink 無しの挙動。
- `EngineTests/PrefabSpawnTest.cpp`: cooked のスクリプト record が同じ入口で結線される。

## 残り(別件)

- 完成通知の後に立ったサブシステムが既存エンティティを拾う catch-up と、通知の冪等性(レビュアー指摘)。
- `WorldQueryAttachment` 等が「エディタ World は Ready を発火しない」前提で持っていた全 Entity 走査は、World の型索引
  (`World::ComponentsOf<ColliderComponent>()` ∪ `ComponentsOf<TerrainComponent>()` の owner。`WorldTypeIndex.md` §6)で
  候補を集める形にし、費用は Entity 数ではなくコリジョン源の数に比例する。クエリ直前の遅延同期(姿勢・表示状態の
  追従)は据え置きで、Ready 経路に寄せる簡略化は別件のまま。
