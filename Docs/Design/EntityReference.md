# Entity / Component 参照 設計メモ

作成: 2026-09-20(同日レビュー反映で 5 回改訂)。状態: **設計メモ(未着手)**。コンポーネントから別の Entity / Component を参照し、エディタで
設定・保存できるようにするための仕様。**採用方針は §3(identity = コンテナ + スコープの連鎖 + コンテナ内 id の複合)**。操作ごとの契約は §4。

改訂 2 の要点: 初版の「保存値=相対パス(`TargetRef` と同じもの)」を取り下げた。`TargetRef` は**上書きの宛先**
(テンプレートのどの要素か)であり、**オブジェクト参照**(配置されたどの個体か)とは別の概念。前者は Prefab の構造に
従属してよいが、後者を従属させると Prefab 化・Unpack・ネスト組み替えで対象が残っていても参照が壊れる。
関連: `DeferredDestroy.md` / `EntityLifecycle.md` / `EntityCreationAndValues.md`。

## 1. 精査で確認した事実(現行コード)

| 事実 | 根拠 |
|---|---|
| Prefab インスタンスの中身(派生エンティティ)の `EntityId` は**セッションローカルで保存されない** | `TargetRef.cs` の doc「派生エンティティの EntityId はセッションローカル(保存しない)」。`PrefabMerger.Hydrate` は前回の id を引き継ぐか `AllocateEntityId()` |
| Prefab の中を指す**唯一のキーは `TargetRef`**(prefab-local id のパス。ネストは `"7/2"`)。「パス以外の指し方を作らないこと」 | `TargetRef.cs`。この一文は**上書きの宛先**についての規則として維持する。オブジェクト参照(§3)は別概念なので対象外 = 実装時に doc コメントへその旨を足す |
| 永続エンティティと派生エンティティを統一して指す型が既にある: `AnchorRef`(`Persisted`=EntityId / `Target`=TargetRef) | `TargetRef.cs`。ネストしたインスタンスの親指定に使用 |
| ネスト内の local 指定は `Compose(prefix, relative)` でドキュメント内の絶対パスへ合成される | `PrefabMerger.cs:221` |
| 削除の Undo は**同じ `Entity` オブジェクトを付け直す** = `EntityId` は保たれる | `SceneChanges.cs` `DeleteEntity.Invert → LinkEntity(_entity)` |
| cook は平坦化し、走査順の連番 `next++` を振り直す(エディタの `EntityId` は cooked に入らない) | `PrefabJsonWriter.cs:65-68` |
| レベルも Prefab も同じ `SpawnCookedEntities` で実体化。local→`EntityHandle` の表 `localToNative` は spawn ごとの使い捨て | `PrefabInstantiator.cpp:58-60,106` |
| エディタ接続(SceneSync)はセッションの `EntityId` で 1 体ずつ届く。対応表は `SceneSyncWorldApplier::_toNative`(private) | `SceneSyncWorldApplier.cpp:64-68` |
| 「同じ型のコンポーネントは 1 つ」は**エディタと wire だけの不変条件**で、エンジン全体では成立しない | C++ は同じ `LightComponent` を 2 つ足して共存を確認するテストがある(`WorldTest.FlatLightComponents`)。`FindComponentByType<T>` は多相 `Cast<T>` の**最初の一致**を返す = 基底型で引くと派生が複数候補になり得る |
| 採番は**削除済み id を再利用し得る** | `EntityDocument.ScanMax` は「現存する最大 id」から再開(採番上限は保存していない)。`NextInstanceId` は `Instances.Max + 1` = **同一セッション内でも**最大のインスタンスを消すと同じ番号が次に出る |
| 派生 id の対応表は再マージのたびに**今回の結果で置き換わる** | `PrefabLevelExtension.Merge`: `state.EntityIds[instanceId] = result.EntityIds`。テンプレートで消えた `TargetRef` は表から落ち、後で戻しても新しい `EntityId` が出る |
| 削除の Undo は、ランタイムへ**ルートしか再送しない** | `SceneSyncService.OnLocalChanged`: `Deleted && inverted` で `change.Entity` の Spawn + `SendComponents`(非再帰)+ EntityReady。エディタは部分木ごと戻るが、子孫はランタイムに再生成されない |
| **Prefab 化は実装済み**(選択した部分木 → Prefab アセット + 元をインスタンスへ置換) | `EntityToPrefabDropHandler.CreatePrefab`: `EntityCloner.Clone`(id を 1 から振り直し)→ 書き出し → `DeleteEntity(source)` → `Instantiate` |
| Prefab の伝播は**レベルを dirty にしない**(保存内容 = 参照 + 疎な上書きは不変) | `EntityDocument.ApplyDerivedChanges`(`EntityDocument.cs:281`): Undo に積まない / dirty にしない / Changed は出す。→ 「個体ごとの対応表をレベルに保存する」方式は、テンプレートに要素を 1 つ足すだけで配置先の全レベルの保存内容を変えるので採れない |
| 派生エンティティのセッション id は**ドキュメントの allocator から採る** | `PrefabLevelExtension.Merge`: `Materialize(instance, document.AllocateEntityId, document.AllocateComponentId, …)`。永続 id と派生 id が同じ番号空間・同じカウンタ |
| 採番経路は 1 本ではない | `EntityDocument.ScanMax`(現存最大から再開)/ `LevelPersistence.Hydrate` の移行(`MaxComponentId` + 1。`LevelPersistence.cs:103`)/ `NextInstanceId`(`Instances.Max + 1`)/ `EntityCloner`(1 から振り直し)/ cook・diff 用の使い捨て連番 |
| 実装済み: シーン上の複製・配置済みインスタンスの複製・コピー&ペースト(§4・下の実装記録) | — |

## 2. 型

**C++ のプロパティ型はハンドル。** シリアライズするときに id(identity)へ変換し、デシリアライズで id からハンドルへ戻す。
実行時に作った Entity への参照も、エディタで設定した参照も、同じ型で持つ。

```cpp
/** 型なし。データは全部ここ。 */
struct ComponentHandle
{
    EntityHandle owner{};     // 引くための手がかり(slot_map の 64bit キー)
    uint64_t     serial{0};   // 単調カウンタ(atomic・再利用なし)。**同一性はこれだけで決まる**

    [[nodiscard]] bool IsValid() const noexcept { return serial != 0; }
    [[nodiscard]] EntityComponent* Resolve(World& world) const;   // GetEntity(owner) → serial で走査
    // 等値・ハッシュは serial だけ
};

/** 型あり。メンバは足さない(sizeof は ComponentHandle と同じ)。 */
template<class T>
struct TComponentHandle final : ComponentHandle
{
    static constexpr auto kComponentTypeId = …;                    // reflection のダックタイプ検出用(保存しない)
    explicit TComponentHandle(const ComponentHandle& untyped);      // 型なし → 型ありは明示。検査は Resolve 時
    template<class U> TComponentHandle(const TComponentHandle<U>&); // Derived → Base は暗黙
    [[nodiscard]] T* Resolve(World& world) const;                   // 基底の Resolve + Cast<T>。失敗は nullptr
};

ZNPROPERTY() EntityHandle                   _anchor;   // Entity への参照
ZNPROPERTY() ComponentHandle                _any;      // 型を問わないコンポーネント参照(ピッカーは全コンポーネント)
ZNPROPERTY() TComponentHandle<FooComponent> _target;   // 型で絞ったコンポーネント参照
```

- **`ComponentHandle` は既存の型の拡張**(今は単調カウンタだけ)。`owner` を足して単独で解決できるようにし、
  `EntityHandle` と対称にする。`{ EntityHandle, ComponentHandle }` の組を別の型にしない(コンポーネントを指す値を 2 種類にしない)。
  型ありは型なしへ暗黙に渡せる(メンバを足さないのでスライスで何も落ちない)。
- **等値を `serial` だけにする理由**: Entity を World の外で組み立てている間(`EntityLifecycle.md`)は `owner` が未定。
  `owner` を等値に含めると Attach の前後で同じコンポーネントのハンドルが一致しなくなる。`owner` は解決を O(1) にする付加情報。
  binder の冪等な遅延解放(「既に無いものを名指す値」)は `serial` が再利用されないのでそのまま成り立つ。
  World にコンポーネントのレジストリは作らない(Entity を O(1) で引いて数要素を走査。World が持つ型 → コンポーネント
  一覧の索引 `WorldTypeIndex.md` は World 単位の問い合わせ用で、`Resolve` の経路には使わない)。
- **コンポーネント参照は「Entity + 型」ではなく特定のコンポーネントを指す。** `(Entity, T)` の一意性はエンジン全体では
  保証されない(§1)。`T` は検証(不一致なら `nullptr` + エディタで「型不一致」表示)とピッカーの絞り込み。
- 命名規約どおり: `XxxId` = 永続(保存される)/ `XxxHandle` = ランタイム(保存しない)。保存されるのはエディタ側の
  identity(方針 7)で、ハンドルの値そのものはどの層でも保存されない。

### ハンドル ⇔ id の変換点

| 境界 | 方向 | 手段 |
|---|---|---|
| cooked の spawn(`SpawnCookedEntities`) | cooked local id → ハンドル | spawn ごとの表 `localToNative`(親子の結線用に既にある)。**全 Entity / コンポーネントを作り終えてから**参照プロパティを変換する(2 パス目)。コンポーネントは cooked のコンポーネント local id → `ComponentHandle` の表を同じ spawn の中で持つ |
| SceneSync の受信(`SceneSyncWorldApplier`) | セッション id → ハンドル | `_toNative` / `_componentToNative`。知らない id は無効ハンドル。相手が後から届く場合は、エディタが参照元を送り直す(§5) |
| SceneSync の送信・スキーマダンプなど C++ → 外 | ハンドル → セッション id | `_toEditor` |
| PIE(`CloneWorld`) | `EntityHandleRemap`(既存)に `ComponentHandle` の旧 → 新を足し、参照プロパティを reflection で列挙して書き換える |
| 将来 C++ 側でシリアライズする場合(セーブデータ等) | ハンドル ⇔ identity | reflection のシリアライザに「参照の変換器」を文脈として渡す(参照の kind を見たら変換器を呼ぶ)。プロパティ型は変えない |

## 3. 採用方針(ここまで確定)

1. **参照は個体の identity を指す。Prefab の構造上の位置(`TargetRef`)を値にしない。**
   `TargetRef` は上書きの宛先専用に戻す。両者は既定では同じ情報から決まるが、型も意味も別。
2. **派生個体の identity は、通常は決定的に導出する(保存しない)。**
   `identity = 所属インスタンスの identity に、元要素の identity キーを継ぎ足したもの`(方針 7 の連鎖)。ネストは段が増えるだけ。
   - 保存・再読み込み・再マージで入力が同じ → 同じ identity。対応表の保存が要らない
   - テンプレートに要素を足しても配置先レベルの保存内容は変わらない(`ApplyDerivedChanges` の契約を守る)
   - 同じ Prefab を 2 体置けばインスタンスが違うので別の identity
3. **構造が変わる操作(Prefab 化 / Unpack / Apply / ネストの組み替え)で参照を守る仕組みは 2 段階で入れる。**
   連鎖を畳まずに持つだけでは、構造を変えれば連鎖も変わる。参照を守る本体は「旧個体と新個体が同じ」という引き継ぎ。

   **第 1 段階(最初の実装): 付け替え。保証範囲 = 参照元を全て読み書きできる編集ドキュメントの中。**
   - 構造変更は「新しい identity の個体に置き換わる」操作として扱い、**編集中のドキュメント全体から旧個体に向く参照を
     列挙して新しい identity へ書き換える**。構造変更と同じ 1 つの Undo 単位。派生個体が持つ値を書き換えた場合は、
     編集ドキュメント側の上書きとして保存する
   - 共通化するのは「参照フィールドを列挙して旧→新の対応表で変換する処理」。**適用範囲は操作で違う**:
     複製 = 複製側の参照だけ(外から原本への参照は維持)/ Prefab 化・Unpack = 編集ドキュメント全体から旧個体に向く参照も含む
   - **列挙できない参照元**(その Prefab を置いている別ドキュメント、そのレベルを Level Instance の元として使うホスト、
     将来の未ロードセル)**からの参照は Missing として保持する**(値は消さない。黙って別物を指さない)。
     Apply は元 Prefab も変更するので、内容によっては下流に同じ影響が出る
   - **契約: 第 1 段階で対応できない構造変更で切れた参照は、第 2 段階を入れても自動では戻らない。** 以前の参照先の
     連鎖は値に残るが、「それが今のどの個体と同じだったか」は構造変更の時点で記録しなければ失われる。自動的な引き継ぎは
     **第 2 段階の導入後に行う操作から**保証する
   - 第 1 段階でも必要な契約(引き継ぎ表の延期とは別件): spawn ごとのハンドルへの変換(§2)と、Missing・復元時の
     id の対応維持(P3・§10 ケース C)

   **第 2 段階(引き継ぎ表)の規則。** 実装は後だが、形はここで決めておく(§10 ケース A・B で検証):
   - **個体の identity キー = 誕生時のキー(誕生キー)。** 構造上の位置が変わっても誕生キーは変わらない。
     **新しく設定する参照にも、常に誕生キーを保存する**(現在位置のキーは保存しない)= 同じ個体を指す値は常に 1 通り
   - 引き継ぎ表は **「誕生キー → 現在位置」の対応**で、**構造変更を行ったドキュメント**に保存する(明示的な編集なので
     dirty になるのは自然。下流は書き換えない)。逆引き(現在位置 → 誕生キー)も同じ表から引く
   - **1 個体につき高々 1 行。** 再度の構造変更は同じ行の**上書き**であって連鎖を作らない(A→B の後に C へ動かせば A→C)。
     誕生した位置へ戻ったら行を消す(番号は P1 で再利用されないので、誕生時の id は必ず空いている)。
     → 引き継ぎの連鎖・循環・同一ドキュメント内の競合は構造上起きない
   - 行の種類は**末端**(個体)と**段の接頭辞**(ネストしたインスタンスごと動いた場合)。両方当たるときは**最長一致**
   - **Undo は「行の前の値」を構造変更と同じ Undo 単位で戻す**だけ
   - 対象が削除されても行は残す(参照値を消さないのと同じ理由。Undo・テンプレートでの復元で戻る)
   - 例: レベルで Prefab 化 → **レベル**の表に `12 → [9], 2`。Prefab P の中で要素 5 をネスト先へ移動 → **P** の表に
     `5 → [n], m`。P を A・B の 2 体置いたレベルの参照 `[A], 5`・`[B], 5` は、各インスタンスが P の表を引いて解決する
     (「以前の実体 id を固定値で保存する」形では足りない: A と B で以前の id が違い、下流レベルの書き換えが要る)
   - 第 2 段階に入ったら、構造変更で参照値は書き換えない(誕生キーが正準なので、付け替えと併用しない)。第 1 段階で
     付け替え済みの個体は、その時点の identity が誕生キーになる(矛盾しない)
   - 具体的な id の動きは §10
4. **エディタでも identity を正本として保持する**(セッション `EntityId` は解決結果のキャッシュ)。参照先が消えても
   **値は消さない**(解決が `nullptr` を返すだけ。消すと Undo・テンプレートでの復元で戻らない)。
5. **ランタイムはハンドルで持つ。id(identity)はシリアライズの境界でだけ現れる**(§2 の変換点)。
   ランタイムに**永続 id** の索引・Entity のランタイム id・コンポーネントの永続 id メンバは足さない(World が持つ
   型 → コンポーネント一覧の索引 `WorldTypeIndex.md` は id を介さない別物で、この方針の対象外)。
   ライブ同期の順序と復活(参照先が後から届く / 削除 → Undo でハンドルが変わる)は、エディタが**参照元を送り直す**
   ことで吸収する(§5・§10 ケース C)。
6. **identity を構成する id は再利用しない(前提 P1)。** 「削除して戻せば同じ identity」は**同じ元要素 id を
   復元した場合(Undo 等)だけ**。同名・同型の要素を新規作成したら別の identity でなければならない
   = Prefab アセット側の採番にも P1 が要る。

7. **identity は「コンテナ + スコープの連鎖 + コンテナ内 id」の複合にする(2026-09-20 決定)。全体としてグローバルに一意。**

   ```
   同じドキュメント内の直置き個体:  コンテナ内 id(コンテナは暗黙)
   (別ドキュメントの個体:          コンテナの AssetId + コンテナ内 id   … 当面は使わない。下記)
   Prefab / Level Instance の中身:  [インスタンス id]… + 元要素の id      (ネストは段が増える)
   コンポーネント:                  [それを**定義した**ドキュメントまでのインスタンス id]… + そこでのコンポーネント id
   ```

   - **コンポーネントは所有 Entity にぶら下げない(2026-09-21 改訂・レビュー指摘 3)。** スコープは「そのコンポーネントを
     **追加したドキュメント**」で決まる(所有 Entity のスコープから推測しない)。`ComponentId` は文書単位で採番されるので、
     Entity の id を重ねなくても一意。Level → House → Door で Door の Entity に同じ番号 5 が 3 個付いても衝突しない:
     Door が定義 = `20/11/#5` / House が足した = `20/#5` / Level が足した = `#5`(`20` `11` は配置 id)。
     所有 Entity は別の関連(実体化した木)から引く。旧形式 `Entityのパス#id` は定義元を証明できないので**読まない**
     (値は保持・未解決として表示)。上書きの宛先 `TargetRef` も同じ指し方(下記 §7 の状況メモ)

   - コンテナ内 id は今の `uint64` 連番のまま(**保存形式の移行は不要**)。再利用しない(P1)。Zen は 1 ドキュメントを
     同時に編集しない(バイナリ + ロック)ので、連番でも並行作成の衝突は起きない
   - コンテナは**パスではなく `AssetId`** で指す(アセットの移動・改名で参照が切れない)
   - **値は畳まない**(構造化キーのまま保存)。保存値同士の衝突が原理的に無く、Missing のとき何を指していたかを辿れる
   - **連鎖の各段は種類を型で区別する**(インスタンスの段の列 + 末端の id)。文字列 `"7/2"` だけだと先頭の `7` が
     「永続エンティティ 7」か「インスタンス 7」か区別できない(`AnchorRef` が `Persisted` / `Target` を分けているのと同じ理由)
   - **個体ごとのランダム GUID は採らない**: レベル / Prefab のアセットを**ファイルごと複製**すると中の GUID も複製され、
     両方を同じ World に載せると衝突する(エディタ外でのコピーは防げない)。複合ならコンテナの `AssetId` が変わるだけで
     内部参照はそのまま有効。未ロードの参照先(セル間・別レベル)も「どのコンテナを読むか」が値から分かる
   - SceneSync の wire とセッション id は `uint64` のまま(永続 identity とは別物。送信時にエディタが解決)
   - 他エンジン: Unity(シーン GUID + local file ID + Prefab インスタンス ID)・UE(パッケージ + コンテナ内で一意な
     オブジェクト名。Level Instance の中身はインスタンス経由の合成)と同じ形。個体ごとに GUID を振る系(Flax・Stride)は採らない

   弱点と契約:
   - **個体を別ドキュメントへ移すと identity が変わる。** レベル間移動を実装するときに、移動元へ引き継ぎ(転送先)を
     残すか、参照を付け替えるかを決める。World Partition のセルはレベル内の設定なので該当しない
   - **参照先 Prefab の差し替え = 新しい `InstanceId`。** 値の各段に `ResourceId` は入れない(1 段 16B の増加を避ける)。
     差し替え後、旧 Prefab の要素への参照は Missing になる(V9)
   - **同じコンテナを 1 つの World に複数回載せる場合**(将来の Level Instance・実行時の多重 spawn)は、ロード / spawn 単位の
     id が連鎖の先頭の段になる。Prefab インスタンスと同じ 1 段として扱う
   - **内側から外側(ホスト)の個体は相対では指せない**(連鎖に「親へ戻る」段は無い)。Level Instance の中の個体が
     ホストのレベルの個体を指す値は、Prefab と同じく**ホスト側の上書き**として保存する。これを成り立たせるため、
     Level Instance は「元がレベルであるインスタンス」として **Prefab と同じインスタンス機構(上書き・連鎖・引き継ぎ)に
     乗せる**(別機構にして上書きを持たせないと、内 → 外の参照が保存できない)

   **明示コンテナ形は当面使わない。** World のパーシスタントレベルは常に 1 つで、それ以外(Prefab・将来の Level Instance・
   World Partition のセル)は全てそこからの連鎖で届く。したがって参照は「パーシスタントレベルからの連鎖 + コンテナ内 id」
   だけで足りる。`AssetId` を明示する形は、パーシスタントレベルの外にある個体を指す要件(セーブデータがどのレベルの
   個体かを記録する等)が出たときのために形だけ予約する。「同じレベルをトップレベルとして 2 回ロード」は起こらない。

   コンテナの指し方の契約(Prefab / Level Instance で破綻させないため):
   - **同じスコープ内の参照は必ず相対(コンテナ無し)で保存する。絶対形へ正規化しない。** テンプレート P の中の参照を
     `(P の AssetId, 要素 5)` と書くと、インスタンス化しても「P というアセットそのもの」を指し、World に居ないので
     解決できない。逆に、保存時に**自分自身の `AssetId` が付いた参照は相対へ落とす**(別ドキュメントからの貼り付け等で
     混入し得る。残すとファイル複製で元を指し続け、Level Instance 化で自分の個体ではなくトップレベルを指す)
   - **(明示コンテナ形を使う場合)コンテナに書けるのはパーシスタントレベルになれるドキュメント(レベル)だけ。Prefab の `AssetId` は
     コンテナに現れない。** Prefab は何体も置けるので `(P, 5)` は個体を特定しない。インスタンスの中身は必ず
     置いているレベルからの連鎖 `(L, [7], 5)` で指す
   - **値のスコープは「その値を保存しているドキュメント」で決まる(参照を持つ個体の居場所ではない)。** インスタンス 7 の
     中の個体が持つ参照でも、レベル側の上書きとして保存された値 `12` は「レベルの 12」であって「P の要素 12」ではない。
     `PrefabMerger` がマージ時に、テンプレート由来の値にはインスタンスの連鎖を前置し、上書き由来の値には上書きを
     保存しているドキュメントの連鎖を前置する(今の `Compose(prefix, relative)` と同じ規則)。マージ後は全て
     トップのドキュメントからの連鎖に揃う
   - **インスタンス id は 1 ドキュメントにつき 1 つの番号空間**(Prefab インスタンスと将来の Level Instance で共有するか、
     段に種類を持たせる)。連鎖 `[k, 7]` の各段が何のインスタンスかを取り違えない
   - 引き継ぎ(方針 3)の表は、それを保存したドキュメントがロードされていれば引ける。別ドキュメントからの参照
     `(L, 12)` も、L の表を経由して Prefab 化後の個体へ解決される

### ネスト(Prefab の中の Prefab / Level Instance の中の Level Instance / 混在)

```
L(パーシスタント)
└ Level Instance k(元 = M)          … k は L が採番
   └ Level Instance j(元 = N)       … j は M が採番
      └ Prefab インスタンス 7(元 = P) … 7 は N が採番
         └ ネスト 3(元 = Q)          … 3 は P が採番
            └ 要素 2                   … 2 は Q が採番        → identity = [k, j, 7, 3], 2
```

- **各段の id は「そのインスタンスの記録を保存しているドキュメント」が採番する。** 段ごとに番号空間の持ち主が違うので、
  深さが増えても衝突しない。再利用禁止(P1)はドキュメントごとに守れば全体で成り立つ。
- **値のスコープは保存しているドキュメント**(上の契約)なので、どの深さで保存された値も同じ規則で合成できる:
  N が保存した上書き値 `12` は World では `[k, j], 12`。P が保存した値 `5` は `[k, j, 7], 5`。
- **解決は外側から 1 段ずつ降りる。** 各スコープは「残りの連鎖」をまず自分の引き継ぎ表(誕生キー → 現在位置。最長一致)で
  読み替え、その結果を自分の構造で引いて次の段へ降りる。1 スコープで表を引くのは 1 回(方針 3 により連鎖しない)。
  - 段の接頭辞の行が要る例: N でインスタンス 7 を Unpack すると、中にネストしていた Q のインスタンスは N の直下の
    インスタンス 8 になる → `[7, 3]… → [8]…`。レベルで「Prefab インスタンスを含む部分木」を Prefab 化する場合は `[7]… → [9, 3]…`
  - 外側と内側の表は**順に**適用される(外側で読み替えた結果の残りを、降りた先のスコープが自分の表で読み替える)ので、
    優先順位の衝突にはならない
- 途中の段のインスタンスを削除すると、その下を指す参照は全て Missing。同じ元を置き直しても新しい id なので繋がらない
  (Undo なら同じ id で戻る)。
- 循環(P → Q → P)は既存の `PrefabMerger` が検出して展開を止める。Level Instance を同じ機構に乗せれば同じ検出が効く。
- 連鎖の長さ = ネストの深さ(可変長)。cooked では平坦化されるのでランタイムのコストにはならない。
- **Level Instance の中の Prefab**(`[k, 7], e`)と **Prefab の中の Level Instance** は、同じインスタンス機構なら区別なく扱える。
  M を単体で開けば同じ保存内容が `[7], e` として解決される(相対で保存しているため)。ホスト L から `[k, 7], e` への
  上書き・参照も Prefab のネストと同じ規則。
- **cooked の切り方だけが違い得る**: Prefab は置いたドキュメントの cooked 単位へ平坦化されるが、Level Instance は
  別の cooked 単位としてストリーミングする可能性が高い。その場合、L ↔ M の境界を跨ぐ参照は cooked 単位を跨ぐので、
  **M の cooked が「M スコープの連鎖(`[7], e`)→ cooked local id」の表を持つ**。キーが M からの相対なので、M を何体
  置いても表は 1 つで済み、ランタイムは「インスタンス k のロード単位」+ この表で引く(§6)。

### 層ごとの表現

| 層 | 値 |
|---|---|
| **保存(アセット)** | 保存しているドキュメントのスコープで書いた identity(方針 7 の構造化キー。可変長) |
| **エディタのセッション** | 同上が正本。セッション `EntityId` は解決結果 |
| **SceneSync** | 参照先のセッション `EntityId`(送信時にエディタが解決)。wire は `uint64` のまま |
| **cooked** | 参照先の cooked local id(cook が平坦化時に変換)。cooked 単位を跨ぐ参照(セル間・セーブデータ)だけ「連鎖 → cooked local id」の表を持つ。ここは連鎖を 128bit に畳んでよい(cooked は派生データ。cook は参照も個体も全部見えるので衝突を cook エラーにできる) |
| **ランタイム** | `EntityHandle` / `ComponentHandle` / `TComponentHandle<T>`(spawn・受信のときに id から変換。値は保存されない) |

テンプレートに保存された参照はテンプレートのスコープで書く(構造上 Prefab の外を指せない)。インスタンスの参照を
外へ向け直した値は、レベル側の上書きとしてレベルのスコープで保存される(編集時に上書きとして記録・Revert で戻る)。

### 未決

- ~~U1. 引き継ぎ情報の意味と寿命~~ **方針 3 の規則として確定**(誕生キーを保存 / 1 個体 1 行の上書き / 最長一致 /
  Undo は行の前の値を戻す / 削除されても行は残す)。§10 の 3 ケースで検証する。残り: 行の掃除(どの参照からも
  指されていない行を保存時に落としてよいか。Level Instance のホストから指され得るので当面は落とさない)。
- ~~U2. 衝突時の契約~~ **解決**: 保存値は畳まない(方針 7)ので衝突しない。固定幅ハッシュ案(64bit のビット配置 /
  128bit)は、「衝突時に配置先レベルへ例外を保存」が方針 2 と矛盾し、Missing 参照だけが保持する削除済み identity との
  衝突を検出できないため不採用。畳むのは cooked(派生データ)の中だけ。
- ~~U3. 導出の入力~~ **解決**: 参照先 Prefab の差し替え = 新しい `InstanceId`(方針 7)。
- ~~U4. 派生セッション id の採番元~~ **解決(実装済み)**: 派生個体はセッション専用の番号空間から採る
  (`EntityId.DerivedRangeStart`)。保存される採番上限に影響しない。

## 4. 操作ごとの挙動(仕様)

### 保存・ロード

| 状況 | 挙動 |
|---|---|
| レベル直置き A → レベル直置き B | B の永続 `EntityId` を保存。再ロードで復元 |
| Prefab テンプレート内 A → B | prefab-local id を保存。**インスタンスごとに自分の中の B を指す**(2 体置いても混線しない)。ネストも prefix 合成で同様 |
| レベルの L → インスタンス 7 の中の entity 2 | 連鎖「インスタンス 7 → 要素 2」を保存。入力(インスタンス id・元要素 id)は永続なのでセッションを跨いで安定 |
| テンプレート側で参照先エンティティを削除 | 解決できなくなる = Missing(`nullptr`)。値は保持するので、テンプレートで**同じ要素を戻せば**(Undo 等)復活。同名の要素を新規作成しても復活しない(方針 6)。改名・並べ替えは影響なし |
| テンプレート内で参照先をネスト先 Prefab へ移動(構造変更) | 移動を行った Prefab に identity の引き継ぎが保存され、全配置先で参照が保たれる。配置先レベルは dirty にならない(方針 3) |
| 参照先から T を外した | `Resolve` は `nullptr`。エディタは「型不一致」を表示(値は保持) |

### Undo / Redo

| 状況 | 挙動 |
|---|---|
| 参照の設定そのもの | 既存の `SetComponentValuesChange`(Undo 可)。追加の仕組みは不要 |
| 参照先を削除 → Undo | エディタ: 同じ `Entity` オブジェクトが付け直され `EntityId` が同じ = **参照は何もせず復活**。削除中は Missing。ランタイム: 同じ id で Spawn が再送され、続けてエディタが参照元のコンポーネントを送り直し(§5)、プロパティが新しい `EntityHandle` になる。**ただし現状の SceneSync はルートしか再送しない**(§1)ので、参照先が削除部分木の**子孫**だと復活しない。部分木の全 Entity を「親 → 子」の順で再送する修正が前提(参照機能と無関係に、子孫がランタイムに戻らない既存の不足でもある) |
| 参照元を削除 → Undo | 値はコンポーネントごと戻る。同上 |
| 配置済み Prefab インスタンスを削除 → Undo | 同じ機構(オブジェクトの付け直し)。派生 id も同一セッション内は保たれる |

### 複製・置換(Prefab 化だけ実装済み。他は実装するときの仕様)

| 操作 | 挙動 |
|---|---|
| Entity / サブツリーの複製 | 新しい `EntityId` を採番し、複製操作が**旧→新の対応表**を持つ。**「複製集合の中か」は参照値の文字面ではなく、解決した個体で判定する**(引き継ぎがあると、集合内の個体を指す値が集合の接頭辞を持たない。§10 ケース A)。集合の中なら**複製側の個体の誕生キー**へ書き換え、外ならそのまま。外から原本への参照は原本を指したまま |
| コピー&ペースト(実装済み) | 集合内は同上。集合外を指す参照は、**同じドキュメントへ貼るならそのまま**・別ドキュメントなら**空にする**(貼り先に相手が居ない。別ドキュメントの id に偶然一致する事故を防ぐ)。コピーの時点で集合外の参照に目印(到達しない InstanceId を前置)を付けて区別する |
| 配置済み Prefab インスタンスの複製 | 新しい InstanceId。テンプレート由来の内部参照は相対なので**何もしなくても複製側の中を指す**。上書きとして保存された参照値は上の行と同じ規則(**解決した個体が旧インスタンスの中なら**、複製側の対応する個体の誕生キーへ書き換える。「値の先頭が旧 InstanceId か」で判定しない)。引き継ぎ表の行は複製しない(複製は新しい個体で、誕生キー = 現在位置)。外への参照はそのまま |
| Prefab / レベルのアセット複製(ファイル複製) | 新しい AssetId。コンテナ内 id は同じで、内部参照はコンテナ暗黙なので**そのまま有効**。他ドキュメントからの参照は元のアセットを指したまま。元と複製を同じ World に載せても衝突しない(方針 7) |
| Apply(レベルで足した個体をテンプレートへ押し込む。未実装) | 第 1 段階は編集中のレベル内の参照を付け替え(元 Prefab も変更するので、内容によっては他の配置先に影響)。第 2 段階はレベルの引き継ぎ表に `15 → [7], e`。他の配置先では普通の派生個体 |
| 個体を別ドキュメントへ移動(未実装) | identity が変わる(方針 7 の弱点)。引き継ぎを残すか付け替えるかは実装時に決める |
| Level Instance(未実装。Zen に現状無い) | Prefab インスタンスと同じ 1 段。内側の参照はローカルなので何体置いても自分の中を指す。外側からは連鎖で指す。内側 → ホストの個体はホスト側の上書きとして保存(Prefab と同じインスタンス機構に乗せる)。ネストは段が増えるだけ |
| **Prefab 化(実装済み。`EntityToPrefabDropHandler`)** | **第 1 段階**: 集合内の参照 → テンプレートのスコープへ書き直す(`EntityCloner` の旧→新の対応表)。集合**外へ**の参照 → テンプレートに保存できないので**レベル側インスタンスの上書き**として残す。集合**外から**元の個体を指す参照 → 編集ドキュメント全体を列挙して新しい identity(`[InstanceId], 要素`)へ**付け替える**。削除・インスタンス化・付け替え・上書きは**同じ 1 つの Undo 単位**(現状は `DeleteEntity` と `Instantiate` が別々の `ApplyLocalChange`)。列挙できない参照元からの参照は Missing(方針 3)。**第 2 段階**: 参照値は書き換えず、レベルの引き継ぎ表に行を足す |
| Unpack(未実装) | Prefab 化の逆。第 1 段階は付け替え、第 2 段階は引き継ぎ表(方針 3)。元の `InstanceId` は再利用しない(P1) |
| インスタンスの参照先 Prefab の差し替え | 新しい `InstanceId` を振る(方針 7)。別物になるので内部への参照は Missing になるのが正しい |

### 実行時

| 状況 | 挙動 |
|---|---|
| 同じ Prefab を N 回 `SpawnPrefab` | 各個体は自分の中を指す。spawn ごとの `localToNative` でハンドルへ変換するので、cooked local id が個体間で同じでも衝突しない |
| PIE(`CloneWorld`) | `EntityHandleRemap`(既存)に `ComponentHandle` の旧 → 新を足し、参照プロパティを reflection で列挙して書き換える |
| 参照先を `DestroyEntity`(遅延破棄) | 同期点までは解決できる。以後は世代の照合で `nullptr`(`serial` も再利用されないので別物に一致しない) |
| 実行時に生成した Entity 同士 | 同じ型(ハンドル)で指す。保存対象外 |

## 5. ランタイムをハンドルにする理由と、ライブ同期の吸収

初版は「ランタイムも id で持ち、使う時に引く(遅延解決)」だった。理由はライブ同期で (1) 参照先が参照元より後に届く、
(2) 参照先の削除 → Undo でハンドルが変わる、(3) PIE で書き換えが要る、の 3 点。見直すと **(1)(2) は SceneSync の
受け側だけの問題**で、そこへ閉じ込められる。(3) は既存の `EntityHandleRemap` に乗る。ハンドルにすると:

- 参照の型が 1 種類で済む(実行時に作った Entity への参照とエディタで設定した参照を使い分けない)
- ランタイムに足すものがほぼ無くなる(Entity のランタイム id・World の**永続 id** 索引・コンポーネントの永続 id メンバ・
  ランタイム id の採番規則が全部不要。型 → コンポーネント一覧の索引 `WorldTypeIndex.md` は id と無関係に持つ)。
  スタンドアロンでは変換は spawn 時の 1 回だけで、以後のコストはゼロ
- 解決は今の `World::GetEntity(handle)`(slot_map の O(1) + 世代照合)のまま

**ライブ同期の順序と復活は、エディタ側の「参照元の再送」で吸収する**(実装済み。当初案の「受信側の待ち表」は不採用)。
identity を持っているのはエディタなので、相手が(再)出現した時点でエディタが参照元のコンポーネントを送り直せば、
ランタイムは届いた id をその場でハンドルへ引くだけで済む(`SceneSyncWorldApplier` は「エディタ id → ハンドル」の表だけ。
Entity = `_toNative` / コンポーネント = `_componentToNative`。知らない id は無効ハンドル)。

- スナップショット: 全個体を送り終えてから、参照を持つコンポーネントだけ 2 パス目で送り直す(参照先が後ろに並ぶ場合)
- 個体が(再)出現したバッチ(生成 / 削除の Undo / テンプレート伝播での再生成): それを指している参照元を送り直す。
  セッション id が変わっていても(テンプレートで消して戻した派生個体)、identity から引き直すので繋がる
  = **P3(セッション id を忘れない)は参照のためには不要になった**
- 解決できない参照は `(0, 0)` を**送る**(省略しない)= ランタイム側の古い参照を確実に外す。エディタの値は消さない
- Attach メッセージに `componentId`(セッションのコンポーネント id)を足した。値の中の参照は AssetRef と同じ 16B
  `{ low = entityId, high = componentId }`

カットシーン設計の `SequenceBindingComponent { Guid }`(`CutsceneModel.md`)は、参照プロパティで置き換えられる見込み。

## 6. 範囲外・未決

- **セッションを跨ぐ識別(セーブデータ)**: ハンドルは World の寿命の間だけ有効。必要になったら、C++ 側のシリアライザに
  参照の変換器を渡し(§2)、§3 の identity(cooked の「連鎖 → cooked local id」の表)で書き出す。
  過去に検討した「`EntityId` のビット予約」は allocator(`ScanMax`)を汚染するため破棄済み。P1 で `ScanMax` 依存は減るが、
  採番経路は複数ある(§1)ので P1 だけで解禁とは言えない。
- **cooked 単位を跨ぐ参照**(World Partition のセル間・Level Instance の内外): ハンドルは**ストリーミングの出入りに耐えない**
  (参照先の単位をアンロード → 再ロードするとハンドルが新しくなり、ロード済みの参照元が持つ古いハンドルは `nullptr` のまま)。
  また参照先が未ロードであり得る。単位を跨ぐ参照にだけ、id で持って使う時に引く**遅延解決型**を別に用意する
  (同一単位内はハンドル、単位を跨ぐものは遅延解決型、の使い分け)。ランタイムのセルストリーミング実装時に決める。今は作らない。
- **保存形式の型の置き場**: `TargetRef` は `ZenEditor.Prefab`(ドメイン)にあり、Core は Prefab を知らない。
  プロパティ型として Core / Reflection に置く中立な identity 型が要る(`TargetRef` とは別の型にする。§3 方針 1)。

## 7. 実装手順(着手時)

**前提(参照機能より先に直す。単独でも価値がある):**
- P1.(**実装済み**)**連鎖のどの段の番号も再利用しない**: `EntityId` / `ComponentId` / `InstanceId` / テンプレート内の要素 id の
  **採番上限の保存**。レベルと **Prefab アセットの両方**。
  採番経路を 1 本に整理する: `ScanMax` / `LevelPersistence.Hydrate` の移行採番 / `NextInstanceId`(§1)。派生 id の採番元は U4
- P2. SceneSync の削除 Undo で**部分木の全 Entity を再送**する
- ~~P3. identity → セッション id の対応をセッション中は忘れない~~ **参照のためには不要になった**(§5: エディタが identity から
  引き直して参照元を送り直す)。再マージで対応表を置き換える挙動(`PrefabLevelExtension.Merge`)は、選択や
  アウトライナーの展開状態が切れる別件の問題として残る。
- P2. は実装済み(下の実装状況)。

**実装状況(2026-09-20)**: 「エディタの値 → 保存 → インスタンス化 → cook → スタンドアロンで解決」と PIE の複製まで実装済み。
全ソリューション Debug ビルド / Json 14・Core 311・Engine 148・RenderIntegration 10・Scripting 26・Physics 52・Asset 13 PASS /
C# は新規 11 件 PASS(既知の 10 件失敗は無関係)/ 実機: Sponza を再 cook して 407 エンティティ・Error 0。

C++:
- `ComponentHandle { serial, owner }`(等値・ハッシュは serial)/ `TComponentHandle<T> : ComponentHandle` / `Resolve`(定義は `World.h`)。
  既存の `.value` は `.serial` へ改名
- `ReflectedKind::EntityRef` / `ComponentRef`(型制約は `structType`)。`GetReflectedKindSize` は 0 = 既定の memcpy 経路に
  落ちたら値を落とす。`EntityHandle` は `kIsReflectedEntityRef` の特殊化、`ComponentHandle` は `kIsComponentRef` のダックタイプで検出
- `ObjectRefTranslator`(ZnCore)を `SaveTagged` / `LoadTagged`(wire = entityId:u64 / + componentId:u64)と
  `WriteReflected` / `ReadReflected`(JSON = `{ "entity", "component" }`)の省略可能な引数に。変換器なしでは生のハンドル値を運ばない
- `ObjectRefResolver`(ZnEngine): id ⇔ ハンドルの対応表 + 後追い解決。`CloneWorld`(PIE)と `SpawnCookedEntities` に結線
- **cooked 形式 v4**: コンポーネント record に `componentLocalId:u64`(型名の直後)。cook host は JSON の id を素通しで cooked へ書く
  (`RawIdPassthrough`)。**v3 の cooked は読めない = 再 cook が必要**(`zen cook … --runtime --closure`)
- SchemaDump: kind 名 `EntityRef` / `ComponentRef`、型制約は `componentType`
- テスト: `EngineTests/ObjectRefPropertyTest.cpp`(6 件)・`JsonTests/ReflectedObjectRefJsonTest.cpp`(3 件)

エディタ(C#):
- `ZnTypeRef.ObjectRef` / `ComponentTypeName`(値表現は文字列のまま = 既存の値モデル・Undo・保存・差分にそのまま乗る。
  `ResourceTypeId` と同じ流儀)。スキーマローダが `EntityRef` / `ComponentRef` を読む
- `SceneObjectRef`(identity の値型: インスタンス id の連鎖 + Entity id **または** Component id。文字列 `"7/3/2"` / `"7/3/#5"`)と
  `SceneObjectRefs`(値ツリーの中の参照を型に従って列挙・書き換え。配列・構造体の中まで)
- `PrefabMerger`: テンプレート由来の値にはテンプレートのスコープを、上書き / 追加の値にはそれを保存しているドキュメントの
  スコープを前置する(`ScopeOf` / `LiftRefs` / `FieldPath.TryApply` の `transform`)
- `PrefabJsonWriter`: 全個体に cooked local id を先に振り、identity → `{ entity, component }` へ変換。木の中に居ない参照先は 0
- テスト: `ZenEditor.Tests/SceneObjectRefTests.cs`(11 件)

追加(同日・第 2 弾):
- **詳細パネルのピッカー**(`SceneObjectRefPropertyEditor`): 候補の検索と選択・None・Missing 表示(値は消さない)・型制約
  (継承を辿る)。どのドキュメントの値かは `PropertyHandle.Undo` から引く(`EntityDocument.FindForUndo`。レベル = アプリ共有の
  履歴 / Prefab エディタ = 窓ごとの履歴)。identity の計算は `SceneObjectIdentity` / `SceneObjectIndex`(Core)に一本化し、
  cook もこれを使う。派生マーカは `IDerivedIdentity`(`PrefabLink` が実装)
- **ライブ同期**: §5 のとおり(エディタ側の再送)。C++ は `ReadComponentValues` に引き当て(`ObjectRefLookup`)を通し、
  `SceneSyncWorldApplier` が id → ハンドルの表で引く
- **P2 を修正**: 削除の Undo で部分木ごとランタイムへ送り直す(以前はルートだけ = 子孫がランタイムに戻らなかった)
- テスト: `SceneObjectRefTests`(13)・`SceneSyncServiceTests` に 3 件・`SceneObjectRefEditorTests`(UI 4)・
  `ObjectRefPropertyTest` に 1 件(計 7)。C# 1070 PASS(既知の 10 件失敗は無関係)/ UI 184 PASS / Engine 149 PASS

追加(同日・第 3 弾):
- **P1 を実装**(番号を再利用しない)。`EntityAsset.EntityIdHighWater` / `ComponentIdHighWater`(採番上限。保存の直前に
  `EntityDocument` が書く。読み込みは「上限」と「現存する最大」の大きい方から再開 = 旧データ互換)/
  `PrefabExtensionData.InstanceIdHighWater`(インスタンスが 0 個でもブロブを書く。同一セッション内でも再利用しない)/
  `LevelPersistence.Hydrate` の移行採番も上限を尊重 / ブロブの中にだけ居る id(インスタンス側で追加した個体)を
  `EntityDocument.ReserveIds` で申告(以前は永続ツリーの走査で見えず、衝突し得た)
- **U4 を決定**: 派生個体のセッション id は**別の番号空間**(`EntityId.DerivedRangeStart` = bit 61。
  `AllocateDerivedEntityId` / `AllocateDerivedComponentId`)。保存される採番上限を、保存されない派生個体の採番が押し上げない
- **付け替え(第 1 段階)**: 共通処理 `SceneObjectRemap`(旧個体 → 新個体。対象は値の文字面ではなく identity の一致で決める。
  `RewriteDocument` = 編集ドキュメント全体を `SetComponentValuesChange` で書き換え = Undo 可・同期される・派生個体の値は
  保存時に上書きになる)
  - **Prefab 化を修正**(`PrefabConversion`。`EntityToPrefabDropHandler` はアセットの書き出しだけ): 集合の中 → テンプレートの
    スコープ / 集合の外へ → テンプレートでは外し、インスタンスの上書きとして戻す / 集合の外から → インスタンスの中の個体へ
    付け替え。削除・インスタンス化・付け替えは `Undo.BeginScope` で **1 つの Undo 単位**(以前は別々)
  - **複製を実装**(`EntityDuplication` + コマンド `Scene.Duplicate` = Ctrl+D): 複製側の値だけ付け替え、外への参照は
    そのまま、外から原本への参照は原本のまま。1 操作 = 1 Undo(複製側の選択も同じ Undo)。
  - **配置済み Prefab インスタンスの複製を実装**(2026-09-30。`IEntityDocumentExtension.Duplicate` →
    `PrefabLevelExtension.Duplicate`): 配置の記録を現状から取り直し(`CaptureInstance`)、新しい InstanceId で写して実体化する。
    上書きの記録も写す・インスタンス側で追加した個体の永続 id は振り直す・フォルダは原本と同じ。直置きの個体の下にある配置も、
    配置の中の個体の下に置いた別の配置も一緒に複製する(原本の並び順の位置へ)。参照の付け替えは原本 ↔ 複製の個体の対
    (派生個体はテンプレート上の宛先、追加した個体は id の振り直し表。**並び順では対にしない** = 伝播で原本のコンポーネントの
    並びが変わっていても取り違えない)を `SceneObjectRemap` に載せ、`EntityDuplication` が複製側の全個体へまとめて掛ける(一緒に複製した直置きの
    個体からインスタンスの中への参照も複製側どうしで繋がる)。インスタンスの**中の**個体だけを選んだ場合は見送り、数をログに出す。
    テスト = `SceneObjectRefTests.Duplicate_PrefabInstanceRoot_*` / `Duplicate_PlainParentCarriesItsPrefabInstance_*`。
  - **コピー&ペーストを実装**(2026-09-30。`EntityClipboard` + コマンド `Scene.Copy` / `Scene.Paste` = Ctrl+C / Ctrl+V):
    - コピー = 選択を**一時ドキュメント**(レベル。原本と同じ拡張のインスタンス)へ写し(`EntityDuplication.CopyInto` /
      `IEntityDocumentExtension.CopyInto`)、保存と同じ直列化をテキスト(`ZEN-ENTITIES/1` + 元のドキュメントの鍵 + base64)にする。
      コピーした時点の写しなので、その後に原本を編集 / 削除しても貼れる。
    - 貼り付け = テキストを一時ドキュメントへ読み戻し(配置は Hydrate で実体化)、貼り先へもう一度写す。id・InstanceId・
      追加個体の id は貼り先の採番。変更は `CreateEntity` の列 + 配置の登録で **1 操作 = 1 Undo**(選択の変更も同じ Undo)、
      SceneSync が各個体を Spawn する。
    - 集合外への参照: コピーの時点で目印(`EntityClipboard.OutsideMarker` = ulong.MaxValue を InstanceId として前置)を付ける。
      貼り付けで同じドキュメント(保存済みはアセット id、未保存はドキュメントのセッション鍵)なら外し、別なら空にする。目印が
      無いと、一時ドキュメントの個体の identity(小さい番号から振る)と外への参照が一致して、外への参照を中への参照と取り違える。
    - テスト = `SceneObjectRefTests.CopyPaste_*` / `Paste_RejectsForeignOrBrokenText`
    **未対応**: 複製の時点で宛先がテンプレートから消えている(保持だけされている)上書きの記録の中の参照値は付け替えない
    (型が引けないので値を読めない)。テンプレートに宛先が戻ると、複製側のその値は原本側の個体を指す
- テスト: `PrefabInstanceTests` に P1 の 3 件・`SceneObjectRefTests` に Prefab 化 1 件(3 方向 + 保存・再読み込み + Undo 1 回 = V6)と
  複製 2 件。C# 1076 PASS(既知の 10 件失敗は無関係)/ UI 184 PASS

追加(2026-09-21・第 4 弾 = C# スクリプト):
- **C# ではオブジェクトの参照で持つ。** C++ の `TComponentHandle<T>` / `EntityHandle` に当たるプロパティを、スクリプトでは
  `[ZnProperty] public PointLightComponent? Target;` / `public Entity Anchor;` と書く(配列 / `List` も可。基底型の制約 =
  `LightComponent?` には派生が入る)。相手が居ない / 型が合わない間は `null`。schema は `ComponentRef` + `componentType`
  (native の生成ラッパー = C++ の型名、スクリプト = 完全名)/ `EntityRef` = エディタではピッカーになる
- **wire `ObjectRef`(= 16)を新設**(16B = entityId + componentId。同期 / cooked 専用。保存形式は identity の文字列のまま)。
  スクリプトの値は C++ が型を知らずに運ぶ不透明な blob なので、AssetRef と同じ wire のままでは参照を見分けられない。
  native コンポーネントの同期(`ReadComponentValues`)もこの wire に揃えた
- **C++ が blob の中の id を実行時ハンドルへ書き換えてから managed へ渡す**(`ReadComponentValues` がアンカーの値を読むときに書き換える。長さは変わらない。
  ZTFS として読めない blob は何も書き換えずそのまま渡す = blob は不透明、の契約を保つ)。引き当ては `ObjectRefLookup`
  (cooked の spawn = `ObjectRefResolver` / エディタ同期 = `SceneSyncWorldApplier`)。managed は id を見ない
- **cooked の spawn はスクリプトの取り付けを全個体の生成後へ回した**(参照先が後ろに並んでいても引ける。Ready 通知より前なのは従来どおり)
- cook: スクリプトの blob にも identity → cooked local id を入れる(`PrefabJsonWriter`)
- **二世界 PIE**: editor world で取った blob の中のハンドルを、game world の複製のハンドルへ**バイト列で**付け替えてから
  取り付ける(`TaggedBinary.RemapObjectRefs`)。値で読み替えないのは、二つの World が別々の slot_map で、同じ raw 値が
  game world の別の個体を指し得るため。直した blob を記録するのでホットリロードでも正しい
- managed: `TaggedObjectRef` / `TaggedConvert.TryGetComponent<T>` / `TryGetEntity`。source generator と reflection フォールバックの
  両方に同じ意味論で入れた(schema 出力も)
- テスト: `ScriptingTests/ScriptObjectRefTest.cpp`(3 件: blob の書き換え / cooked の spawn を端から端まで(同じ cooked を 2 回) /
  二世界 PIE)+ SelfTest の `ObjectRefProbeScript`、`SceneObjectRefTests.Cook_ScriptComponent_CarriesCookedIdsInItsBlob`。
  Scripting 29 PASS。サンプル = `Samples/Sandbox/Scripts/LightBlinker.cs`(実機でスキーマ出力まで確認)

- **スクリプト → スクリプトの参照を取り付け順に依らなくした**(`ScriptHost.RebindReferrers`)。スクリプト型のフィールド
  (`public Door? Target;`)は、値を適用する時点で相手のインスタンスが取り付いていないと null になる(native のラッパーと
  `Entity` は相手の生成後ならいつでも引けるので無関係)。cooked の spawn・エディタのスナップショット・ホットリロード・
  二世界 PIE はどれもスクリプトを 1 個ずつ取り付けるので、**インスタンスを公開した直後**に、そのエンティティを指している
  他のスクリプトの**参照フィールドだけ**を blob から適用し直す(参照以外は触らない = 実行中に書き換えた値を戻さない)。
  対象の絞り込みは、blob を差し替えたときに作る「参照している Entity の集合」(参照を持たないスクリプトは null = 走査だけで終わる)。
  注意: 相手が後から取り付く場合、参照元の `OnAddedToWorld` の時点ではまだ null(最初の Update までには入る)。
  テスト = `ScriptObjectRefTest.CookedSpawn…`(相手のスクリプトが後ろに並ぶ。結び直しを外すと落ちることを確認済み)

- **C# の参照を使う前の確認 = `IsAlive()`**(`ZenManaged/ComponentExtensions.cs`)。参照には 2 つの「使えない」状態がある:
  `null` = 何も指していない(未設定 / 適用時に相手が居なかった)、非 null で `IsValid` が偽 = 指していた相手が消えた
  (ラッパーは安全に残り、get は既定値・set は無視)。`IsAlive()` は両方を 1 回で確かめる拡張メソッド
  (= `Target is { IsValid: true }`。レシーバが null でも呼べるよう拡張にしてある。`[NotNullWhen(true)]` つき)。
  **破棄済みを null に見せる仕組み(`==` のオーバーロード)は持たない** = `is null` / `?.` / `??` が `== null` と食い違う罠を作らない。
  相手が消えても参照を自動で null にしない(managed が気づけるのはスクリプトの detach とエンティティの破棄だけで、native
  コンポーネント単体の除去は気づけない = 「たいてい null になるが、ならない場合もある」状態を作らない。C++ の
  `TComponentHandle<T>` も値を残して `Resolve` が `nullptr` を返すだけ)。テスト = `ScriptObjectRefTest.CookedSpawn…` の後半

- **U4 の副作用の修正(2026-09-21・実機クラッシュ)**: アセットはキャッシュされるので、同じ `EntityAsset` に対して
  ドキュメントを作り直す(シーンを開き直す)と、木に前回の派生個体が残ったまま拡張が二重に実体化していた。U4 で派生 id を
  ドキュメントごとに同じ番号から振るようにした結果、同じ親の下に同じ `EntityId` の個体が 2 つでき、アウトライナー(ノードは
  id キー)が落ちた。`EntityDocument` の生成時に、前回の派生個体を最初に取り除く(`StripDerived`)。
  テスト = `PrefabInstanceTests.ReopeningTheSameAssetObject_DoesNotDuplicateDerivedEntities`

- **型の自己参照 / 相互参照で登録が止まる問題を修正**(レビュー指摘 6)。旧 `ZEN_BEGIN_REFLECT` は 1 つの関数内 static を
  構築ラムダで初期化していたため、構築の途中で同じ `StaticTypeInfo()` が再入される(自分を指す `TComponentHandle<自分>` /
  互いを指し合う型 / 自分を要素に持つ動的配列)と、初期化中の static を待ち続けて止まった。
  **型情報を「器」と「中身」の 2 段階で作る**形へ変更: 器(名前・サイズ・アライン。アドレス = 型の identity)を先に置き、
  中身は初回呼び出しが 1 回だけ構築して器へ代入する。再入は構築を始めずに器を返す = 「型情報を参照する」ことは
  「完成させる」ことを待たない。参照側(`structType`。ComponentRef の型制約もこれ)はポインタを控えるだけでよい。
  制約: 静的初期化の間に他の型の**中身**を読まない(控えてよいのはポインタ・名前・サイズ)。構築開始フラグは素の static
  (TypeRegistrar が静的初期化中 = 単一スレッドで構築を済ませる前提)。enum / 外部型は葉なので従来のまま。
  テスト = `ReflectionRecursiveTypeTest`(自分を要素に持つ値型・互いを含む値型・再帰値の SaveTagged/LoadTagged 往復)、
  `ObjectRefPropertyTest.SelfAndMutualTypeReferencesRegisterAndResolve`(自己参照・相互参照の登録 + 複製での循環の引き直し)

- **C# の値適用: 「結果が null」と「変換できない」を分けた**(レビュー指摘 7)。reflection フォールバック
  (`ReflectionScriptSupport`)の変換は `object?` を返し null = 失敗としていたため、参照が「相手なし」で届いても
  代入されず**前の参照が残った**(生成コード版は `TryGetComponent<T>` の戻り値で代入を決めるので null が入る = 2 実装の食い違い)。
  `TryConvert(value, type, out result)` に変更: 戻り値 = 値の形がメンバ型と合ったか、result = 変換結果(参照は null も正しい結果)。
  代入するのは戻り値が真のときだけ。配列要素・ユーザー struct のフィールドも同じ規則。
  テスト = `ScriptObjectRefTest.CookedSpawnGivesScriptsObjectReferences` の照合値(`ObjectRefProbeScript.ApplyParityScore`:
  参照なし→null / 型不一致→null / 生きた相手→入る / 参照でない値→触らない、を 2 実装それぞれで確認。修正前は 207・修正後 255)

- **スクリプト参照の結び直しを「参照スロットだけの引き直し」にした**(レビュー指摘 5)。従来の `RebindReferrers` は、相手を指す
  トップレベルのフィールドを blob から**適用し直して**いた = 構造体は隣の値ごと・配列は丸ごと blob の値へ戻り、実行中に付け替えた
  参照も上書きされた。`ComponentDescriptor.Rebind(instance, bag, target)` を追加(生成コード `Rebind_N` / `RebindStruct_X`、
  reflection 版 `ReflectionScriptSupport.RebindBag`。旧い生成コードで null のときは reflection 版で代替)。引き直す条件は
  「blob の参照が target を指す」かつ「スロットが生きた相手を持っていない(null / 消えた相手)」かつ「相手が今は引ける」。
  構造体の中・配列/List の要素まで降りる。配列/List は要素数が blob と同じときだけ同じ位置を対象にする(実行中に組み替えた
  並びは対応が取れないので触らない)。最小単位 = `TaggedConvert.RebindComponent<T>`。
  テスト = `ScriptObjectRefTest.CookedSpawnGivesScriptsObjectReferences`(後から取り付く相手への参照が入る + 
  `ObjectRefProbeScript.RebindParityScore`: トップレベル / 構造体の中 / List の要素が入り、参照でない値・構造体の隣の値・
  別の相手を指す参照・生きた相手を持つスロット・要素数が変わった List は触らない、を 2 実装それぞれで確認 = 255)

- **コンポーネントのキーを「定義元のスコープ + id」にした**(レビュー指摘 3 + `NestedPrefabReferenceContract.md` §2)。
  旧: `Entityのパス#id` → テンプレート由来 / 外側の Prefab が足したもの / レベルが足したものが同じ番号だと同じキーになり、
  参照の解決(先勝ち)・上書きの宛先(辞書のキー)・cook の表(後勝ち)が取り違えた。
  - `SceneObjectRef`: コンポーネント = `"#5"` / `"7/#5"` / `"7/3/#5"`(`ForComponent` / `Key` / `ScopePath`)。`Owner()` / `WithComponent` は廃止
  - `TargetRef`: コンポーネント宛の `Path` = 定義元までの連鎖(`DefinedComponent` / `Under` / `RelativeTo`)。`Owner()` は廃止 =
    所有 Entity は木から引く(`PrefabMerger.Context.ComponentOwners` / `PrefabLevelExtension.OwnersOf`)
  - `IDerivedIdentity.IdentityComponentScope`(`PrefabLink` が実装)・`SceneObjectIdentity.ComponentKey` / `Of(component)`・
    `SceneObjectIndex` はコンポーネントをキーで引き、重複キーを `DuplicateKeys` に残す(黙って先勝ちにしない)
  - **記録のパスは「そのインスタンスの中身からの相対」に統一**し、実体化のとき中身の接頭辞を継ぎ足して解決する
    (`ApplyOverrides` の `prefix`)。従来は接頭辞なしで引いていたので、2 段以上のネストと**レベル cook**
    (`MaterializeLevel` は最外インスタンスも接頭辞に入れる)で上書き・削除・追加先が当たらなかった。
    宛先のスコープ(中身からの相対)と値のスコープ(保存しているドキュメント)は別のまま
  - **ネストの記録が足した個体は派生個体**として実体化する(`Expand` の `storingPrefix`。キー = 足した Prefab のスコープ + id、
    セッション id は再マージで引き継ぐ)。従来は派生マーカ無し・保存 id のままで置いていたので、外側のドキュメントの保存が
    「自分が足したもの」として拾い直し(二重化)、id も外側の id 空間と衝突し得た。実体化先のドキュメント自身の記録が
    足したものだけがローカル(派生にしない)
  - 保存形式: `PrefabExtensionData.FormatVersion`(0 = 旧 → 読み込みで 1 回だけ現行形へ。旧形式が宛先にできたのは
    テンプレート由来のコンポーネントだけ = 定義元は所有 Entity と同じ prefab と**形式から決まる**ので推測なし)。解決経路は現行形の 1 本
  - **宛先がテンプレートから消えた構造の記録を持ち越す**: 追加コンポーネント / 追加エンティティ / 削除の記録は、宛先が
    基準(テンプレート)に居ないとき直前の記録をそのまま保存する(値の上書きと同じ扱い)。従来は現状の木からだけ作り直して
    いたので、テンプレートで個体を消して戻すだけでインスタンス側の追加が失われ、親の消えた追加エンティティはルート直下へ
    化けて保存されていた。親 / 追加先が居ない追加は実体化しない(診断を出す)
  - テスト: `SceneObjectRefTests`(`ThreeDefiners_…` = 3 段・同じ番号 5 が 3 個・上書き / 参照 / cook が取り違えない、
    `TwoPlacements_…` = House 二配置の混線なし + 派生追加の id 引き継ぎ、`LevelCook_ResolvesTheSameKeys_…`)、
    `PrefabInstanceTests`(`StructuralRecords_WhoseTargetLeftTheTemplate_…` / `LegacyFormat_ComponentTargets_…`)。
    C# 全 1110 件通過
  - 未着手(契約案の残り): 引き継ぎ表(個体 / 配置スコープ)・Prefab 化でのネスト配置の移送・Apply / Unpack・複数文書の
    編集計画。いずれも対象の操作を実装するときに入れる(`SceneObjectIndex.Resolve` と `PrefabMerger` のキー登録が差し込み点)

- **同じ Entity に同型のコンポーネントを複数持てるようにした**(レビュー指摘 1・2・4。2026-09-21 決定)。旧前提「1 エンティティ 1 型」は
  エディタの追加規則・`UpsertNativeComponent`・C# ラッパー(Entity + 型 ID)・スクリプト記録((Entity, 型名) キー)に入っていた。
  **個体はコンポーネント id / `ComponentHandle`(serial)で識別する。型・並び順・最初の一致で個体を決めない。**
  - 型ごとの例外 = `ZNCLASS(DisallowMultiple)`(HeaderTool → `TypeInfo::DeclaresDisallowMultiple` / `FindDisallowMultipleRoot` →
    schema `disallowMultiple` → エディタ `ZnClass.DisallowMultiple`)。宣言した型とその派生は 1 Entity に 1 個まで。
    付けた型: Transform / RigidBody / CharacterController / Terrain / Animation / PlayerInput(所有するシステムが Entity から型で 1 個だけ引く型)。
    生成の入口(`CreateNativeComponent`)は 2 個目を作らず、同じ実型なら既存の 1 個へまとめて警告する。エディタは
    `EntityEdits.CanAddComponent`(追加の拒否 / 候補の非表示)
  - **追加メニューは opt-in**(2026-09-22): `ZNCLASS(AddComponentMenu = "カテゴリ/…/表示名")`(HeaderTool → `ZEN_REFLECT_ADD_COMPONENT_MENU`
    → `TypeInfo::GetAddComponentMenu` → schema `addComponentMenu` → エディタ `ZnClass.AddComponentMenu` / `IsAddable`)、C# は
    `[Component, AddComponentMenu("Scripts/…")]`(SchemaExport / SourceGen が同じキーを出す。New C# Script のテンプレートも付ける)。
    付いていない型(基底 `LightComponent` / `ColliderComponent` / `MeshComponent` / `PostProcessEffectComponent`、内部用)はメニューに
    出ない。abstract は `constructible=false` で別途除外。空文字の opt-out は無い(HeaderTool が空・先頭末尾 `/`・`//`・重複をエラー)。
    `EntityFactory.ComponentTypeNames()` = 付いた型だけ・メニューパス順(1 つも無いモックスキーマでは全 EntityComponent 派生へフォールバック)、
    `ComponentMenuPath()`。表示はコンテンツブラウザの右クリックと同じ**階層メニュー**: `IMenuService.RegisterDynamicMenuTree(rootId, 葉列挙)`
    (`MenuTreeItem.Path` の各段をサブメニューに展開。下位階層の ID は `rootId/フォルダ`、純関数 `MenuTree.Entries`)。
    MainMenu ▸ Entity ▸ Create with Component(`MenuIds.EntityCreateWithComponentMenu`)と、詳細パネルの「+ コンポーネントを追加」
    (`MenuIds.DetailPanelAddComponentMenu`。文脈 Source = `DetailPanelViewModel`、候補 = `AddComponentCandidates()`)の両方を
    `EntityContribution` が登録し、View は `EditorUI.Menus.Build` → `AvaloniaMenuFactory.BuildItemsWithSearch` → `MenuFlyout`。
    項目数が閾値超なら検索欄が自動で付く(既存のメニュー検索)。
    Unity `[AddComponentMenu]` と同じ形。UE の `Abstract` + `meta=(BlueprintSpawnableComponent)` の二本立てはやめて属性 1 つに寄せた。
  - 作る / 外す(2026-10-27 に EntityCreationAndValues.md へ整理): `Entity::CreateComponent(ComponentClass)`(常に新しい個体。
    スクリプト型はアンカー)/ `Entity::DestroyComponentImmediate(handle)`。個体 id を持たない旧送信側の型での upsert は
    `SceneSyncWorldApplier` の中だけ
  - **エディタ同期は id キー**(指摘 2): Attach は「既知の componentId(その Entity に付いたまま・同じ型)= その個体の更新 / 初めての id =
    新しい個体」。Detach メッセージに `componentId`(Field 3)を足し、その個体を外す(対応表に無い id は何もしない = 型で代わりを
    探して別の個体を消さない)。`componentId == 0` だけが旧来の型キー
  - cooked の spawn: record 1 個 = 個体 1 個。スクリプトの record も `componentLocalId` を対応表へ登録する(スクリプト個体への参照が
    serial で引ける)。複製(`CloneWorld`)は `ComponentHandleRemap`(個体の対応表 = 複製という操作が持つ対応)を返し、二世界 PIE は
    これでスクリプトの個体(アンカー)と値の中のコンポーネント参照を写す(`attachGameInstances` に component 対応を追加)
  - **スクリプト境界(interop v20)**: スクリプトの個体 = アンカー(`ScriptComponent`)の serial。sink の `OnScriptAttached/Detached` と
    managed の記録(`ScriptRecord.AnchorSerial`)は serial キー。native ラッパーも `Component.Serial` を持ち、フィールドの get/set・
    `IsValid`・同一性(`ComponentHandle(Entity, Serial)`)は個体単位。`GetComponent<T>()` = その型の最初の 1 個、
    `GetComponent<T>(serial)` = 個体、`EnumerateComponents()` = 全部(型は呼び手が絞る)、`RemoveComponent(component)` = 個体を外す。
    オブジェクト参照の解決(`TaggedConvert.Resolve`)は届いた serial の個体(無ければその型の最初の 1 個)。
    生成ラッパー(`NativeComponents.g.cs` / `ZenComponentGen`)は `Native.GetField(this, …)` の形
  - **生成の順序**(指摘 4): 「個体を全部作る → 対応表へ登録 → 値を入れて参照を引く → 完成を通知 → スクリプトのライフサイクル」。
    sink の `BeginAttachBatch` / `EndAttachBatch`(managed: バッチ中は個体を先に公開し、`OnAddedToWorld` / `OnBeginSimulation` は最外の End で
    まとめて。End は先に参照の引き直しを全部済ませる)。括っている経路 = cooked の spawn(アンカーを先に全部作ってから値を渡す)/
    エディタのスナップショット(BeginLoad〜EndLoad)/ 二世界 PIE の移送と復元 / ホットリロードの再生成。
    = 初期化コードに「参照先がまだ居ない途中の状態」を見せない(従来は 1 個ずつ取り付けて都度 `OnAddedToWorld` を呼んでいた)
  - テスト: `ObjectRefPropertyTest`(`SameTypeComponentsStaySeparateIndividuals` = spawn / 参照 / 複製が個体ごと、
    `DisallowMultipleTypesAreNotDuplicated`)、`EntityAssemblyTest.ScriptIndividualsAreAnchors_…`、`ScriptObjectRefTest`
    (partner に同じスクリプト型を 2 個: 個体として 2 個取れる / 参照は 2 個目 / ライフサイクル開始時点で参照が入っている = 7)、
    C# `EntityEditsTests`(旧 EntityComponentAdderTests)(同型 2 個可 / DisallowMultiple は派生も含めて拒否)。C++ Engine 156・Scripting 29・C# 1111 通過
  - エディタ同期の受信側の単体テスト = **`EditorRuntimeTests`**(新設。`SceneSyncWorldApplierTest` 7 件: id キーの作成 / 更新 / 削除・
    別 Entity 宛の同じ id・id を持たない旧送信側の互換・DisallowMultiple・参照が同型 2 個のうち指した方へ入る(送り直し後)・
    スクリプト個体とスナップショットのバッチ・Entity の対応表)。受信側は `RenderSceneBinder*`(nullptr 可)を取り、GPU もエディタも
    要らない。内部ヘッダのままで、公開メソッドだけ個別に export(テストプロジェクトが EditorRuntime/Private を include path に足す)
  - 残り:Camera / SkinnedMesh / PlacedInstances を DisallowMultiple にするかは未決。
    物理のコライダーを同じ Entity に複数付けたときの合成(複合形状)は未対応

**未実装(次の段)**:
(a) Unpack・Apply(Prefab インスタンスの複製・コピー&ペーストは実装済み)。付け替えは `SceneObjectRemap` に乗せる。
(b) ネストしたインスタンスの中で「インスタンス側に追加した個体」は identity を逆算できない(派生マーカが無い)ので、
参照先として選べない / cook で引けない。レベル直下のインスタンスへの追加は引ける。
(c) Prefab エディタの窓は `IEntityDocumentExtension` を載せていない(ネストが展開されない)ので、ネストの中は候補に出ない。
(d) ピッカーの UX(アウトライナーからのドラッグ&ドロップ・ビューポートでのスポイト・参照先へのジャンプ)。
(e) 第 2 段階(引き継ぎ表)。Prefab 内部の組み替えで配置先の参照 / 上書きが切れて実害が出たら(§3 方針 3・§10)。
(f) **エディタを起動しての操作確認**(ピッカー・Ctrl+D・Prefab 化・ライブ同期)。参照プロパティを持つ実コンポーネントが
まだ無いので、自動テストでしか確認していない。

0. **第 1 段階の契約を先に固定する**: 付け替えの保証範囲(方針 3)。U4 は P1 と一緒に決めた(実装済み)
1. `ComponentHandle` に `owner` を足す(等値・ハッシュは `serial` のまま)。`TComponentHandle<T>` を追加。`GetComponentHandle()` は
   呼ばれた時点の `owner` を詰めて返す
2. reflection に参照の kind を追加: `EntityHandle` / `ComponentHandle` / `TComponentHandle<T>`(`kResourceTypeId` と同じ
   ダックタイプ検出で `T` の型 id を運ぶ)。参照プロパティを列挙する API(複製・PIE・付け替えで共用)
3. `PrefabInstantiator`: 参照プロパティの 2 パス目(`localToNative` + コンポーネントの表でハンドルへ変換)
4. `SceneSyncWorldApplier`: 参照プロパティの変換(id → ハンドルの表。§5)。エディタ側は参照元の再送。`CloneWorld`: `ComponentHandle` の remap と参照プロパティへの適用
5. エディタ: identity 型(インスタンスの段の列 + 末端 id。Core / Reflection に置く)・`PrefabMerger` での連鎖の合成と引き継ぎの評価・上書き diff・型で絞ったピッカー・Missing 表示
6. cook: identity → cooked local id
7. 複製系の機能を実装するときは §4 の対応表方式で
8. 既存の Prefab 化(`EntityToPrefabDropHandler`)を §4 の identity 維持 + 単一 Undo 単位に直す

## 8. 必須の検証項目

| # | シナリオ | 期待 |
|---|---|---|
| V1 | A→B を設定 → B を削除 → **保存・再読み込み** → 新しい Entity C を作る | A の参照は **Missing のまま**(C を指さない)。P1 が無いと C が B の番号を再利用して誤解決する(**実装済み**: `PrefabInstanceTests.IdsAreNeverReused…` / `InstanceIdsAreNeverReused…`)|
| V2 | インスタンス 3 の中を指す参照 → インスタンス 3 を削除 → 新しいインスタンスを配置 | 新インスタンスを指さない(`InstanceId` の再利用禁止)(**実装済み**: `PrefabInstanceTests.IdsAreNeverReused…` / `InstanceIdsAreNeverReused…`)|
| V3 | テンプレートで参照先を削除 → 伝播 → テンプレートで **Undo** → 伝播 | 参照が**復活**する(identity は保存されず連鎖から決まるので同じ値に戻る) |
| V3b | テンプレートで参照先を削除 → **同名・同型の要素を新規作成** → 伝播 | 復活**しない**(別の identity。方針 6) |
| V4 | Missing の参照を持ったまま保存 → 再読み込み | 元の値が保たれる(空や別の値に化けない) |
| V5 | 子を持つ Entity を削除 → Undo(参照先は**子**) | エディタ・ランタイムの両方で復活(P2。**実装済み**: `SceneSyncServiceTests.UndoDelete_ResendsWholeSubtree…`) |
| V6 | 外から参照されている Entity を Prefab 化 → 保存・再読み込み → Undo | Prefab 化後はインスタンス内の個体・Undo 後は元の個体に解決される(第 1 段階 = 同じ Undo 単位で値を付け替え / 第 2 段階 = 値は書き換わらない)(**第 1 段階を実装済み**: `SceneObjectRefTests.Prefabize_KeepsReferences…`)|
| V6b | Prefab P を A・B の 2 体配置し、各々の中のドアを外から参照 → P の中でドアをネスト先 Prefab へ移動 → 伝播 | **第 1 段階**: 参照は Missing(値は保持。別物を指さない)。**第 2 段階**: A・B とも参照が保たれる。どちらも**配置先レベルは dirty にならない** |
| V6c | テンプレートに要素を追加 → 伝播 | 配置先レベルの保存内容が 1 バイトも変わらない |
| V7 | 同じ Prefab を 2 体配置 / 実行時に N 回 spawn | 各個体が自分の中を指す |
| V8 | 同じ型のコンポーネントを 2 つ持つ Entity の片方を参照 | 指定した方に解決される(`ComponentId` で指すため曖昧さが無い) |
| V9 | インスタンスの参照先 Prefab を差し替え | 新しい `InstanceId` になり、旧 Prefab の要素への参照は Missing(新 Prefab の同じ番号の要素を指さない) |
| V10 | レベルのアセットをファイルごと複製し、元と複製を同じ World に載せる | 衝突しない。各レベルの内部参照は自分の中を指す |
| V11 | 永続エンティティ 7 とインスタンス 7 が同じドキュメントにある状態で、それぞれを参照 | 取り違えない(段の種類を型で区別) |
| V12 | テンプレート内の参照を持つ Prefab を 2 体配置 / インスタンスの中の個体の参照をレベルの個体 12 へ向け直す(P にも要素 12 がある) | 前者は各個体が自分の中を指す(絶対形に化けない)。後者はレベルの 12 を指す(値のスコープ = 保存しているドキュメント) |
| V14 | L → Level Instance → Level Instance → Prefab → ネスト Prefab の要素を L から参照。各深さのドキュメントが保存した上書き参照も混在 | 全て正しい個体に解決。同じ元を 2 体置いても混線しない |
| V15 | ネストした Prefab を含むインスタンスを Unpack / ネストした Prefab を含む部分木を Prefab 化 → 保存・再読み込み | ネストの中を指していた参照が保たれる(接頭辞の引き継ぎ) |
| V16 | (第 2 段階)同じドキュメントで構造変更を重ねる / 外側と内側の両方に引き継ぎ表の行がある | 表は 1 個体 1 行のまま(上書き)。外側 → 内側の順に 1 回ずつ読み替えて解決 |
| V17 | §10 ケース A(引き継ぎ後の複製)| 複製側のスイッチは複製側のドアを指す。原本側・外からの参照は原本のまま |
| V18 | §10 ケース B(構造変更 3 回 + Undo 3 回 + 途中で保存・再読み込み)| 各時点で下流の参照が同じ個体に解決。表は常に 1 個体 1 行。下流レベルは dirty にならない |
| V19 | §10 ケース C(ライブ同期中にテンプレートで削除 → Undo)| エディタが参照元を送り直し、ランタイムで復活する(セッション id が変わっていても) |
| V13 | 自分自身の `AssetId` が付いた参照を含むレベルを保存 → ファイル複製 | 保存時に相対へ落ちており、複製側は自分の中を指す |

## 9. 他エンジンの対応と既知の問題(操作別)

**位置づけ: 参考資料。設計判断の根拠にはしない。** 一般に知られた挙動を記憶で書いたもので、操作・バージョンを
指定した検証をしていない(ソースコードも参照していない)。**(要確認)** は特に裏が取れていない細部。Zen の方針は
§1 の事実と §10 のケースで正当化する。

レビューで指摘された訂正(2026-09-20): (1) 「Unity は合成 ID を XOR で畳むから構造変更で壊れる」「開いていない
シーンの参照は守れない」という**因果関係は一次資料で裏付けていない**(公式の保存形式には元オブジェクトと Prefab
インスタンスの対応情報がある)。(2) 「Unity は Play 時にドメインを丸ごと再ロードするので考慮不要」は誤り(Domain Reload と
Scene Reload は別で、どちらも無効化できる)。(3) UE の削除時の挙動は参照の種類で違う(弱参照は無効化、ソフト参照は
パスを保持)。「参照を全部 null に書き換える」とは言えない。

### 9.1 識別の方式

| エンジン | シーン上の個体をどう識別するか | Prefab / インスタンスの中身 |
|---|---|---|
| Unity | ファイル内で一意な local file ID。グローバルには `GlobalObjectId` = シーン GUID + local file ID + Prefab インスタンス ID(エディタ専用)。実行時の `EntityId`(旧 InstanceID)はセッション限り | インスタンスの ID と元オブジェクトの ID から**決定的に合成**した ID。上書きの宛先は「元アセットの GUID + 元オブジェクトの ID」 |
| UE | パッケージ + Outer の中で一意なオブジェクト名(表示名の Actor Label とは別。階層はパスに入らない)。ソフト参照はパス文字列。`ActorGuid` は World Partition の依存解決用 | Blueprint のコンポーネントは変数名。Level Instance の中身はインスタンス由来の ID を合成した名前 / GUID |
| Godot | ID を持たない。`NodePath`(名前の階層パス)とシーン内一意名(`%Name`) | 同じ(シーン = Prefab = レベルで区別が無い)。上書きの宛先もノードパス |
| O3DE | 64bit の `EntityId`。Prefab の保存形式では**エイリアス**(コンテナ内で安定な名前)で指し、参照はエイリアスのパスに変換して保存 | インスタンス化のたびに `EntityId` を生成(エイリアスの絶対パスから決定的に作る **(要確認)**)。上書きはエイリアスパス宛の JSON パッチ |
| Flax / Stride | 個体ごとの GUID | インスタンスの各個体が自分の GUID + 元 Prefab 要素の ID を**シーンに保存** |
| Bevy | 永続 ID なし。シーン内は `#Name`(シーンスコープ)、スポーン時に `Entity` へ付け替え | 継承は静的に畳む。子孫へのパッチと `EntityPath` は今後の課題 |
| **Zen(本メモ)** | コンテナ `AssetId` + インスタンス id の連鎖 + コンテナ内 id(方針 7) | 保存しない。連鎖から決まる(方針 2)。上書きの宛先は別の型 `TargetRef`(方針 1) |

### 9.2 操作ごとの対応と問題

| 操作 | Unity | UE | Godot | O3DE | Zen(本メモ) |
|---|---|---|---|---|---|
| **個体 / インスタンスの複製** | 新しい ID。集合内の参照は複製側へ付け替え、外への参照はそのまま | 新しい一意名。内部参照は複製側へ付け替え | パスが相対なので内部参照はそのまま有効。兄弟名が衝突すると自動改名(`Node2`)され、**名前で指す外部のパスとずれる** | 新しいエイリアスと `EntityId`。内部参照はエイリアス経由で付け替え | 新しい id / `InstanceId`。集合内は付け替え、外はそのまま(§4)。インスタンス内部はローカルなので何もしなくてよい |
| **Prefab アセットの複製** | 新しいアセット GUID。中の ID は同じで内部参照は有効 | 新しいパッケージ名。内部はそのまま | 同左 | 同左 | 新しい `AssetId`。内部参照はコンテナ暗黙なのでそのまま(V10) |
| **削除 → Undo** | 同じオブジェクトが同じ ID で戻る。参照は復活 | トランザクションが同じ名前 / パスで復元。参照は復活 | 同じノードを付け直す。パスも同じ | DOM パッチの巻き戻し。エイリアスが同じなので復活 | 同じ `Entity` を付け直す = id 同じ。ランタイムへは部分木全体を再送(P2。**現状はルートだけ = 既存の不足**) |
| **Prefab 化(シーン上の個体 → Prefab)** | 個体を**そのまま残してアセットへ接続**するので、外からの参照は切れない。Prefab から外のシーンオブジェクトへの参照は保存できず、インスタンスの上書きになる | Blueprint 化は**別アクターへの置換**。エディタが参照の付け替えを試みるが、Level Blueprint などからの参照は切れやすい | ブランチをシーンとして保存。パスが同じなので外からのパスは生きる。外へのパスは切れる | 選択を Prefab に包む。外 → 中の参照はスコープを跨ぐので**失われやすい(要確認)** | **identity を維持**(引き継ぎをレベルに保存)。外からの参照は値を書き換えずに生きる。外への参照はレベル側の上書き(§4) |
| **Unpack** | 個体はそのまま普通のオブジェクトになる。参照は生きる | (Blueprint には相当操作が無い。Level Instance の Break は中身を外へ移す = 新しいアクター) | Make Local。パスが同じなので生きる | Detach。ネスト内外の参照が切れることがある **(要確認)** | 直置きになった個体が元の identity を引き継ぐ(U1) |
| **Prefab の中でネスト構造を変える** | 配置先の上書きが宛先を失うことがあり、「未使用の上書き」として残る。どの操作で何が保たれるかは**要確認**(操作・バージョン指定の検証が要る) | コンポーネント変数の改名 / 親クラスの差し替えで参照が切れる。リダイレクタ等で部分的に救済 | ノードの改名・移動でパスが変わる。編集中のシーン内はエディタが追従させるが、**他シーンの上書きやスクリプト内の文字列は追従しない** | エイリアスパスが変わるとパッチが当たらなくなる | 構造変更を行った Prefab に引き継ぎを保存し、各配置先が評価する。下流は書き換えない(方針 3・V6b) |
| **Prefab アセットの差し替え** | 以前は参照・上書きが失われた。近年のバージョンで名前 / 階層の一致による引き継ぎが入った | クラスの差し替えは別アクターへの置換 | シーンの差し替え。パスが偶然一致すれば生きる(**別物を黙って指し得る**) | — | 新しい `InstanceId`。内部への参照は Missing(V9)。黙って別物を指さない |
| **Level Instance(レベルを部品として配置)** | 相当機能なし(加算シーンロードのみ)。**シーンを跨ぐ参照は標準では保存できない** | 内側の参照はローカル。**外から中のアクターを直接指せない**(インスタンス経由のパスになる)。レベルを跨ぐハード参照は禁止でソフト参照のみ | シーンのインスタンス化と同じ。中を指すには Editable Children が要る | レベルも Prefab なのでネスト Prefab と同じ | 現状無い。Prefab と同じインスタンス機構に乗せ、連鎖の 1 段として扱う。内 → ホストの参照はホスト側の上書き(方針 7) |
| **Level Instance の複製** | — | 新しいインスタンス ID。中身の名前 / GUID はインスタンス ID から合成されるので衝突しない | パス相対なので問題なし | ネスト Prefab の複製と同じ | 新しいインスタンス id(先頭の段が変わるだけ)。内部はローカルなので何もしなくてよい |
| **レベルのファイル複製 → 両方をロード** | シーン GUID が別なので衝突しない | パッケージ名が別なので衝突しない | 問題なし | — | `AssetId` が別なので衝突しない(V10)。**個体ごとの GUID 方式だとここで衝突する**(Flax / Stride 系は複製時の振り直しが要る **(要確認)**) |
| **個体を別レベルへ移動** | 別ファイルの ID になり、参照は切れる | パスが変わり、参照は切れる(リダイレクトされない) | パスが変わる | — | identity が変わる(方針 7 の弱点。実装時に決める) |
| **実行時の多重 spawn / PIE** | 実行時は ID を使わずオブジェクト参照へ焼き込み済み | PIE はパスに接頭辞を付けて**全参照を書き換える** | パス相対 | spawn ごとに `EntityId` を生成し、参照を付け替え | spawn ごとの表でハンドルへ変換。PIE は `EntityHandleRemap` で書き換え(§2) |

### 9.3 Prefab の編集・他オブジェクトからの参照・削除

| 状況 | Unity | UE | Godot | O3DE | Zen(本メモ) |
|---|---|---|---|---|---|
| **Prefab に要素を追加** | 配置先シーンのファイルは変わらない(中身は合成 ID で決まる) | 全インスタンスに反映。レベルは変わらない | 同左 | 同左(インスタンス化時に生成) | レベルは dirty にならない(`ApplyDerivedChanges`・V6c)。個体ごとの GUID をシーンに保存する方式(Flax / Stride 系)は、**次にシーンを保存したとき内容が変わる** |
| **Prefab から要素を削除**(配置先から参照 / 上書きされている) | 参照は Missing、上書きは「未使用の上書き」として残り、手動で掃除する | コンポーネントを消すと、それを指していた参照は解決できなくなる | パスが解決できず実行時エラー。上書きは黙って捨てられることがある | パッチが当たらず警告 | 参照は Missing(値は保持)。上書きは孤児として残し、エディタで表示(既存の Prefab 設計) |
| **削除した要素を戻す** | Undo なら同じ ID で戻り復活。**同名で作り直すと別 ID = 復活しない** | Undo なら復活。**アクターは作り直しても繋がらない**(オブジェクト名は自動で一意化され、ユーザーが同じ名前を付けることはできない。表示名の Actor Label は識別に使われない)。例外は **Blueprint のコンポーネント**: 変数名で指すので、消して同じ変数名で作り直すと別物でも繋がる | 同名なら復活(別物でも繋がる) | エイリアスが同じなら復活 | Undo なら復活(V3)。同名の新規作成は別 identity = 復活しない(V3b・方針 6)。**別物を黙って指さない**側に倒す |
| **Prefab の要素を改名 / 並べ替え / 親の付け替え** | 影響なし(ID で指す) | Actor Label の変更は影響なし。**Blueprint のコンポーネント変数の改名は参照が切れ得る** | **パスが変わり、他シーンの参照 / 上書きが切れる** | エイリアスは変わらないので影響なし。階層の移動でパッチのパスが変わる場合あり **(要確認)** | 影響なし(id で指す。名前も階層も identity に入らない) |
| **シーンの個体 → インスタンスの中の個体を参照** | 可能(合成 ID で保存) | 可能だがパスがコンポーネント変数名に依存。Level Instance の中は直接指せない | Editable Children を有効にした上でパス | 可能(エイリアスパス) | 可能(連鎖で保存。方針 7) |
| **Prefab の中 → 外のシーンの個体を参照** | **Prefab アセットには保存できない。** インスタンス側の上書きとしてシーンに保存 | Blueprint の既定値には書けない。配置したインスタンスのプロパティとしてレベルに保存 | シーンの外へ出るパス(`../..`)は書けるが、置き場所が変わると切れる | スコープ外の参照は保存時に無効化 | テンプレートには保存できない(スコープの外を指せない)。レベル側の上書きとして保存(§3・§4) |
| **別シーン / 別レベルの個体を参照** | **標準では不可**(クロスシーン参照は保存されない。`GlobalObjectId` はエディタ専用) | ソフト参照のみ可(ハード参照は禁止)。相手が未ロードなら解決できず、ロード後に引き直す | 不可(同じツリーに居る間だけパスで届く) | — | 当面は対象外(パーシスタントレベルからの連鎖で全て届く)。cooked 単位を跨ぐ参照は遅延解決型を別に用意(§6) |
| **参照先の個体を削除** | 参照値は残り、インスペクタに Missing と表示。実行時は null 扱い。Undo で復活 | 参照の種類で違う: 弱参照は無効化され、ソフト参照はパスを保持したまま解決できなくなる。エディタは他から参照されているアクターの削除時に警告する(ハード参照の扱いは要確認) | パスは残り、解決に失敗して実行時エラー | `EntityId` は残り、無効な id として扱われる | 値は消さない。解決が `nullptr`(方針 4)。Undo で何もせず復活。**削除時に参照を書き換えないので、Undo 単位に参照元を含める必要が無い** |
| **削除後に別の個体を作る** | local file ID は実質再利用されないので誤解決しない | 誤解決しない。アクター名は自動採番で、グローバルに一意な名前の生成(時刻由来の番号 + ユーザー固有の接尾辞)も用意されているので、削除済みの名前が別のアクターに再び割り当たることは実質無い | 同名なら繋がる | — | id を再利用しない(P1)ので Missing のまま(V1・V2)。**現状のコードは再利用し得る = 先に直す** |
| **実行時の破棄** | 破棄済みオブジェクトは null と等価に振る舞う(偽 null) | 弱参照は無効化。生ポインタの `UPROPERTY` は GC 時に null 化 | `is_instance_valid` で確認 | id の引き直しが失敗する | 遅延破棄の同期点までは解決でき、以後 `nullptr`(`DeferredDestroy.md`)。世代付き `EntityHandle` で誤解決しない |

### 9.4 ここから採ったこと

- **個体の識別とインスタンス内の識別を「複合」で表す**のは Unity / UE と同じ。個体ごとの GUID は、ファイル複製と
  「Prefab の変更でシーンの保存内容が変わる」問題を持つので採らない。
- **名前や階層を識別に使わない**(Godot / Bevy の弱点 = 改名・移動で切れる、差し替えで別物を黙って指す)。UE が
  表示名と識別名を分け、階層をパスに入れないのと同じ判断。
- **Prefab 化で個体を置換しない**(UE の Blueprint 化の弱点を避け、Unity の「そのまま接続」に合わせる)。
- **ネスト構造の変更は、どのエンジンでも下流の参照 / 上書きが迷子になる共通の地雷。** Zen は「構造変更を行った
  ドキュメントに identity の引き継ぎを保存する」(方針 3)で対処する。ここは他エンジンに手本が無い部分なので、
  規則は方針 3(第 2 段階)と §10 のケースで定める。
- **削除で参照値を書き換えない**(Missing 方式。書き換える方式は参照元を Undo 単位へ巻き込む必要がある)。その代わり **id の再利用禁止(P1)が必須**になる。ユーザーが付けた名前で指す系(Godot のノードパス・
  UE の Blueprint コンポーネント変数名)は「同名で作り直すと別物に繋がる」。UE のアクターは**自動で一意化される内部名**で指すので
  これが起きない = Zen の「再利用しない id で指す」と同じ側。
- **多重 spawn は spawn ごとの表でハンドルへ変換し、PIE は既存の remap に乗せる**(§2 の変換点)。ランタイムに永続 id の索引は持たない(型 → コンポーネント一覧の索引は `WorldTypeIndex.md`)。

## 10. 具体ケース(id の動きまで)

記法: 参照値は保存しているドキュメントのスコープで書く。`12` = 直置きの個体、`[9], 2` = インスタンス 9 の要素 2。
表 = そのドキュメントの引き継ぎ表(誕生キー → 現在位置)。
**ケース A・B は第 2 段階(引き継ぎ表)の挙動、ケース C は第 1 段階から必要な契約。**
第 1 段階でのケース A: #1 でランプの値は `[9], 2` へ付け替えられ、#2 で保存される値も `[9], 2`。#3 の複製規則
(解決した個体で判定)は同じで、結果も同じ。第 1 段階でのケース B: #1 の時点で L の参照は Missing になり、以後も戻らない。

### ケース A: 引き継ぎ後の複製

| # | 操作 | レベル L の状態 |
|---|---|---|
| 0 | 初期 | ドア `12`、スイッチ `13`(参照 → `12`)、ランプ `20`(参照 → `12`) |
| 1 | `{12, 13}` を Prefab 化 → Prefab P'(ドア = 要素 2、スイッチ = 要素 3)、インスタンス 9 | スイッチの参照は集合内なのでテンプレートのスコープへ書き直され、P' に `2` として保存。**L の表: `12 → [9], 2` / `13 → [9], 3`**。ランプの値は `12` のまま(表を引いて `[9], 2` に解決) |
| 2 | インスタンス 9 のスイッチに、レベル側の上書きで 2 本目の参照を設定(ドアを選ぶ) | 保存される値は**誕生キー `12`**(現在位置 `[9], 2` ではない)。L の上書き: 宛先 `9/3`・値 `12` |
| 3 | インスタンス 9 を複製 → インスタンス 10 | 複製された個体 `[10], 2` / `[10], 3` は**新しい個体**(誕生キー = 現在位置。表の行は作らない)。上書きの値 `12` は**解決すると `[9], 2` = 複製集合の中**なので、対応する複製側 `[10], 2` の誕生キーへ書き換える → 上書き: 宛先 `10/3`・値 `[10], 2` |

結果: 複製側のスイッチは 1 本目(テンプレート由来の `2` → `[10], 2`)も 2 本目(`[10], 2`)も複製側のドアを指す。
ランプと原本のスイッチは原本のドアのまま。
**「値の先頭が 9 なら付け替える」規則だと #3 で `12` を見逃し、複製側のスイッチが原本のドアを指す**(レビュー指摘)。

### ケース B: 構造変更を繰り返した後の Undo

Prefab P の要素 5(ドア)。レベル L はインスタンス A・B を置き、外から `[A], 5`・`[B], 5` を参照している。

| # | P での操作 | P の構造 | P の表 | L の参照 `[A], 5` の解決 | L |
|---|---|---|---|---|---|
| 0 | 初期 | 要素 5 | (空) | A の中の 5 | — |
| 1 | 要素 5 を新しい Prefab Q に切り出し(P にインスタンス n、Q の要素 1) | `[n], 1` | `5 → [n], 1` | A の中で P の表を引く → `[n], 1` | 変更なし |
| 2 | P でインスタンス n を Unpack | 要素 **5**(誕生した id へ戻す。P1 により 5 は空いている) | (行を消す) | A の中の 5 | 変更なし |
| 3 | 要素 5 を別の Prefab R に切り出し(インスタンス m、R の要素 1) | `[m], 1` | `5 → [m], 1`(上書き。連鎖しない) | `[m], 1` | 変更なし |
| 4 | Undo | #2 の構造 | (行なし) | A の中の 5 | 変更なし |
| 5 | Undo | #1 の構造 | `5 → [n], 1` | `[n], 1` | 変更なし |
| 6 | Undo | #0 の構造 | (空) | A の中の 5 | 変更なし |

- どの時点で P を保存・再読み込みしても、表は「1 個体 1 行」の現在値だけなので状態が復元できる。
- #2 で誕生した id へ戻さず新しい id(8)を振る実装にした場合は、行が `5 → 8` になるだけで規則は同じ(上書き)。
  戻す方が表が小さく保てる。
- Q・R は他の Prefab からも使われ得る共有アセットなので、Q の要素 1 に「P の 5 だった」という情報は書かない
  (同一性は P の文脈でだけ成り立つ)。だから表は P に置く。

### ケース C: Missing からのランタイム復活(ライブ同期中)

| # | 操作 | エディタ | ランタイム |
|---|---|---|---|
| 0 | 初期。ランプ(L の `20`)が `[A], 5` を参照 | 値 = `"A/5"`。解決すると セッション id `100` | `_toNative`: `100 → h1`。ランプのプロパティ = `h1` |
| 1 | P で要素 5 を削除 → 伝播 | 値は `"A/5"` のまま(Missing 表示) | `Destroy(100)`。`h1` は失効 → ランプのプロパティは `nullptr` に解決 |
| 2 | P で Undo → 伝播 | 派生個体が再生成される(セッション id は `100` とは限らない。例 `200`)。**出現した個体を指す参照元(ランプ)を送り直す** | `Spawn(200)` → `_toNative`: `200 → h2`。続いて届くランプの Attach(値 = `200`)でプロパティが `h2` になる |

- 参照先が参照元より後に届く場合(スナップショット)も同じ仕組み(全個体の後に参照元を送り直す)。
- セッション id が変わっても繋がるのは、エディタの正本が identity(`"A/5"`)だから。ランタイムへ渡す id は毎回そこから引く。
- スタンドアロンでは cooked 単位の中で完結するのでこの問題は無い。単位を跨ぐ参照とストリーミングの再ロードは §6。

## 11. インスタンス機構の共通化(方向性。今は作らない)

「部品を置く」機能を種類ごとに別機構で足していくと、識別子・上書き・参照の規則が機構ごとに割れる。Zen は次の形に揃える。

- **ドキュメントの共通基盤は 1 つ**(Entity の木。レベルも Prefab も `EntityAsset` / `EntityDocument`)。レベルは
  「World のルートになれるドキュメント」+ レベル用の拡張ブロブ。インスタンスとして置かれたときの拡張ブロブの扱い
  (セル設定・環境など)は、ルートとして開いたときだけ有効を基本に、個別に決める。
- **インスタンス化と上書きの仕組みは 1 つ**(元ドキュメントの参照 + 疎な上書き)。元にレベルを指定できるようにしたものが
  Level Instance。連鎖の identity・`TargetRef`・参照・循環検出・伝播・ネストは共通。
- **実行時の扱いは保存・上書きの仕組みから分離し、独立した 2 つの設定にする**(排他的な種類分けにしない。
  パックした建物を独立ロードする、もあり得る):
  - ロードの扱い: 親と一緒に展開する / 独立した cooked 単位としてロードする(境界を跨ぐ参照は §3「ネスト」の表)
  - 最適化の扱い: 個体を残す / 条件を満たす静的部分をまとめる(中の個体を指す参照があれば cook エラーか、その個体だけ残す)
- **共通化できるのは保存・上書き・識別まで。** ロード管理と描画の最適化はそれぞれ独立した実装が要る
  (「設定を 1 つ足せば済む」規模ではない)。大きなレベルをインスタンスにしたときのエディタのマージコスト
  (`PrefabMerger` は全展開)も別途の課題。
