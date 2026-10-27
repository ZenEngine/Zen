# Entity ライフサイクル設計メモ(Attach / Detach 方式)

作成: 2026-09-20。状態: **設計メモ(未着手)**。着手条件は §6。

「Entity 周りをゼロから設計するなら、現行と REDengine 4 のどちらが良いか」の検討結果。
結論は**どちらか一方ではなく、REDengine のライフサイクルに Zen の同期的な API を組み合わせた形**。
関連: `DeferredDestroy.md`(遅延破棄=本メモの前段として実装済)/ `EntityCreationAndValues.md`(作る / 値の 2 つの入口)。

## 1. 出典

Charles Tremblay, *Building Night City: The Technology of Cyberpunk 2077*(GDC 2023)。
該当スライドと、そこから読み取れる事実(スライドに無いことは書かない)。

| スライド | 内容 |
|---|---|
| p51 ECS – Rules | Spawn cannot be sync / Cannot actively wait on spawn completion / Entity・component cannot communicate directly to other instance |
| p55 Async Spawning | There is no sync spawn request / it does **not need to be attached to world** / Scheduling to attach to world is guaranteed to be done **before next frame start** |
| p56(コード) | `SpawnStaticEntity(context)` → トークン。完了待ちの継続ジョブで `ExtractSpawnedEntity()` → `ScheduleEntityAttach({ entity })`。トークンは `IsCancelled` / `HasFailed` を持つ |
| p43(コード) | 非同期ロードの継続ジョブは `WeakHandle::ToHandle()` が成功したときだけ `this` に触る。描画実体は `OnAttach` / `OnDetach` で RenderProxy を生成/破棄 |
| p52 Communication | Events are safe to use at any point of the frame / broadcast **only during specific frame times** |
| p61 Frame & Bucket | 位相が明示(FrameBegin → EntityUpdateState → PreBucket → 各 Bucket → … → PreRenderUpdate) |
| p63 / p95 Physics | State writes are buffered and applied at specific points in frame。"Concurrent writes could have been supported. However it wasn't needed"。flush は単一スレッド。API は全て `ProxyID`(ハンドル) |

**分からなかったこと**: Entity 破棄のタイミング(即時/遅延・フラグの有無)を直接述べたスライドは無い。

## 2. 現行の弱点: 組み立て途中の Entity が World から見える

`World::CreateEntity` は生成した瞬間に World へ入れる。コンポーネントはその後に付くので、**空の器が World 内に
存在する時間**がある。これを補うのが `World::NotifyEntityReady`(「World は『いつ完成か』を知らないので生成器の責務」)。

- 製品コードの呼び出しは 7 箇所(PrefabInstantiator / WorldClone / SceneSyncWorldApplier / プレビュー 3 種 /
  配置ゴースト / サムネイル)。**生成器ごとに呼び忘れない規約**で成り立っている。
- 実際に取りこぼした実例がある: SceneSync 経路には完成通知が「無かった」(EntityCreationAndValues.md §4 で追加)。

もう 1 つは `DeferredDestroy.md` §4 に残した非対称: **破棄は遅延・生成は即時**なので「外して同フレームで
付け直す」順序が入れ替わり、`*Immediate` をオーケストレーション層用に残すことになった。

## 3. 採るもの: 完成するまで World の外に置く

```
組み立て(World の外=誰からも見えない)→ Attach(同期点)→ 稼働 → Detach(同期点)→ 破棄
```

Attach を World への**唯一の入口**にする。

| 効果 | 理由 |
|---|---|
| `NotifyEntityReady` が不要になる | Attach された時点で完成している。呼び忘れという失敗の経路が消える |
| 生成/破棄の非対称が消える | 両方が同じキュー・同じ同期点・同じ通知経路に乗る。「外して付け直す」順序が保たれる |
| ワーカーからの Spawn が追加コストなしで可能 | World の外の Entity は誰とも共有していない=どのスレッドで組み立てても安全。World に mutex は要らない |
| **同期的な書き味が保たれる** | 組み立て中は `entity.AddComponent(...)` を直後に呼べる。Bevy の Commands のように「設定をコマンドとして積む」書き直しが要らない |

4 つ目が Bevy 型(全構造変更をコマンド化)に対する利点。`DeferredDestroy.md` §5 で「生成を遅延すると、作った
直後に触るコードが全滅する」としたが、Attach 方式ではそれが起きない。

```cpp
// どのスレッドでも可。World からは見えない
Entity entity{ "Enemy" };
entity.AddComponent(new TransformComponent());   // 直後に触れる
entity.AddComponent(new StaticMeshComponent());

EntityHandle h{ world.Attach(std::move(entity)) }; // ハンドルは予約。実際の取り付けは同期点
world.Detach(h);                                   // 同上(現 DestroyEntity に相当)
```

階層はサブツリー単位で Attach する(Prefab / Level を丸ごと外で組み、最後に 1 回)。

World の型索引(`WorldTypeIndex.md` D9)は World 所属のコンポーネントだけを持ち、外で組み立て中の Entity は索引外。
Attach を実装するときは、Attach 点でその Entity(サブツリー)の全コンポーネントを索引へ一括登録する(同書 §9)。

## 4. 採らないもの

| REDengine の規則 | 採らない理由 |
|---|---|
| Spawn は非同期のみ・完了を待てない | 1,500 万オブジェクトをロード画面なしで流すための制約。エディタ同期・ツール・テストは「作ってすぐ使う」方が圧倒的に書きやすい。同期の組み立てと非同期の組み立ての両方を許し、入口だけ Attach に揃えれば足りる |
| Entity / component 間の直接通信を禁止しイベントのみ | バケット単位の並列更新のための規則。代償としてゲームプレイが全てイベント駆動になり因果が追いにくい。ゲームスレッド単一書き手で足りている間は直接アクセスの方が生産的 |

どちらも REDengine の規模と並列度に対して払っているコスト。Zen が同じ要件(大規模ストリーミング・Entity 更新の
並列化)を持った時点で再検討する。

## 5. 現行から残すもの

- `EntityHandle`(世代付き)/ `ComponentHandle`、永続の `EntityId` / `ComponentId` の分離(`XxxId`=永続 / `XxxHandle`=ランタイム)
- 描画側への push(binder + feature ハンドル)。REDengine の `OnAttach`/`OnDetach` で RenderProxy を作って渡す形と同じ構造
- 位相付き `TickScheduler` と、`FlushChangedEntities` 直前の同期点
- Entity が多相コンポーネントを所有する形(エディタ・reflection・詳細パネルとの相性)
- 単一書き手の World(mutex を入れない。ワーカーは「積む」だけ)

稼働中の Entity へのコンポーネント付け外しは Attach 方式でも残る構造変更。現行どおり遅延を基本とし、必要に
なったら pending ビットを `Entity` の検索 API の内側だけで弾く(`DeferredDestroy.md` §4 既知の制約)。

## 6. 移行パスと着手条件

全面的な作り直しは不要。Zen には World 未所属の `Entity` を単体で構築できる仕組みが既にある
(`Entity::DestroyComponent` の `_world == nullptr` 経路・`WorldObserverTest.StandaloneEntityDoesNotNotify`)。

1. `World::Attach(Entity&&)` を現行 API の**隣に**追加(同期点で slot_map へ入れ、`_world`/`_id` を焼き込み、全コンポーネントを
   型索引へ登録し(§3)、完成通知を 1 回飛ばす)
2. `PrefabInstantiator` を最初に移行(Level / Prefab を外で丸ごと組み、最後に 1 回 Attach)。将来の非同期ストリーミングの入口になる
3. `WorldClone` / プレビュー / SceneSync を順次移行し、`NotifyEntityReady` の呼び出し元が 0 になったら撤去
4. ワーカーからの Spawn が要件になったら、ハンドルの並行予約(アトミック採番)を slot_map の外側に足す

先行して済ませたもの(2026-09-20): `ComponentHandle` の採番カウンタを `std::atomic<uint64_t>` 化
(`Entity.cpp`)。World 未所属の Entity は単一書き手契約の外にあり、ワーカーで `AddComponent` され得るため、
採番だけはスレッドを問わず一意でなければならない。`ComponentHandle` を slot_map のキーにする案は採らない
(引く需要が無い / World に入るまで発行できず本方式と噛み合わない / World ごとに番号空間が割れる /
単調カウンタの方が「再利用されない」保証が強い)。**2026-09-20 追記**: `ComponentHandle` は `{ serial, owner }` になり、
単独で解決できる(`ComponentHandle::Resolve` = Entity を slot_map で O(1) に引いて数要素を走査。新しいレジストリ不要)。
同一性は `serial` だけ(World の外で組み立てている間は `owner` が未定のため)。`EntityReference.md` §2。

**着手条件**(どれかが実際の問題として現れたとき):
- 非同期ストリーミング(World Partition のセル単位ロード)でゲームスレッドの組み立てが律速になった
- `NotifyEntityReady` の呼び忘れ/二重呼びによる不具合が再発した
- ゲームプレイ側で「外して同フレームで付け直す」が必要になり、`*Immediate` の規約では守り切れなくなった

それまでは現行(即時生成 + 遅延破棄)で当面の安全性は確保できている。
