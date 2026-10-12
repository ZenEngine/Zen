# コンテナ(配列・map)の保存と Prefab の上書き — 既知の課題

作成: 2026-10-08。状態: **既知の課題の記録(未着手)**。着手するときは本書を設計書へ育て、Codex の方針レビューを経てから実装する。
関連: `AssetSystemV2_SerializationReview.md`(2026-10-07 の追記)、`NestedPrefabReferenceContract.md`(§100-102 の配列の差分の約束)、
`SceneEditModel.md`(編集の入口)、memory の editor-prefab(上書きは編集時の記録)。

## 1. 現状(2026-10-08)

| 経路 | 配列 | map |
|---|---|---|
| C++ のリフレクション(`ZNPROPERTY`。コンポーネント・ZTFS・Undo・同期) | ○ `std::vector<T>` / `TArray<T>`。入れ子は static_assert で拒否 | ✕ `ReflectedKind` に無い。`std::unordered_map` 等は外部リフレクション扱いでリンクエラー(= 止まる) |
| ZTFS の書式(C# 書き / C++ 読み) | ○ `FieldWire::Array` | ✕ 専用の種類は無い(組の配列でなら表せる) |
| エディタの C# シリアライザ(`FieldTaggedSerializer`) | ○ `T[]` / `List<T>` | ✕ **2026-10-07 から例外で止まる**(下の §2) |
| cook 済み(ZPRB) | ○ `ProductSpan<T>`(1 段 tail) | ✕(持たない方針が妥当。§4.3) |
| Prefab の上書き | **2026-10-08 から**: 配列は**丸ごと 1 つの上書き**(`NestedPrefabReferenceContract.md` §100)。例外は `ZNPROPERTY(FixedSlots)` の配列(マテリアルのスロット)で、スロット番号ごとに上書きする(§2.2)。それまでの実装は「長さが同じなら位置で要素ごと」の混合だった | —(map が無い) |
| Undo | 値の変更は旧値 / 新値の丸ごとの複製(`SetComponentValuesChange`)。Prefab の派生個体は、再生の後に「今のテンプレート + 記録された上書き」で組み直す(§2.2) | — |

## 2. 直したもの(2026-10-07)

- **C# の `Dictionary` 等が黙って空で保存されていた**: `FieldTaggedSerializer` は `T[]` / `List<T>` 以外のコレクションを「入れ子の struct」として書き、
  `[ZnProperty]` を持たないので中身が空になっていた(読み戻すと空。例外も警告も無し)。`GetMembers` の時点で
  `InvalidOperationException` にした(配列・`List` の要素の型も辿る)。文書の最上位にコレクションを渡す経路(`Serialize(dict)`)も拒否。
  テスト: `ZenEditor.Tests/FieldTaggedUnsupportedCollectionTests.cs`。
- 回避策(今できること): map は「キーと値の組の `List<T>`」を `[ZnProperty]` にする(ZTFS の Array = C++ の読み手もそのまま読める)。

### 2.2 Prefab の上書きの不具合の修正(2026-10-08。Codex の相談 `container-override-unity-vs-ue` の指摘)

| 不具合 | 修正 |
|---|---|
| 長さが同じ配列を位置で要素ごとに上書き → テンプレートで要素を足すと別の要素に当たる | `FieldPath.Diff` は配列を丸ごと 1 つの上書きにする。`FixedSlots` の配列だけスロット番号ごと(疎に保存されるので範囲外は要素の既定値として読み書き)。旧形式の `_items[i]` は読み込んだ見た目のまま配列全体へ移す(`FieldPath.Canonicalize`)。今の値に当たらなかった旧記録(テンプレートが短い `_items[2]` 等)は移さず・吸収せず、値ごと持ち越す |
| 当たらなくなった上書き(宛先が解決できない)が保存で消える | 前回保存した記録を値ごと持ち越す |
| 伝播の後の Undo / Redo で、編集していないフィールドが古いテンプレート値へ戻り、上書きとして焼き付く | 変更通知に `SceneChangeBatch.FromHistory`(Undo / Redo / Rollback の再生)を足し、再生では上書きを推定しない。記録を戻した後に「今のテンプレート + 記録」で組み直す(`PrefabLevelExtension.Rebase`。派生の変更 = Undo に積まない・dirty にしない) |
| cook で、配置の順によって親子関係が変わる | `PrefabMerger.ExpandNestedInto` を 2 段(全部展開して登録 → 親へ差し込む)に。親の指定が循環していたら(A を B の中へ・B を A の中へ)ルートに残して合成エラー |
| 壊れたコンポーネントの値を黙って既定値で読み、cook へ進む | 合成エラー(`PrefabMergeResult.Errors`)にする = cook は失敗。エディタは読めた所までで開き、警告を 1 回出す |
| alias で読めた上書きが再保存でも旧名のまま | 読み込みの直後(合成の後・履歴ができる前)に記録のパスを現行名へ揃える(`FieldPath.Canonicalize`)。保存時だけ揃えると、その後の Undo の記録と食い違う |
| Int64 の上書きが保存・再適用で丸まる | `PropertyValueJson` の整数の取り込みを double 経由から整数へ |
| 値が同じ上書きの Revert が Undo・dirty・ライブ伝播に載らない | 値を書かなかった Revert は「Revert to Prefab」の 1 操作として履歴に積み(トランザクションの中でも)、未保存にする。Undo は外す前の上書きの値を再生の本体で書き戻し(間に伝播があっても上書きの値が戻る)、観測者への通知だけを再生後へ分ける(`EntityDocument.PublishDerivedChanges`) |
| 1 → 5 → 1 と戻したスクラブの記録が次の操作の Undo に混ざる | 履歴が Completed なしで閉じたら(空の記録として消えた)、途中で足した記録を取り消す(A → B → A = 編集なし) |
| `AssetSystemV2.md` が FieldId・未知フィールド保持と書いていて実装と逆 | 同文書に実装との差を追記 |

テスト: `ZenEditor.Tests/PrefabOverrideContainerFixTests.cs`(各不具合の筋書きを 1 件ずつ)。

## 3. 既知の課題

### 3.1 map を一級で持たない
- 書式・C++ のリフレクション・詳細パネルに map の種類が無い。組の配列で代用すると、重複キーの検出・キーでの引き当て・詳細パネルでのキー編集を
  使う側が毎回書くことになる。

### 3.2 Prefab の上書きでコンテナの要素を識別できない(本質的な課題)
- 方針(2026-10-08、Codex と相談): **UE5 の Overridable に近い「編集時の明示記録」+ 型が宣言する自然なキー + 存在 / 値 / 順序を分けた操作**。
  固定スロット(マテリアル)= 位置、キーを宣言したコレクション = キー、それ以外 = 丸ごと置換。隠れた要素 ID は採らない(FieldID 廃止の方針)。
  3-way 合成は自動では採らず、移行・修復の補助に留める。詳細は Codex の回答(`Saved/CodexReview/container-override-unity-vs-ue/02-*/review.md`)。
  **未実装**: キー付きコレクション・map・集合の操作(追加 / 削除 / 順序)。今は固定スロット以外の配列が丸ごと置換。
- 可変長配列は丸ごと 1 つの上書きなので、**インスタンスが一度でも配列を変えると、テンプレートの変更(要素の追加・値の変更)は一切届かない**。
- 要素単位で上書きしたい場合、要素を何で識別するかが決まっていない。候補ごとの性質:

  | 識別の仕方 | テンプレートでキーを改名 | テンプレートで追加・削除・並べ替え |
  |---|---|---|
  | 位置(何番目か) | 追従する(偶然) | **別の要素に当たる** |
  | キー | **追従しない**(旧キーへの上書きが当たらなくなる) | ずれない |
  | 見えない要素 ID(キーとは別) | 追従する | ずれない |

- 例: テンプレート `{ "Fire": 10, "Ice": 5 }`、インスタンスが `"Fire"` を 20 に上書き、テンプレートが `"Fire"` → `"Flame"` に改名。
  キーで識別すると上書きは行き場を失う。要素 ID で識別すると `{ "Flame": 20, "Ice": 5 }` に追従する。

### 3.3 合成で起きる衝突の扱いが決まっていない
- 当たらない上書き(テンプレートで要素が消えた・キーで識別していてキーが変わった)。
- 重複キー(テンプレートの改名とインスタンス側の追加が同じキーになる。例: インスタンスが独自に `"Flame"` を追加済みのところへ、
  テンプレートが `"Fire"` → `"Flame"` に改名)。
- 方針の候補: 黙ってどちらかを捨てない。詳細パネルとログに出し、人が解消する(Zen の fail-loud)。

### 3.4 詳細パネルの行の識別
- コンテナの行を位置で識別すると、途中の要素を消して足したときに別の行を書き換える種類の不具合が起きる(UE の UE-219729 がこの型と読める。§5.2)。
  map を入れるなら行はキー(または要素 ID)で識別する。

## 4. 方針の案(未決。着手時に設計書で決める)

### 4.1 上書きされうるコンテナ(コンポーネントのプロパティ)= 要素 ID 方式
- 各要素に見えない要素 ID(prefab 内で一意)を持たせ、キーは要素の値の 1 つにする。上書きは要素 ID に対して記録する(値の変更 / 追加 / 削除)。
- Zen の「同一性は名前や位置ではなく ID」(Prefab の `TargetRef`)と同じ考え方。採番もテンプレート側 = 定義元 ID、インスタンス側 = インスタンスの ID に揃える。
- 代価: 要素ごとに ID 1 つぶん保存量が増える / 合成時の衝突(§3.3)の検出が要る。

### 4.2 上書きされないコンテナ(アセット内部の表)= キーで並べた組の配列
- 要素 ID は不要。キーで並べて保存する(決定的・差分が安定)。読み込みで重複キーはエラー。

### 4.3 cook 済み(ZPRB)
- map を持たず、cook でキーで並べた配列にしてランタイムは二分探索で引く(ゼロコピーで直接読む今の設計に合う)。

### 4.4 Undo
- 値の複製(丸ごと)は今のままでよい。ただし、Undo で戻すのは「編集した層の記録」で、値は再生の後に今の下位層と組み直す
  (2026-10-08 に実装済み = §2.2)。詳細パネルの行の識別はキー(または要素 ID)にする。

## 5. 他エンジンの調査(2026-10-07。UE のソースは参照していない = 公開資料のみ)

### 5.1 Unity
- 長年 `Dictionary` を保存できなかった。公式の「遅れた理由」のまとめは無い。読み取れる理由: シリアライザは「フィールドの型でデータの並びが
  前もって決まる」C++ の高速な作りで、アセット・シーン・Prefab・Inspector・Instantiate が同じものを使う(2014 年の公式ブログ)/
  Inspector と Prefab の上書きが位置で要素を指す / 編集中に重複キー・null キーの状態がある / スタッフの回答は「単純で速い仕組みに複雑さを
  足す価値が無い。回避策(2 本のリスト + `ISerializationCallbackReceiver`)が簡単」。
- **Unity 6.6(2026)で `Dictionary` に対応**: 挿入順のキーと値の組の並びで保存 / 編集中は重複・null キーを許し、実行時は最初の 1 件だけ使って
  警告 1 回 / キーにコレクション型(`string` を除く)は不可 / 型は `Dictionary<TKey, TValue>` ちょうど / 複数オブジェクト編集は不可。
- **Prefab の上書きは位置で記録**(`m_Materials.Array.data[1]` 等)。元の配列を変えると上書きは「その位置の値」に当たり続ける。
  6.6 の `Dictionary` も位置で上書きし、マニュアル自体が「元で項目を足し引きしたら上書きを見直せ」と注意している。
- `[SerializeReference]` の参照されるオブジェクトには 2021 LTS から保存を跨いで変わらない ID(Stable ID)がある(並べ替えでファイルが
  大きく変わるのを避けるため)。Prefab の上書きがこの ID で要素を指すかは**未確認**。

### 5.2 UE(従来の方式)
- 上書きの記録を持たず、**保存時に基準(アーキタイプ)と比べて違う値だけを残す**。基準の値がインスタンスと同じに変わると上書きが消える
  (UE の課題管理の開発者メモで「UObject の仕組みに根差した問題」とされている)。
- TMap: 詳細パネルで重複キーは警告して保存させない(4.26 のドキュメント)が、構造体のキーをフィールド単位で書き換えると重複でき、保存・再読込で
  重複した項目が消える(UE-194505)/ DataTable の TMap で重複キーが黙って置き換わる(UE-55886)/ 配置したインスタンスで既定の要素を 1 つ
  変えると他の既定要素が消える等の報告が多い / 詳細パネルで途中の要素を消して足すと最後の要素のキーが上書きされる(UE-219729。要約のみ確認)。
  TMap の要素ごとの差分の持ち方は公開資料では**未確認**。

### 5.3 UE5 の Overridable serialization(実験・サポート外)
- 上書きを明示的な記録として持つ(`FOverriddenPropertySet`)。各節点に操作(`Modified` / `Replace` / `Add` / `Remove` / `SubObjectsShadowing` /
  `Externalized`)。節点の識別子はプロパティ・オブジェクト・**map のキー**(`FOverriddenPropertyNodeID::FromMapKey`)。オブジェクトの配列は
  「継いだもの・追加したもの・消した元」をオブジェクトの同一性で分ける(`FOverridableObjectArrayOverrides`)。
- 有効化は範囲ごとのモード(再入不可・スレッドローカル。`FOverridableSerializationLogic`)= 既定の保存経路への後付け。
  利用先は UEFN の Scene Graph の Prefab(これも実験。ドキュメント上の上書きの単位はコンポーネント)。
- **実験段階の理由は Epic が公開していない**。推測: ① 従来方式と意味が違う(同じ値に戻しても上書きのまま)ので既存資産の互換が重い
  ② 値を変える全経路が通知する必要があり、漏れると上書きが黙って消える ③ map はキーで識別 = テンプレートでキーを改名すると追従しない(推測)
  ④ Instanced サブオブジェクトの対応付け・ネストした読み込みとの相性。

### 5.4 Zen との比較
- Zen の Prefab は 2026-09-21 に「上書きは編集時の記録が真実」へ移行済み = UE5 の Overridable と同じ方向。既存資産の互換を背負わず、
  編集の入口も `EntityDocument.ApplyLocalChange` の 1 つ(= §5.3 の ② を構造で潰している)。
- 残る難所は UE / Unity と同じ「コンテナの要素の同一性」。§4.1 の要素 ID 方式は、両エンジンが解いていない部分(テンプレートでの改名への追従)を
  埋める案。

## 6. 着手するときに決めること
1. map を一級で持つか(書式の種類・`ReflectedKind`・詳細パネル・`FieldPath`)、組の配列の約束で済ませるか。
2. 上書きされうるコンテナの要素の識別(§4.1 の要素 ID 方式で良いか)と、配列(map でない可変長配列)にも要素 ID を持たせるか。
3. 合成で起きた衝突(当たらない上書き・重複キー)の見せ方と解消の操作。
4. 既存の「配列全体の置換」の上書きを、要素単位の上書きへ移すか(移すなら保存済みの上書きの扱い)。

## 出典
- [Serialization in Unity(Unity 公式ブログ, 2014)](https://unity.com/blog/engine-platform/serialization-in-unity)
- [Unity 6.6 マニュアル: Dictionary のシリアライズ](https://docs.unity3d.com/Manual/script-serialization-dictionaries.html)
- [Built-in Dictionary Serialization and Authoring in Unity 6.6 Alpha](https://discussions.unity.com/t/built-in-dictionary-serialization-and-authoring-in-unity-6-6-alpha/1722926)
- [JsonUtility can't serialize Dictionary](https://discussions.unity.com/t/jsonutility-cant-serialize-dictionary/833773)
- [Unity: PrefabUtility.ApplyPropertyOverride](https://docs.unity3d.com/ScriptReference/PrefabUtility.ApplyPropertyOverride.html)
- [Unity Issue Tracker: adding an item to reorderable list produces unused override for prefab instance](https://issuetracker-mig.prd.it.unity3d.com/issues/adding-an-item-to-reorderable-list-produces-unused-override-for-prefab-instance)
- [Unity Issue Tracker: the prefab variant removes some of the prefab items from the list when changing the base prefab](https://issuetracker-mig.prd.it.unity3d.com/issues/the-prefab-variant-removes-some-of-the-prefab-items-from-the-list-when-changing-the-base-prefab)
- [SerializeReference improvements in Unity 2021 LTS](https://unity.com/blog/engine-platform/serializereference-improvements-in-unity-2021-lts)
- [UE 4.26: 詳細パネルの Map プロパティ](https://docs.unrealengine.com/4.26/BuildingWorlds/LevelEditor/Details/Properties/Map)
- [UE-194505](https://issues.unrealengine.com/issue/UE-194505) / [UE-55886](https://issues.unrealengine.com/issue/UE-55886) /
  [UE-219729](https://issues.unrealengine.com/issue/UE-219729) / [UE-88414](https://issues.unrealengine.com/issue/UE-88414) /
  [UE-35681](https://issues.unrealengine.com/issue/UE-35681)(課題管理は 403 で直接読めず、検索結果の要約で確認)
- [TMap Problem with default Values(UE フォーラム)](https://forums.unrealengine.com/t/tmap-problem-with-default-values/378916)
- [UE API: FOverriddenPropertySet](https://dev.epicgames.com/documentation/unreal-engine/API/Runtime/CoreUObject/FOverriddenPropertySet) /
  [EOverriddenPropertyOperation](https://dev.epicgames.com/documentation/unreal-engine/API/Runtime/CoreUObject/EOverriddenPropertyOperation) /
  [FOverriddenPropertyNodeID](https://dev.epicgames.com/documentation/unreal-engine/API/Runtime/CoreUObject/FOverriddenPropertyNodeID) /
  [FOverridableObjectArrayOverrides](https://dev.epicgames.com/documentation/unreal-engine/API/Runtime/CoreUObject/FOverridableObjectArrayOverrides) /
  [FOverridableSerializationLogic](https://dev.epicgames.com/documentation/unreal-engine/API/Runtime/CoreUObject/FOverridableSerializationLogic)
- [Prefabs and Prefab Instances in Unreal Editor for Fortnite](https://dev.epicgames.com/documentation/en-us/fortnite/prefabs-and-prefab-instances-in-unreal-editor-for-fortnite)
