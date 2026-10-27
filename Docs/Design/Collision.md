# コリジョン設計(形状の所在・MeshCollider・product 分離・ワークフロー)

作成: 2026-09-12。改訂: 2026-09-12(第 1 レビュー反映: 明示 Collider へ、正規化削除、移行規則、QueryOnly 別ボディ、
キャッシュ世代、非同期/常駐契約、一括編集の使い分け)。
状態: **S1〜S3 実装済(2026-09-13。Debug 全ビルド+PhysicsTests 49 本/RendererTests MeshletCookTest/editor Persistence・Spawner・Prefab テスト通過)。S4 以降は未実装。**
実装での差分(§5 の表に併記): 物理 bulk の行番号は 9(8 は既存の植生ストリーム)/ 世代キーは 64bit FNV-1a
(`ComputeCollisionHash`。ChunkId=ContentHash 32B が入ったらそちらへ)/ 描画 strip は cook 引数 `cookFlags` bit0 で
native まで配線済みだが **PlatformProfile の概念が cook ドライバに無い**ため C# は常に 0 を渡す(ImportMap の
Hard 依存 strip も未)/ 非同期構築の「世代不一致で捨てる」は「完了時に参照 0 なら登録しない」で実現
(世代 = キー。同 Res インスタンスのハッシュは不変なので再照合は不要)。
動機: `StaticMeshComponent::_collisionEnabled` は「描画コンポーネントの中に暗黙のコライダーが 1 個隠れている」
状態で、`WorldPhysicsAttachment` は「明示 Collider があればそちらが勝つ」という勝敗ルールで二重経路を
吸収している。物理設定(形状の種類・物理マテリアル・レイヤ・クエリ専用)が増えるほど描画コンポーネントが
物理設定の置き場になり、インスタンス配置(N トランスフォーム)には必ず特殊経路が生える。
AAA 規模(10 万配置・専用サーバ・ストリーミング・ロック式 VCS)を見据えて、**編集の単位と常駐の単位を
別々に正しく置く**。

関連: `AssetSystemV2.md`(product/residency/BuildKey/§12 VCS)、`RenderBinding.md`(純データ component +
結線層の流儀)、`Foliage.md`(GPU 配置)、`RenderThread_WorldPartition_FastGeo_Review.md` §5(cell と物理準備)。

---

## 0. 決定事項

| # | 決定 | 却下した案 |
|---|---|---|
| D1 | 形状の**ソース**は `StaticMeshAsset` の中に置く(生成凸包・DCC 取り込み形状・既定方針)。専用のコリジョンアセット型は作らない | Godot 型の独立形状リソース(import/再 import の対応付けが増えるだけ) |
| D2 | 形状の **cook 後の実体**は、メッシュ product 内の**独立 residency 単位**(専用 bulk チャンク群+小さな payload 表)。描画 bulk と寿命・ロード順・strip を分ける | 別 product(ProductKey は `{AssetId, PlatformProfile}` で 1 source 1 product。SubId 拡張は過剰) |
| D3 | 専用サーバ/描画無し構成は **PlatformProfile** で描画チャンクを strip した product を出す | 描画/物理で product を 2 本 |
| D4 | **衝突は明示 `ColliderComponent` 派生があるときだけ存在する**。メッシュ由来の形状は `MeshColliderComponent` が担い、`mode=AssetDefault` でアセットの既定方針に追従する。`StaticMeshComponent` だけのエンティティは当たらない。**暗黙経路と優先規則を持たない** | 「StaticMesh があれば暗黙に当たり、MeshCollider で上書き」(第 1 稿。後退規則が結線層に残り bool 時代と同構造) |
| D5 | `MeshColliderComponent` は**別メッシュの形状を指せる**(既定 = 同エンティティの描画メッシュ) | 描画メッシュ固定 |
| D6 | Jolt 形状は **`PhysicsShapeCache`**(形状ソース Guid × 衝突データ ContentHash × mode)で**スケール適用前**を共有。スケールはボディ側 `ScaledShape`。Static/Kinematic/Dynamic すべて共有 | エンティティごとの再構築(現行)/ scale をキーに含める |
| D7 | **編集中も静的ボディは立っている**(UE / Unity と同じ)。結線は常に、固定ステップ(Step)は Play 中だけ。編集中の床スナップ・配置・川の障害物・C# の `QueryCast*` は同じボディへ条件付きレイ(§3-8)。2026-10-26 改訂(旧: 編集中はボディを作らず別のボディ無しクエリ層で答える = 形状登録簿が二重・走査型・`SetBodiesEnabled` は未実装のまま)| ボディ無しクエリ層(2026-09-13〜2026-10-26)/ 編集中はボディを遅延して Simulate の Preparing で揃える |
| D8 | `Entity` のコンポーネント inline 容量を 2 → 4 | 据え置き |
| D9 | 描画側(Renderer/RenderIntegration)はコリジョンを**一切知らない** | — |
| D10 | 独立した形状アセット型は「ロック競合が実測で問題になった時」に追加する。コンポーネントの参照型を最初から「形状ソース」にしておき、追加時に結線層無改造 | 今作る |
| D11 | **明示コンポーネントをエディタが自動削除しない**(保存時正規化は行わない)。既定と等価でも保存する | 「既定と等価なら置かない」正規化(第 1 稿。複合形状が消える) |
| D12 | クエリ専用形状は**別ボディ**(Sensor + 専用レイヤ)。同エンティティは最大 2 ボディ(solid / query) | ボディ単位 Sensor で同居 / 部分形状フィルタ |

---

## 1. 現状の棚卸し(2026-09-12)

| 層 | 現状 | 出典 |
|---|---|---|
| ソース | `StaticMeshAsset.CollisionHull{Points,PointCounts,Indices,IndexCounts}` + `CollisionUseComplexAsSimple` + 生成パラメータ(Threshold/MaxHulls/HullVertexLimit) | `ZenEditor.Mesh/StaticMeshAsset.cs` |
| 生成 | メッシュプレビューの Generate → CoACD(`Zen-MeshCookHost.dll`)→ アセットへ書き戻し。**唯一の生成入口** | `StaticMeshCollisionTools.cs` |
| cook | payload Field 23〜30(ハル表・フラグ・complex チャンク番号)。complex は cook が weld して bulk 6..7 へ | `RenderMesh.h` |
| residency | レンダー bulk は GPU 化後 Evict。**payload と complex チャンクは常駐**(物理・可視化は evict 後も動く) | `ResStaticMesh.h` |
| component | `StaticMeshComponent::_collisionEnabled`(既定 true)。`TerrainComponent` にも同名フラグ | `StaticMeshComponent.h` |
| 結線 | 優先順: CharacterController → `ColliderComponent` 派生(**1 個目のみ**)→ Terrain → StaticMesh(flag)。**凸包があれば凸包、無く UseComplexAsSimple ならトライメッシュ**。未ロードは pending で `Step` 冒頭再試行 | `WorldPhysicsAttachment.cpp` |
| 形状 | エンティティごとに Jolt 形状を構築(共有キャッシュ未実装と明記)。複数ハル = `StaticCompoundShape` | `PhysicsWorld.cpp` |
| レイヤ | ~~`ObjectLayers::{NonMoving, Moving}` の 2 値固定~~ → 運動クラス 3 種 + 衝突プロファイル slot(**CollisionChannels.md**。2026-09-27) | `PhysicsWorldImpl.h` |
| 可視化 | `viz.MeshCollision` / `preview.collision` = `DrawStaticMeshCollision`(アセット直読) | `CollisionDebugDraw.h` |
| 配置 | `MeshSceneSpawner` / `ImportIntoLevelContribution` が Transform + StaticMesh の 2 コンポーネントを生成 | `ZenEditor.Mesh` |
| Entity | `InplaceVector<unique_ptr<EntityComponent>, 2>`(背景 = ちょうど 2 個で inline) | `Entity.h` |
| エディタ world | `WorldPhysicsAttachment` を編集 world にも登録(配置直後にボディ生成) | `EngineLoop.cpp` |
| DCC | 命名規則による形状取り込みは**無し**(FBX/glTF とも) | `FbxMeshImporter.cs` |

---

## 2. 原則

1. **衝突の有無はエンティティを見れば分かる**: `ColliderComponent` 派生があれば当たる、無ければ当たらない。
   結線層に後退規則・優先規則を置かない(D4)。
2. **既定値はコピーしない、しかしコンポーネントは保存する**(D11)。`mode=AssetDefault` はアセットの一括変更に
   追従する「参照」であって、値のスナップショットではない。
3. **編集の単位はメッシュ、常駐の単位はチャンク**。形状ソースはメッシュに従属(再 import で消えない・
   対応付けが増えない)。ランタイムでは描画と独立にロード/解放/strip できる。
4. **描画は物理を知らない**(D9)。`RenderBinding.md` の「純データ component + 結線層」と同形で、物理側の
   結線は `WorldPhysicsAttachment` だけが担う。
5. **形状は共有、ボディは配置ごと**。同じメッシュを 1 万個置いても Jolt 形状は 1 個。スケールはボディ側。
6. **編集中に物理は動かない(Step しない)が、静的ボディは立っている**。編集中に要る問い合わせ(床・クリックの当たり・障害物)は
   そのボディへのレイで答え、別の形状登録簿を持たない(D7)。
7. **上書きの単位を間違えない**: 全用途共通の変更はアセット、特定の森・レベルに限る変更は配置/Prefab/選択グループ。

---

## 3. データモデル

### 3-1. ソース(`StaticMeshAsset`・C#)

既存フィールドは維持し、以下を足す。

```
CollisionDefault : enum { Auto, None, Simple, Complex }     // 既定方針(mode=AssetDefault の解決先)
CollisionSource  : enum { Generated, Imported }              // ハル/complex の出どころ(表示・再 import 判定用)
```

- `Auto`(既定)= **現行の解決順そのまま**: 凸包があれば Simple → 無く `CollisionUseComplexAsSimple` なら
  Complex → どちらも無ければ None。`CollisionUseComplexAsSimple` は**この意味のまま維持**する(`Auto` の
  フォールバック指定。`Complex` へ一律変換しない。§3-6)。
- `Simple`/`Complex`/`None` は明示。`Simple` なのに凸包が無い、`Complex` なのに complex が無い、は cook 警告(§4-6)。
- `Imported`: DCC 側の形状ノードから取り込んだ(§4-1)。再 import で上書きされる。`Generated` は
  再 import で**保持**(ソースジオメトリの contentHash が変わった時だけ再生成を促す)。
- **`Auto` の解決関数は 1 つ**(`ResolveCollisionMode(hasHulls, hasComplex, complexFallback, requested)`)。
  cook 側(C#)と結線層(C++)は同じ真理値表を fixture で突き合わせる(§7)。

### 3-2. product(cook 後)

メッシュ product の中で、コリジョンを**独立 residency 単位**にする(D2)。

```
[Payload]  … 既存 Field 23〜30 + collisionDefault(u8) + collisionContentHash(32B: 物理 bulk 全体の ContentHash)
             ハル表(range)は小さいので常駐
[bulk 6]   … complex 位置(既存)
[bulk 7]   … complex index(既存)
[bulk 8]   … 凸包の点列(**新規: payload から bulk へ移す**。ハル点は数 KB〜数十 KB になる)
```

- 描画 bulk(頂点/index/meshlet)と物理 bulk(6..8)は **`ChunkRef` を別グループ**として `ResStaticMesh` が
  持ち、`EvictBulk`/`EnsureCpuBulk` を **描画・物理で独立に**呼べるようにする(現行は描画のみ Evict、
  物理は常駐固定。これを「物理も evict 可・ただし既定は常駐」へ一般化)。
- `collisionContentHash` は形状キャッシュの世代キー(§3-3)。ハルを作り直せば必ず変わる。
- **PlatformProfile = Server**(D3): cook が描画 bulk を出さず、payload の描画欄を空で焼く。
  `ResStaticMesh::LoadProduct` は描画欄が空でも物理 view を開ける(`MeshData()` は null でなく「描画無し」
  の view。`RenderMeshView::hasRenderData=false`)。`RenderMeshSystem` はこの product を GPU 化しない。
  **ImportMap(Hard 依存 = マテリアル等)は Server profile では EditorOnly 相当で strip**し、描画無しでも
  `ReadyWithHardDeps` に到達する(S1 の完了条件)。
- ProductVersion の扱い: Jolt の cook 版が上がった時にメッシュ product 全体が再 cook になるのは許容
  (派生キャッシュ BuildKey→ContentHash で描画チャンクはキャッシュヒット)。これが痛くなった時が
  product 分割の再検討点。

### 3-3. ランタイム(`ResStaticMesh` / Physics)

```cpp
// ResStaticMesh
enum class CollisionDataState : uint8_t { NotLoaded, PolicyNone, NoShapeData, Ready };
struct CollisionDataQuery { CollisionDataState state; const CollisionShapeView* view; /* Ready のみ非 null */ };
[[nodiscard]] CollisionDataQuery CollisionData(MeshCollisionMode requested) const noexcept;
//   NotLoaded  : 物理 bulk 未常駐(EnsureCpuBulk で取得可)
//   PolicyNone : 解決後モードが None(データ有無に関わらず当てない)
//   NoShapeData: 解決後モードが Simple/Complex だが該当データが空(cook 警告済み。結線は行わず 1 回ログ)
//   Ready      : view 有効
[[nodiscard]] const Hash256& CollisionContentHash() const noexcept;
BulkLease AcquirePhysicsBulkLease();   // 保持中は EvictPhysicsBulk が延期される(§3-3-b)

// PhysicsIntegration: 形状共有(D6)
struct PhysicsShapeKey { AssetId source; Hash256 contentHash; MeshCollisionMode mode; }; // スケールを含めない
class PhysicsShapeCache
{
    // 同期: 既にあれば参照+1 で即返す。無ければワーカーで構築(3-3-a)。
    ShapeRequest Acquire(const PhysicsShapeKey& key, BulkLease lease);
    void Release(const PhysicsShapeKey& key);
};
```

- `PhysicsWorld` に **形状ハンドル API** を足す: `CreateShape(desc) → PhysicsShapeId` /
  `CreateBody(shapeId, scale, bodyDesc)` / `DestroyShape`。Jolt 側は `ShapeRefC` を持ち、スケールは
  ボディごとに `ScaledShape` でラップ(共有 inner shape を指す薄いラッパ = 共有が崩れない)。
  現行 `CreateBody(desc)` は「作って捨てる」互換として残す。
- **Static/Kinematic/Dynamic は同じ形状を共有できる**(Jolt の Shape は運動種別に依存しない)。
  Dynamic の質量特性は `ScaledShape` 経由で自動。

#### 3-3-a. 非同期構築と世代

- `Acquire` が返す `ShapeRequest` は {key, generation, future}。構築完了時にキャッシュへ登録する前に
  **key.contentHash が現在のアセットの `CollisionContentHash()` と一致するか**を確認し、不一致(構築中に
  hot reload された)なら結果を捨てて再要求する。
- hot reload: 新世代の product は `collisionContentHash` が変わるので、新しい key で Acquire される。
  旧 key は参照が 0 になった時点で破棄(`ResourceManager` の世代 retire と同じ順序: フレーム境界)。
- `WorldPhysicsAttachment` は「形状構築中」を `_pending` に積み、`Step` 冒頭で完了分を結線する(既存の
  未ロード再試行と同じ経路に状態を 1 つ足す)。

#### 3-3-b. 常駐との契約(bulk lease)

- ワーカーが衝突データ(bulk 6..8)を読む間、`BulkLease` が `EvictPhysicsBulk` を延期する
  (lease カウント > 0 の間は evict 要求を deferred に積み、0 になった時に実行)。
- lease は `ShapeRequest` の完了/破棄で必ず解放される(RAII。キャンセル経路含む)。
- `EnsureCpuBulk` で再取得した bulk の contentHash が違えば(hot reload 跨ぎ)、lease は新世代を掴まない
  = 構築結果は 3-3-a で捨てられる。

### 3-4. コンポーネント

```cpp
ZNENUM() enum class MeshCollisionMode : uint8_t { AssetDefault = 0, None, Simple, Complex };

ZNCLASS(RequireComponent = TransformComponent)
class MeshColliderComponent : public ColliderComponent
{
    ZNPROPERTY() TResourcePtr<ResStaticMesh> _shapeSource{};   // 無効 = 同エンティティの StaticMeshComponent のメッシュ(D5)
    ZNPROPERTY() MeshCollisionMode _mode{ MeshCollisionMode::AssetDefault };
    ZNPROPERTY() bool _queryOnly{ false };                     // 別ボディ(Sensor + Query レイヤ。D12)
    // 将来: 物理マテリアル・レイヤ・マスクは ColliderComponent 基底へ(全形状共通。ここには置かない)
};
```

- `StaticMeshComponent::_collisionEnabled` は**削除**(§3-6 で移行)。`TerrainComponent::_collisionEnabled` は
  据え置き(地形は 1 エンティティ 1 種で、上書きの必要がない)。
- `mode=None` は「明示的に当てない」。Prefab インスタンスで基底の Collider を無効化する手段(§3-6, §4-4)。
- `RigidBodyComponent` との組み合わせは現行どおり(無ければ Static。Complex は Static 限定の警告も現行)。
- `_queryOnly` は `ColliderComponent` 基底へ置く(Box/Sphere/Capsule も query 専用にできる)。

### 3-5. 結線規則(`WorldPhysicsAttachment::BindEntity`)

```
1. CharacterControllerComponent                      … 排他(現行)
2. ColliderComponent 派生(Box/Sphere/Capsule/Mesh)を**全部**集める
     MeshCollider: source = _shapeSource or 同エンティティ StaticMesh(無ければ結線せず 1 回警告)
                   mode = AssetDefault ならアセットの CollisionDefault を解決(§3-1 の関数)。None は加えない
     → queryOnly=false の形状 → solid ボディ(1 個なら単体、複数なら StaticCompound)
     → queryOnly=true  の形状 → query ボディ(Sensor・ObjectLayer=Query。ボディは別)
3. 上記が無く TerrainComponent                         … HeightField(現行)
4. それ以外                                            … 結線なし(StaticMesh 単独は当たらない。D4)
```

- 形状は `PhysicsShapeCache::Acquire` で取得、Unbind で Release。エンティティのボディは最大 2。
- **現行との差**: 現行は `ColliderComponent` を 1 個目しか拾わない(Box + Mesh の併用は Box だけ)。
  規則 2 で全部拾うため、複数 collider を置いていた既存レベルの当たりが変わる(意図した変更。§7)。
- **可視性との関係**: `Entity::IsVisibleInHierarchy()` は物理に影響しない(描画の概念)。

### 3-6. 移行(ZPFB / ZNAS CustomVersions)

**現行挙動を保存する**。移行は「暗黙の当たり」を「明示の当たり」に書き換えるだけで、形状も運動種別も変えない。

| 対象 | 旧 | 新 |
|---|---|---|
| `StaticMeshComponent`(レベル/Prefab 基底)| `_collisionEnabled=true` | 同エンティティに `MeshColliderComponent{ mode=AssetDefault }` を**生成** |
| 同上 | `_collisionEnabled=false` | 何も生成しない(明示 Collider が無い = 当たらない。旧挙動と同じ) |
| Prefab **インスタンスの差分** | `_collisionEnabled=false` の上書き | 基底で生成された `MeshColliderComponent` に対する **`_mode=None` の上書き**へ書き換え |
| 同上 | `_collisionEnabled=true` の上書き(基底 false)| 基底が Collider を持たないため **「コンポーネント追加」の差分**(`MeshColliderComponent{AssetDefault}`)へ書き換え |
| `StaticMeshAsset` | `CollisionUseComplexAsSimple` | **そのまま**(`Auto` のフォールバック指定)。`CollisionDefault=Auto` |

- `Auto` の解決順は現行の `TryBindStaticMesh` と同一(凸包優先)。凸包あり + `UseComplexAsSimple=true` の
  メッシュは移行後も凸包で当たり、Dynamic も結線できる。
- 検証(fixture corpus): 移行前後で各エンティティの **(ボディ数, 解決後モード, 形状種別, 運動種別)** が一致、
  かつ代表シーンでの**レイキャスト/オーバーラップの結果**(ヒット位置・ボディ)が一致。`BindingCount()` だけでは
  形状変更を検出できない。
- Prefab 差分の移行は Prefab 側の CustomVersion で行う(`EntityDocument` の差分表現に「削除されたフィールドへの
  上書き → コンポーネント追加/プロパティ上書き」の変換を 1 件足す)。

### 3-7. Entity inline 容量

`InplaceVector<std::unique_ptr<EntityComponent>, 2>` → `4`。Transform + Mesh + Collider(+ RigidBody)
までヒープ無し。`sizeof(Entity)` の増分は 16B。

### 3-8. エディタ world のボディと編集中の問い合わせ(D7。2026-10-26 改訂)

- **編集中も静的ボディは立っている**(UE / Unity と同じ)。`WorldPhysicsAttachment` は Ready で結線し(`SyncBindings` が同期点)、
  固定ステップ(`Step`)だけを Play が回す。編集中の配置・姿勢変更・表示状態・削除は結線層(`ComponentBinding.md`)が追従する。
- Simulate / PIE の開始時点でボディは揃っている。非同期の形状構築が残る間は **`IsReady()`(pending が 0)になるまで固定ステップを
  回さない**。キャラクター・Dynamic の `activate` も同じ条件で抑止する(床が無い間に落ちない)。
  - 実装状況(2026-10-27): `IsReady()` / `PendingBindingCount()`(未処理の結線要求 + メッシュ / 地形 / 焼き込み配置の待ち)は実装済み。
    PIE / スタンドアロンの Play は `PlaySessionSubsystem` がこれと資産の閉包を待ってから始める(GameFramework.md §4 の 0'。
    PlayPathUnificationPlan.md D2)。テスト = `PhysicsTests/ColliderBindingTest.MeshColliderWaitingForItsMeshKeepsAttachmentNotReady`。
    **固定ステップ自体を `IsReady()` で止める門は未実装**(Play の開始は待つので、残るのは Play 中に後から来る物 = World Partition の
    セル等。下の cell 粒度と一緒に扱う)。
- cell 単位の予算付き結線は WorldPartition 側の課題として `RenderThread_WorldPartition_FastGeo_Review.md`
  §5(「必要な collision が未準備の領域へ gameplay を進めない」)に接続。同じ `IsReady` を cell 粒度にする。
- **編集中の問い合わせは同じボディへ**。ピッキングは GPU、床スナップ / クリックの当たり / 川の障害物 / C# の `QueryCastRay` /
  `QueryCastBox` は `WorldPhysicsAttachment::CastRay / CastBox`(下)。問い合わせの前に `SyncBindings()` で結線を同期点まで進める
  (Ready 直後・編集直後の姿勢を反映)。

#### 条件付きレイ / 箱スイープ
- Physics: `PhysicsQueryDesc { channels, bodies(IPhysicsBodyPredicate*), surfaces }` と
  `PhysicsWorld::CastRay(origin, dir, max, desc, hit)` / `CastBox(halfExtents, position, rotation, dir, max, desc, hit)`。
  `QueryBodyFilter`(Jolt `BodyFilter`)が述語を広域の候補段階(`ShouldCollide`)で、チャネルをロック後(`ShouldCollideLocked`)で見る。
  - `surfaces = true` = **面としての意味論**(三角形 / 凸とも裏面無視・凸を solid 扱いしない = 壁にめり込んだ点から落としても壁で止まらず
    床に当たる。床スナップ / 配置 / 川向け)。`false` = Jolt の既定(開始点が中なら fraction 0。ゲームプレイのレイ)。
  - `CastBox` は形状スイープ(開始時重なりは fraction 0。`surfaces` は効かない)。
- PhysicsIntegration: `WorldPhysicsAttachment::QueryFilter { includeVisible, includeHidden, excludeEntities(raw u64), channels, surfaces }` /
  `QueryHit { entity, body, position, normal, fraction, objectChannel }`。述語はボディ → 結線元 Entity(`FindEntityByBody`)で
  表示状態(`IsVisibleInHierarchy`)と除外集合を判定する。結線元の無いボディ(焼き込み配置)は常に候補。
- 利用者: End キーの床スナップ(`SceneSyncSubsystem::SnapSelectionToFloor`。対象の上端から真下へ 9 本のレイ、表示中のみ、
  選択とその子孫を除外、surfaces)/ `ComponentEditVisualizerSubsystem` のクリック(表示中のみ、surfaces)/ `RiverBinder` の障害物
  (River.md §12)/ C# `Physics.CastRayOnSurfaces`(surfaces)/ `Physics.CastBox`(`QueryLayers` Visible = 1 / Hidden = 2。2026-10-28 に QueryCastRay / QueryCastBox から改名)。
  物理が無い(ヘッドレス)場合の床スナップだけ AABB 近似へ退避する。
- テスト: `PhysicsTests/WorldPhysicsQueryTest`(壁の中からの面の意味論・表示レイヤ・除外・箱スイープ)、
  `CollisionChannelTest.BindingResolvesPresetNamesFromWorldGameSettings`(チャネルフィルタ)、`ScriptingTests/ScriptPhysicsQueryTest`(C#)。

#### 旧: ボディ無しの空間クエリ層(2026-09-13〜2026-10-26。廃止)
`PhysicsQueryScene`(形状 × 姿勢 × AABB のインスタンス配列 + 自前 4 分木)と `WorldQueryAttachment`(問い合わせ直前に型索引を走査して
写す)で、「編集中はボディを作らない」旧 D7 を守ったまま床スナップに答えていた。実際には `SetBodiesEnabled` は実装されず編集中もボディは
立っていたので、形状登録簿が二重(同じ形状を 2 回構築)・走査型(問い合わせごとに候補の作り直し)・結線層と別の追従規則、という費用だけが
残っていた。UE / Unity はどちらも編集中のボディへ問い合わせる。残す価値のあった意味論(面としてのレイ・表示 / 非表示・除外)は上の
`PhysicsQueryDesc` / `QueryFilter` に移した。

### 3-9. インスタンス配置(将来・`InstancedMeshComponent`)

- 形状は `PhysicsShapeCache` で共有。ボディはワールド格子セル単位で**近傍だけ生成**、離れたら破棄。
- 形状の出どころは同じ `MeshColliderComponent`(インスタンス配置エンティティに置く)。コライダー側は
  インスタンス配列を知らず、結線層が「形状ソース × N トランスフォーム」を組む。

---

## 4. ワークフロー

### 4-1. インポート(FBX / glTF)

`SceneImportOptions` に追加:

```
Collision : enum { None, GenerateConvex, FromSourceNodes }   // 既定 GenerateConvex
Convex    : Threshold / MaxHulls / HullVertexLimit           // 既存パラメータをここへも露出
```

- `GenerateConvex`: import 直後に CoACD を**ワーカーで**回し、`CollisionSource=Generated` として書き込む
  (現行の Generate ボタンと同じ入口 `StaticMeshCollisionTools`。UI をブロックしない。完了までは None)。
- `FromSourceNodes`: DCC 側の形状ノードを命名規則で取り込む(**Zen の規約。他エンジンの接頭辞は採らない**):

  | ノード名 | 意味 |
  |---|---|
  | `<mesh>_CVX`, `<mesh>_CVX_01`… | 凸包(1 ノード = 1 ハル。頂点だけ使い、面は捨てる)|
  | `<mesh>_COL` | トライメッシュ(complex)。`CollisionUseComplexAsSimple` を自動で立てる |

  形状ノードは描画メッシュとして import しない(ImportMap に載せない)。`CollisionSource=Imported`。
- 再 import: `Generated` は保持、`Imported` は上書き。ジオメトリの contentHash が変わった `Generated` は
  台帳(`ImportLedger`)に「凸包が古い可能性」を記録し、コンテンツブラウザにバッジを出す(強制再生成はしない)。

### 4-2. メッシュプレビュー(アセット側の編集)

- 既存の Generate(CoACD)+ `preview.collision` 表示に加え、**`CollisionDefault` の選択**と、
  ハル数・点数・complex 三角形数の統計を同じパネルに出す。
- 「このメッシュがレベルで何箇所使われ、何箇所が `AssetDefault` 以外か」を参照逆引きで表示
  (`AssetDependencyVisitor`)。既定を変えた影響範囲がその場で分かる。

### 4-3. 配置(レベル側)

- コンテンツブラウザからのドロップ / `ImportIntoLevel` / `MeshSceneSpawner` は **3 コンポーネント**
  (Transform + StaticMesh + `MeshCollider{AssetDefault}`)を**1 アクションで**生成する。操作回数は現行と同じ。
- 当たりを消したい配置は `MeshCollider` を削除する(または `mode=None`)。エディタは明示コンポーネントを
  **自動で足しも消しもしない**(D11)。
- `MeshColliderComponent` の詳細パネルは、`AssetDefault` を選んでいる欄に**解決後の値を灰色で併記**する
  (「既定 = Simple(3 hulls)」)。何が効いているかを 1 箇所で読める。
- スクリプト/手続き生成でメッシュを spawn する経路は、同じ spawn ヘルパを通す(Collider を付け忘れない)。

### 4-4. 上書きの粒度と差分(Prefab)

- 上書きは普通のコンポーネントなので、**プレハブ差分(`DerivedFrom`)・Undo・コピー/ペースト・複数選択編集**は
  既存機構がそのまま効く。専用の差分表現は作らない。
- **「親(Prefab 基底)を継承する」と「アセット既定へ戻す」は別**:
  - 継承 = インスタンス差分に `_mode` の上書きが**無い**(基底の値が何であれ追従)。
  - アセット既定へ戻す = `_mode=AssetDefault` を**値として上書き**する(基底が Simple でもアセット既定に従う)。
  - 詳細パネルは「基底から継承中 / インスタンスで上書き」を既存の Prefab 表示で示す。
- OFPA 相当のファイル分解(AssetSystemV2 §12)に対しても、配置ファイルには上書きしか書かれないため粒度が変わらない。

### 4-5. 一括編集(単位の使い分け)

| 変えたい範囲 | 手段 | 触るもの |
|---|---|---|
| そのメッシュの**全用途**(全レベル・全 Prefab) | `PropertyMatrix`(コンテンツブラウザ)| `StaticMeshAsset.CollisionDefault` |
| その Prefab の全インスタンス | Prefab 基底を編集 | 基底の `MeshCollider._mode` |
| この森 / このレベルの一群 | 選択して `PropertyMatrix`(詳細パネル N 対象編集)| 配置の `MeshCollider._mode` |

- 「この森の岩だけ None」は**配置側**の変更。同じ岩アセットは別の森・別レベルでも使われうるので、アセットを
  変えるとそこにも及ぶ。全用途共通の既定を変えたい時だけアセット(§4-2 の影響範囲表示で確認)。

### 4-6. 検証(目視に頼らない)

| 検出 | 場所 | 重さ |
|---|---|---|
| `mode` の解決結果が `NoShapeData`(Simple なのに凸包なし等)| メッシュ cook 警告 + レベル cook で配置数付き | Warning |
| complex の三角形数が閾値超(既定 50k)| メッシュ cook の警告 | Warning |
| 体積ゼロの凸包(平板)| 生成時に即エラー(現行 code 5 のメッセージを維持)| Error |
| Complex × Dynamic/Kinematic | 結線時 warning(現行)+ エディタ詳細パネルで赤表示 | Warning |
| `MeshCollider` があるのにメッシュ源が無い(`_shapeSource` 無効かつ StaticMesh なし)| 結線時 warning + 詳細パネル赤表示 | Warning |
| `StaticMesh` があり Collider が 1 つも無い | レベル cook の**情報**(意図的な場合が多いので Warning にしない。件数のみ)| Info |

- ビューモード: `viz.MeshCollision`(既存)を Viewport メニューの表示モードに常設し、**解決後モードで色分け**
  (AssetDefault=緑・明示 Simple/Complex=橙・None=赤の輪郭・query=青)。
- コンソール: `physics.report` = 結線済みボディ数(solid/query)/ 形状キャッシュのヒット率・世代数 /
  形状ソース別の上位 N / pending 数。

### 4-7. Simulate / 実機

- Simulate 開始時にはボディが既に立っている(D7)。非同期の形状構築が残っていれば `IsReady()` まで固定ステップを回さない(§3-8)。
- 実機(`--level`)は cook 済み product から読むだけ。`CollisionSource` は `EditorOnly` 扱いで strip。

---

## 5. 実装計画(順序と完了基準)

| 段 | 内容 | 完了基準 |
|---|---|---|
| S1 **済** | product: 凸包点列を bulk 9 へ(Field 24 tombstone / 33〜37 追加)、物理 bulk の独立 residency(`EvictPhysicsBulk`/`AdoptBulk` は欠けたグループだけ引き取る)+ `PhysicsBulkLease`、`CollisionData()` 4 状態、`collisionHash`(64bit)、`MeshWriteOptions::stripRenderData` + `productFlags`、ブリッジは `hasRenderData=false` を GPU 化しない | (a) 済: PhysicsTests 全通過・既存テストの結線数/形状種別不変 (b) **一部**: strip product が `LoadProduct` を通り物理が当たる(`StrippedProductLoadsWithoutRenderDataAndBinds`)。`ReadyWithHardDeps` 到達(ImportMap strip)は **profile 配線待ち** (c) 済: lease 中は evict 延期・解放後に `FlushDeferredPhysicsEvict` で evict・`AdoptBulk` で物理だけ復元(`PhysicsBulkEvictsIndependentlyAndLeaseDefers`) |
| S2 **済** | `PhysicsWorld::CookShape`(スレッド自由)/`AdoptShape`/`CreateShape`/`DestroyShape`/`CreateBody(shape, scale, desc)` + `PhysicsShapeCache`(Guid×collisionHash×種別・参照カウント・TaskSystem 有りでワーカー構築・Poll で登録)。`WorldPhysicsAttachment` は形状共有へ(EngineLoop が TaskSystem を注入) | (a) 済: 300 配置(一様/非一様/Dynamic 混在)で構築 1 回・エントリ 1(`ManyInstancesShareOneShapeAcrossScalesAndMotionTypes`) (b) 済: 新 hash = 新エントリ・旧は参照 0 で破棄(`NewCollisionGenerationGetsNewEntryAndOldOneRetires`)/ 構築中に参照 0 → 結果を捨てる(`AsyncBuildResultIsDiscardedWhenAllUsersLeave`) (c) 済: job 破棄 = lease 解放(同テストで `PhysicsBulkLeaseCount()==0`) (d) 済: `ScaledShape` はボディ側・`ShapeCount()==1` |
| S3 **済** | `MeshColliderComponent`(`_shapeSource`/`_mode`。`_queryOnly` は `ColliderComponent` 基底)+ 結線規則 §3-5(`ForEachCollider` で全部拾い `PhysicsWorld::CreateBody(Span<PhysicsCompoundPart>)` の複合。queryOnly は Sensor + Query レイヤの別ボディ。StaticMesh 単独は結線なし)+ `StaticMeshComponent::_collisionEnabled` 削除 + 移行 §3-6(`LegacyCollisionMigration`: レベル=`LevelPersistence.Hydrate`・Prefab テンプレート=`PrefabMerger.Hydrate`・インスタンス差分=`MigrateLegacyCollisionOverrides`)+ inline 容量 2→4 + spawner/ImportIntoLevel が MeshCollider を同時配置 + `WorldQueryAttachment` も同規則 + 可視化は `MeshColliderVisualizer` | 済: `ColliderBindingTest`(StaticMesh 単独=不結線 / Box+Mesh=1 ボディで両方に乗る / queryOnly=別ボディ・抜ける・レイは当たる / 別メッシュ源 / 明示モードが既定を上書き)、既存 WorldPhysicsAttachmentTest を MeshCollider 前提へ更新(None 化・削除で消える)、C# `Hydrate_MigratesLegacyCollisionFlagToMeshCollider`(true→生成+id 衝突なし / false→なし / 旧フィールド警告なし)・スキーマ無しは警告のみ。**未**: Prefab インスタンス差分移行の自動テスト、(ボディ数,モード,形状種別,運動種別)+レイキャストの fixture corpus |
| S4 | エディタ: spawner の 3 コンポーネント化、詳細パネルの解決値併記、`PropertyMatrix` 露出、`viz.MeshCollision` 色分け、Prefab 継承/上書き表示 | 実機目視(配置→mode 変更→Simulate)|
| S5 | インポート: `Collision` オプション、`_CVX/_COL` 取り込み、ワーカー生成、台帳バッジ | FBX fixture(形状ノード入り)で `Imported` が立ち、描画メッシュに形状ノードが混ざらない |
| S6 | ~~エディタ world のボディ遅延~~(D7 改訂で不要)。残り = 非同期構築が残る間の `IsReady()` ゲート + `physics.report` + cook 警告 | 形状構築中にキャラクターが落下しない(テスト)|
| S7 | (将来)`InstancedMeshComponent` のセル単位結線 / 独立形状アセット型(D10 の条件成立時)| — |

S1〜S2 はランタイム側で閉じ、挙動が変わらない。S3 で初めてデータモデルが変わる。

---

## 6. 後回し(意図的に含めない)

- 物理マテリアル(`ColliderComponent` 基底に置く。全形状共通の設計が要るため本書の外)。
  ~~レイヤ・マスク~~ → **衝突チャネル**として実装済(`CollisionChannels.md`。2026-09-27。`_collisionPreset` / `_objectChannel` /
  `_collisionResponses` を `ColliderComponent` 基底・CharacterController・Terrain に)。`_queryOnly` は D12 のまま。
- 衝突イベントの受け口(コライダーに持たせるかスクリプトで購読するか。`GameplayScriptingModel.md` 側で決める)。
- ~~編集中の物理レイキャスト用の軽量ワールド~~ → 不要(D7 改訂: 編集中も静的ボディが立ち、§3-8 の条件付きレイで答える)。
- 独立した形状アセット型(D10)。
- スキンドメッシュのラグドール形状(骨単位。別設計)。
- 部分形状(サブシェイプ)単位のフィルタ(D12 で別ボディに倒したため不要。必要が出たら再検討)。

---

## 7. 罠(先回り)

- **移行で当たり判定が変わる**: `_collisionEnabled` の既定が true なので、フラグを削るだけだと全配置が
  当たらなくなる(D4 = 明示のみ)。§3-6 の `true → MeshCollider 生成` を必ず入れ、fixture は
  (ボディ数, モード, 形状種別, 運動種別)+レイキャスト結果で固定する。`BindingCount()` 一致だけでは不足。
- **`UseComplexAsSimple` を `Complex` に変換しない**: 凸包あり + フラグ true は現行「凸包」。一律 Complex に
  すると形状が変わり Dynamic が結線不能になる。フラグは `Auto` のフォールバックとして残す。
- **`Auto` の解決順**: Simple → Complex → None の順を cook 側と結線層で**同じ真理値表**にし fixture で突き合わせる。
- **明示コンポーネントを自動削除しない**(D11): 「既定と等価」判定で `MeshCollider{AssetDefault}` を消すと、
  Box + Mesh の複合が Box だけになる。保存時正規化は行わない。
- **複数 collider の複合化**(§3-5 の 2): 旧実装は 1 個目だけ。S3 で全部拾うようにしたため、複数 collider を
  置いていた既存レベルの当たりが変わる(意図した変更として記録)。
- **pending 中の共有形状参照は Retry で持ち越す**(S2 で踏んだ): Unbind → Release → Acquire の順で回すと参照 0 →
  破棄 → 再構築の空回りになる。`_pendingShapeKeys` を Retry 側で一旦引き取り、BindEntity 後に返す。
- **Prefab の移行 id**: テンプレートが旧フィールドのまま(未保存)の間、生やした MeshCollider の local id は
  派生値(`record.Id | 1<<62`)。上書きの宛先はマージ時に**同エンティティの MeshCollider を型で探して**付け直すので
  id が変わっても壊れないが、その前提を崩す(1 エンティティに MeshCollider を 2 個以上置く Prefab)と最初の 1 個に当たる。
- **Sensor は接触を検出する**: Jolt の Sensor は応答を止めるが接触通知は出す。query 専用形状を solid と同じ
  ボディに入れるとボディ単位の Sensor では使い分けられない → 別ボディ(D12)。query ボディは専用
  `ObjectLayer` で solid 同士の接触対から外す。
- **形状キャッシュの世代**: キーに `collisionContentHash` を含めないと、凸包を作り直しても古い形状にヒットする。
  非同期構築の完了時にも世代を確認する(§3-3-a)。
- **bulk lease 無しの evict**: ワーカーが読んでいる物理 bulk を `EvictPhysicsBulk` が解放すると UAF。
  lease カウントで延期(§3-3-b)。lease は RAII でキャンセル経路も解放。
- **Simulate の床抜け**: 形状構築が終わる前にキャラクター/Dynamic を activate すると床を抜ける。
  `IsReady()` まで固定ステップも activate も行わない(§3-8)。
- **Server profile の `MeshData()`**: 描画欄が空の view で `RenderMeshSystem` が GPU 化しようとすると空バッファを
  作る。`hasRenderData` を view に載せ、ブリッジ層で早期 return。Hard 依存(マテリアル)も strip しないと
  `ReadyWithHardDeps` に届かない。
- **編集中は Step しない(D7)ので、`SetCharacterMoveVelocity` 等の「動かす」API は Play 開始まで効かない**。
  問い合わせ(レイ / スイープ)は編集中も答える。
- **`InplaceVector` 容量変更は ABI**: `Entity` を値で持つ場所と C# 側の `sizeof` 依存が無いことを確認してから
  変える(現状は無い想定。HeaderTool 出力は影響なし)。
