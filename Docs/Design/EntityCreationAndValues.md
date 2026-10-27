# Entity を作る / 部品の値を読む・書く(2 つの入口)

2026-10-27(旧 `EntityAssembly.md` を置き換え)。真実はこの文書と `AGENTS.md` §3 の規約。

## 原則(死守)

**Entity を「作る」と、部品の値を「読む / 書く」は別の部品で、それぞれ入口は 1 つ。** UE の `SpawnActor`(作る)+ `FArchive`
とプロパティタグ(値)、Unity の `Instantiate` / `AddComponent(Type)`(作る)+ SerializedFile(値)と同じ形。

- 両方を束ねる「組み立て」の層を作らない。
- 呼び手(エディタ同期・cooked の実体化・World の複製・cook)が経路ごとに選ぶ変種(Create / Upsert / Prepare / Assemble …)を作らない。
- 名前からの型の解決は型の登録簿の仕事。作る入口は型だけを受け取る(UE の `FindObject<UClass>` → `NewObject`、C# の `Type.GetType` →
  `Activator.CreateInstance` と同じ。Unity の `AddComponent(string)` は Unity 5 で廃止された)。
- 値の形式は 1 つ(ZTFS v2 名前キー document。C# `StructValueTaggedCodec` と同じ wire)。
- 経路で違ってよいのは**供給元の事情**だけ: どこから来たか、参照 id の意味と対応表、個体の特定(エディタのコンポーネント id 等)、
  資産のルート要求の有無、完成を知る時点。

### なぜ(2026-10-27 の経緯)

旧 `EntityAssembly`(自由関数 20 個。部品 1 個を付けるのに Create / Upsert / Prepare / Assemble / ApplyComponentValues /
ApplyNamedFieldDocument / ApplyNamedFields の 7 通り)は「経路ごとに別々に書いて片方だけ直る」事故を止めるために作られたが、
経路ごとの変種を 1 か所に集めただけで、呼び手が選ぶ形は残っていた。値の読み口も 2 本(SceneSync = 名前キー、cooked = タグ付き
バイナリ)あり、片方が String を捨てていたため PIE だけ衝突プリセット名が空になった(#54)。

## 1. 作る

| 何を | 入口 | メモ |
|---|---|---|
| Entity | `World::CreateEntity(const EntitySpawnDesc&)`(`ZnEngine/Entity/World.h`) | 名前・親・兄弟の位置・可視・安定キー。`CreateEntity(name)` はその短縮形。部品はまだ無い |
| 部品の型 | `ComponentClass`(`ZnEngine/Entity/ComponentClass.h`) | C++ の `TypeInfo` か managed のスクリプト型名の**どちらか 1 つ**を表す値(UE がブループリントも `UClass` で表すのと同じ)。`&T::StaticTypeInfo()` から暗黙に作れる |
| 名前 → 型 | `FindComponentClass(name)` | C++ の reflection に名前があればその型、無ければスクリプト型(ゲームアセンブリの後着・知らない型でもアンカーは作れ、値を失わない) |
| 付いている部品の型 | `ComponentClassOf(component)` | スクリプトのアンカーはそのスクリプト型。比べる・同じ型で作り直す(World の複製)ときに使う |
| 部品 | `Entity::CreateComponent(const ComponentClass&)` | **作る入口はこれ 1 つ**。C++ の型は reflection で構築、スクリプト型はアンカー(`ScriptComponent`)を足す。`ZNCLASS(DisallowMultiple)` の規則もここで守る(同じ実型なら既存の個体を返す、違えば nullptr。どちらも Warning)。`ScriptComponent` を C++ の型として作ることはできない(どのスクリプトかが無い) |
| 外す | `Entity::DestroyComponent(handle)`(遅延)/ `DestroyComponentImmediate(handle)` | もう居ない・別の Entity の個体なら何もしない |
| 完成 | `World::NotifyEntityReady(id)` | 呼び手が「その Entity の部品と値が揃った」時点で出す(UE の `FinishSpawning` にあたる)。物理・アニメ・描画の結線はここから |

## 2. 値を読む / 書く

`ZnEngine/Entity/ComponentValues.h`。

| 入口 | 意味 |
|---|---|
| `ReadComponentValues(object, type, document, ComponentValueSource{ refs, rootRequests })` | document にあるフィールドだけを入れる(欠落 = 今の値・未知 = 無視)。スクリプトのアンカーは値が不透明なので、中のオブジェクト参照だけを実行時ハンドルへ書き換えて持たせ、World の `NotifyScriptValuesChanged` で知らせる。`EntityComponent` 派生は最後に `MarkChanged`(World 未所属なら no-op)。戻り値 false = document が壊れている |
| `WriteComponentValues(object, type, refs)` | 逆(Transient は書かない)。`refs`(ハンドル → id)があれば参照も id で書く。無ければ参照は書かない。アンカーは持っている document を返す |
| `ObjectRefLookup` | 読む向きの参照の引き当て(id → ハンドル。**その場で**)。未知の id は無効ハンドル |

供給元の事情(`ComponentValueSource`):

| 供給元 | 参照の id | `refs` | `rootRequests` |
|---|---|---|---|
| エディタ同期(`SceneSyncWorldApplier`) | エディタのセッション id | エディタ id の対応表(相手が未着なら無効 → エディタが参照元を送り直す) | ResourceManager(ライブ World は ImportMap を持たない) |
| cooked の実体化(`PrefabInstantiator`) | cooked local id | `ObjectRefResolver`(全部作ってから読むので前方参照も引ける) | null(閉包は ImportMap が運ぶ) |
| World の複製(`WorldClone`。PIE 開始) | 複製元のハンドル値 | `ObjectRefResolver`(同上)。スクリプトの値は書き換えない(managed のインスタンスは `ScriptHost::EnterPlay` が remap で移送する = 書き換えると二重に写る) | null(複製元で解決済み) |
| cook の検証 / レベル分割 | cooked local id | 引かない / 記録だけする引き当て | null |

## 3. 順序(どの供給元も同じ)

```
① 作る: World::CreateEntity → Entity::CreateComponent(個体を対応表へ登録)       ← 全部
② 値を読む: ReadComponentValues                                                   ← 参照先が全部居るので前方参照も引ける
③ 完成: World::NotifyEntityReady
```

- スクリプトの部品には「作る(追加の通知。値は空)→ 値を読む(値の通知)」の 2 回届く。購読者(ScriptHost)のライフサイクルは
  `World::BeginAttachBatch` 〜 `EndAttachBatch` の間止まるので、初期化コードは値の入った状態しか見ない(cooked の実体化とエディタの
  スナップショット受信がバッチで括る)。
- スクリプトの `World.CreateEntity`(ScriptHost の `NativeCreateEntity`)は Transform を付けた**その場で完成を通知する**
  (Unity の `new GameObject` と同じ = 部品は生きている Entity へ後から足す)。以後の `AddComponent` は各層の「完成後の追加」の
  結線要求になる(後から足したスキンメッシュが動かなかった #88 はこれで閉じる。2026-10-27 の main 取り込み)。
- エディタ同期は差分で届くので、① と ② を部品ごとに続けて呼ぶ(個体を対応表へ登録してから値を読む = 自分を指す参照も引ける)。
  個体の特定(エディタのコンポーネント id。0 = id を持たない旧送信側は型で最初の 1 個)は `SceneSyncWorldApplier` の中にある。

## 4. SceneSync の完成通知 / 編集中の World

- `SceneEntityReadyMsg { entityId }`(C# は `EntityReadyMsg`)。エディタは Spawn + 全 AttachComponent の後(スナップショット・新規作成・
  削除の Undo)に送る。既存エンティティへの AddComponent では送らない(`OnComponentAdded` 観測で足りる)。ランタイムは
  `SceneSyncWorldApplier::EntityReady` → `World::NotifyEntityReady`。物理 / アニメ / 描画の結線契約がエディタ World でも cooked と同じになる。
- エディタ World にも Ready が届くので物理のボディは立つが、`WorldPhysicsAttachment` は `BeginPlay`〜`EndPlay` の間だけ Step する
  (編集中のキャラクターが落ちて、その姿勢が PIE の複製に持ち込まれる事故の対策。2026-09-14)。

## テスト

- `EngineTests/ComponentValuesTest.cpp`: 名前 → 型、作る入口の DisallowMultiple、値の適用と壊れた document の拒否、String、
  スクリプトのアンカー(作る → 値を読む → sink の通知・sink 無し・同型の個体 2 つ)、Entity の記述、書き戻しの往復と C# との golden、
  全 kind の往復(旧タグ付き読み口との突き合わせ)、cooked の読み口は資産のルート要求をしない。
- `EngineTests/ObjectRefPropertyTest.cpp`: 参照の引き当て(エディタ同期・cooked・複製)と同型の個体。
- `EngineTests/PrefabSpawnTest.cpp`: 実 cooked(SpeedSter の PF_Runner。無ければ理由つき SKIP)の値。
- `EditorRuntimeTests/SceneSyncWorldApplierTest.cpp`: 個体の特定・スクリプトの通知の順序・String が届く。
- `ScriptingTests/ScriptObjectRefTest.cpp`: 不透明な document の参照の書き換え(アンカーの値を読む入口)と cooked / 複製のスクリプト参照。

## 残り

- タグ付きバイナリ(`SaveTagged` / `LoadTagged`)は UI レイアウトの保存(`UiLayoutSerializer`)にだけ残る。部品の値には使わない。
  UI も同じ値の形式に寄せるかは別件(部品ではなくウィジェットの木)。
- 完成通知の後に立ったサブシステムが既存エンティティを拾う catch-up と、通知の冪等性。
