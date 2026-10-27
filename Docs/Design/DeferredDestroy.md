# 遅延破棄(Deferred Destroy)設計

作成: 2026-09-20。状態: **実装済(2026-09-20。テスト済・実機起動確認済)**。

Entity / Component の破棄を「要求」と「実行」に分け、実行をフレーム内の決まった 1 点(同期点)へ寄せる。

## 1. 動機

破棄が即時だと、次の 2 つがフレームの途中で起きる。

- **手元のポインタが死ぬ**: `Entity* player{ world.GetEntity(h) }` で引いた後、同じ関数の途中で誰かが
  `DestroyEntity` すると use-after-free。
- **走査中のコンテナが書き換わる**: スクリプトの Update 中に `Destroy()` が呼ばれると、managed 側の
  インスタンス表と native の観測者通知が、走査の最中に構造を変える。

破棄を同期点へ寄せると、参照の持ち方が 2 層に整理できる。

| 範囲 | 手段 | 保証 |
|---|---|---|
| フレーム間 | ハンドル(`EntityHandle` / `ComponentHandle`) | 引いた時点で生死が分かる(slot_map の version 照合 = index 参照 + 比較 1 回) |
| 同期点まで | 生ポインタ | 同期点を越えない限り有効 |

「フレームの頭で 1 回解決し、その中はポインタで触る」が安全に書ける。遅延破棄とハンドルは**代替ではなくセット**
(遅延破棄を入れてもフレームを跨ぐ参照はハンドルのまま。Godot も遅延破棄を持ちつつ `is_instance_valid` を要する)。

## 2. API

| API | 意味 |
|---|---|
| `World::DestroyEntity(h)` | **要求**(既定)。キューへ積むだけ。無効/失効ハンドルは no-op |
| `Entity::DestroyComponent(h)` | **要求**(既定)。World 未所属の単体 Entity は同期点を持たないので即時 |
| `World::FlushPendingDestroys()` | **同期点**。要求順に通知 + 実破棄。再入禁止 |
| `World::HasPendingDestroys()` | 未実行の要求の有無(テスト/診断) |
| `World::DestroyEntityImmediate(h)` / `Entity::DestroyComponentImmediate(h)` | その場で破棄(旧来の挙動)。オーケストレーション層専用 |

### 要求から同期点までの状態

**フラグは持たない。対象は完全に生きている。** `GetEntity` で引け、`Roots()` / `FindComponentByType` /
`ForEachComponent` に出て、World の型索引(`World::ComponentsOf<T>()`。`WorldTypeIndex.md` D6)にも出続け、
観測者への通知も飛んでいない。索引から外れるのは即時破棄(`DestroyComponentImmediate` / `DestroyEntityImmediate`)の
時点で、`FindComponentByType` の可視性と一致する。「死にかけ」を読む側が意識する必要は無い
(フラグ型=「生きているが死にかけ」の判定がコード全体に散る負債を避けた)。

### 同期点で起きること

要求順に 1 件ずつ、旧来の即時破棄と同じ処理を行う(entity は子が先・親が後で `OnEntityDestroyed`、
component は `OnComponentRemoving` → 取り外し → 変更マーク)。

- 重複要求・親の破棄に含まれた子の要求は、その時点で失効ハンドルなので no-op。
- 通知コールバックが更に破棄を**要求**してよい(キューへ積まれ、同じ flush の続きで処理される)。
- コールバックや World の走査中から `FlushPendingDestroys` を呼んではならない(`ZEN_CHECK` で検出)。

## 3. 同期点の位置

**描画同期 `RenderSceneBinder::FlushChangedEntities` の直前**。World の所有者が呼ぶ。

| World | 呼ぶ場所 |
|---|---|
| editor / game | `EngineLoop`(PreRender tick の後・`FlushChangedEntities` の前) |
| プレビュー | `PreviewViewportSession`(同じ位置) |
| サムネイル(4 scene) | `AssetThumbnailSubsystem`(同じ位置) |
| ヘッドレス(テスト/ツール) | 所有者が任意の安全点で |

描画より前に置く理由: 破棄済みのものが今フレームに描かれない(ゴーストフレームなし)。破棄が積む変更マークも
直後の flush が同フレームで拾う。FrameBegin / Update / PreRender の要求は同フレーム、PostRender の要求は
次フレームのこの点で実行される。ポインタの有効範囲は「同期点まで」であり、PostRender は引き直すこと。

## 4. 即時 API を残す理由

生成(`CreateEntity` / `AddComponent`)は即時のままなので、破棄だけ遅延すると**「外して同フレームで付け直す」
処理の順序が入れ替わる**。

```
即時:  Detach(A旧) → Attach(A新)            … 期待どおり
遅延:  Attach(A新) → [同期点] Detach(A旧)   … 付け直しの間、旧 A が検索に出る
```

エディタ同期の Attach は個体の対応表(旧: `AttachScriptComponent` の `FindScriptAnchor`)で既存の個体を引くため、遅延だと「死にかけの旧アンカーを再利用 →
同期点で消える」になる。これを踏むのはエディタ同期(SceneSync)の Detach→Attach で、ここは FrameBegin の
オーケストレーション点(走査中でもコールバック中でもない)なので即時で安全。Unity の
`Destroy`(ゲームプレイ)/`DestroyImmediate`(エディタコード)と同じ分担。

| 呼び出し側 | API | 理由 |
|---|---|---|
| `ScriptHost`(C# `Entity.Destroy()` / スクリプト除去) | 遅延 | Update の最中に呼ばれる=導入の主目的 |
| 今後のゲームプレイ C++ | 遅延(既定) | 同上 |
| `SceneSyncWorldApplier`(BeginLoad / Destroy / DetachComponent) | 即時 | Detach→Attach の順序依存。オーケストレーション点 |
| プレビュー/サムネイル/配置ゴーストの差し替え | 即時 | 自前 World を決定的に描き直す |

**即時 API を反復中・観測者コールバック中・ゲームプレイコードから呼ばないこと。**

### 既知の制約

遅延経路で「同じ型のコンポーネントを外して同フレームで付け直す」と、上の順序入れ替わりを踏む(Unity と同じ
既知の落とし穴)。現状これをやるゲームプレイコードは無い。必要になったら、コンポーネントに pending ビットを
持たせて `Entity` の検索 API(`FindComponentByType` / `ForEachComponent`)の内側だけで弾く(判定を外へ
漏らさない)のが最小の拡張。

## 5. やらなかったこと

- **生成の遅延**: 単一書き手のゲームスレッドでは、生成は誰の参照も壊さない(壊し得るのは走査中のコンテナの
  イテレータだけ=局所)。ワーカーからの Spawn が必要になった時点で足す。足し方は Bevy の Commands 型
  (設定をコマンドとして積む)ではなく、**World の外で組み立てて同期点で Attach する**形を第一候補とする
  (`EntityLifecycle.md`。作った直後に触る現行のコードスタイルを保てる)。
  World に mutex を入れる案は採らない(`GetEntity` の読み取り経路がロック対象になる)。
- **entity 破棄時の component 単位通知**: 既存契約(entity 全体の破棄に含意)を維持。購読者は entity 単位で
  後始末する。World の型索引(`WorldTypeIndex.md` D7)だけは観測者とは別に World 内部で外す(`OnEntityDestroyed` を
  配った後・`_entities.erase` の直前に、その Entity の全コンポーネントを一覧から除く)。
- **即時 API の「反復中は呼ばない」(§4)の緩和**: `World::ComponentsOf<T>()` の `ComponentRange` を走査している間も
  同じ禁止がそのまま適用される。索引は墓石で走査が壊れないように作ってあるが、それは誤って呼ばれたときの被害を
  限定するだけで許可ではない(`WorldTypeIndex.md` §4.5)。
- **`ComponentHandle` の廃止**: 遅延破棄はフレーム内の安全、ハンドルはフレーム間の安全で、守る範囲が違う。
  binder は遅延 diff のために「既に無いものを名指せる・再利用されない値」を必要とする。

## 6. テスト

`EngineTests/DeferredDestroyTest.cpp`(7 件): 同期点まで生存 / 重複・失効要求 / component の遅延 /
要求順 / **走査中の破棄要求が走査を壊さない** / flush 中の連鎖要求 / 即時 API。
破棄直後に結果を見る既存テスト(19 箇所)は、World の所有者として `FlushPendingDestroys()` を明示する形に更新。
