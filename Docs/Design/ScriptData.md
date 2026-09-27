# ScriptData / SubclassOf / FormerName

作成: 2026-09-24。状態: **設計確定・実装中**(§8)。関連: `GameFramework.md`(最初の利用者 = `ExperienceDefinition` と
`GameRules`)・`GameplayScriptingModel.md`(C# = ゲームプレイ層)・`Serialization` 系(ZTFS v2)。

C# で形を定義したデータをアセットとして持つ仕組みと、それを支える 2 つの部品(型への参照・型の旧名)。

---

## 0. 全体像

| 部品 | 何か | 置き場 |
|---|---|---|
| **`ScriptData`** | C# のクラスで形(`[ZnProperty]` フィールドと既定値)を決めるデータ。基底クラス | ZenManaged(エンジン標準)/ Game.dll(ゲーム) |
| **ScriptData アセット**(型 `Zen.ScriptData`) | 「どのクラスか(型名)」+「値(ZTFS v2)」+ 依存。1 クラスから複数のアセットを作れる | プロジェクトのコンテンツ(`.znasset`) |
| **`SubclassOf<T>`**(C#)/ `TSubclassOf<T>`(C++) | 型への参照。T の派生だけを指せる。保存値は型の正典名 | どちらも `[ZnProperty]` / `ZNPROPERTY` で保存できる |
| **`FormerName`** | 型の旧名。保存済みの型名を、改名後の型へ読み替える | C# `[FormerName("…")]` / C++ `ZNCLASS(FormerName = "…")` |

**クラスはエディタとランタイムで共有しない。** クラスを読み込むのはランタイム(CoreCLR)だけで、エディタは
ランタイムが書き出すスキーマ(`<Project>/Intermediate/Reflection/scripts.schema.json`)から形を知り、値を汎用の
データとして編集・保存する(スクリプトコンポーネントと同じ)。したがってエディタでは C# のコードは動かない
(検証はスキーマに載る宣言的な制約と cook 時の検査で行う)。

## 1. 前提: スキーマに本当の継承関係を出す

現状、スクリプト型のスキーマの `super` は常に `"EntityComponent"`(生成器と反射の両経路)で、C# の基底クラスは出ない。
「GameRules の派生か」「ScriptData の派生か」をエディタと cook で判定できないので、まずこれを直す。

- 各型の `super` を**実際の基底クラスの完全名**にする。基底が `Component` なら従来どおり `"EntityComponent"`。
- 途中の基底クラス(抽象・`[Component]` なし・`GameRules` など)も、`constructible: false` のレコードとして出す
  (フィールドを持つ基底はそのフィールドだけを載せ、派生は自分のフィールドだけを載せる=エディタの `GetAllFields` が
  `super` をたどって合成する)。
- エディタは `super` を持つレコードを `ZnClass` として読む(既存の分類規則のまま)。

## 2. SubclassOf<T>

```csharp
[ZnProperty] public SubclassOf<GameRules> Rules;   // 空 = 未指定
Type? type = Rules.Resolve();                      // 解決できなければ null(旧名も試す)
```

- **保存値**: 型の正典名の文字列(C# = 完全名 `Game.CoopRules` / C++ = `ZNCLASS` の型名 `CameraComponent`)。
  ZTFS 上は文字列フィールドなので、既存の値の読み書き(`StructValueTaggedCodec` / `TaggedBinary`)は変更不要。
- **スキーマ**: 新しいフィールド種別 `{ "kind": "TypeRef", "baseType": "<T の正典名>" }`。
- **エディタ**: `baseType` の派生で、作れる(`constructible`)型の一覧から選ぶ入力欄。候補は型レジストリ
  (C++ のスキーマ + スクリプト型のスキーマ)から引く。解決できない名前は警告表示(値は消さない)。
- **cook**: 解決できない / T の派生でない名前はエラー。
- **C++ `TSubclassOf<T>`**: 既存の `ZnCore/Reflection/SubclassOf.h`(`const TypeInfo*` を持つ)を `ZNPROPERTY` で
  保存できるようにする(保存値は型名。読み込み時に `TypeRegistry::FindByName`、旧名も試す)。HeaderTool に
  フィールド種別を足し、スキーマに同じ `TypeRef` を出す。
- C# の `SubclassOf<T>` で C++ の型を指すこともできる(候補一覧・保存値の規則は同じ)。解決は C# 側では
  ネイティブ型のラッパーの有無で行う。GameRules のように C# だけの基底では C# の型だけが候補になる。

## 3. FormerName(型の旧名)

```csharp
[FormerName("Game.OldRules")]            // 複数可
public sealed class CoopRules : GameRules { }
```
```cpp
ZNCLASS(FormerName = "OldCameraComponent")
class CameraComponent : public EntityComponent { … };
```

- 旧名は**型の宣言に書く**(改名と同じコミットに入る=書き忘れにくい)。
- 解決の順序: 正典名 → 旧名。旧名で見つかったら警告(「再保存すると新名に置き換わる」)。
- 効く場所:
  - ランタイム(C#): スクリプトの型の解決(`ResolveDescriptor` / `IsScriptTypeExport`)と `SubclassOf<T>.Resolve`・ScriptData の型解決。
  - ランタイム(C++): `TypeRegistry::FindByName` の旧名フォールバック。
  - エディタ: 型レジストリの名前引き(`FindClass`)に旧名の索引を持つ。保存は正典名で書くので、開いて保存すれば置き換わる。
  - スキーマ: レコードに `"formerNames": [...]`。
- 対象外(後回し): 参照している全アセットを一括で新名に書き換えるコマンド。

## 4. ScriptData

### 4-1. クラス

```csharp
public abstract class ScriptData { }                 // 基底(ZenManaged)

public class ExperienceDefinition : ScriptData       // エンジン標準(GameFramework.md §6)
{
    [ZnProperty] public SubclassOf<GameRules> Rules;
    [ZnProperty] public ResourceId<ResPrefab> DefaultBody;
}

[CreateMenu("Game/Arena Experience")]                // エディタの作成メニューに出す(任意)
public sealed class ArenaExperience : ExperienceDefinition
{
    [ZnProperty] public int ScoreLimit = 20;
}
```

- **登録は継承で決まる。** `ScriptData` の public・非抽象・非ネストの派生は全部登録される(登録用の属性は無い)。
  作れない基底は `abstract` にする。
- **作成メニューに出すかは `[CreateMenu("カテゴリ/表示名")]`**(`[AddComponentMenu]` と同じ opt-in。無印は出ない)。
- フィールドは `[ZnProperty]` のものだけ(スクリプトコンポーネントと同じ)。`Entity` / コンポーネント参照の
  フィールドはアセットに入らないので**生成器のエラー**にする。
- 派生クラスの名前は役割の語尾(`〜Definition` など)を付ける慣例。

### 4-2. アセット

| 層 | 実体 |
|---|---|
| エディタのモデル | `ScriptDataAsset`(`[AssetType("Zen.ScriptData")]`): `TypeName`(型の正典名)+ `Values`(ZTFS v2)|
| 作成 | コンテンツブラウザの新規作成 → 型を選ぶ(候補 = `ScriptData` の作れる派生。`[CreateMenu]` のある型はメニューに直接出る) |
| 編集 | アセットエディタのタブ。スキーマから詳細パネルを作り、値を編集する。型は作成後に変えない |
| cook | `ScriptDataProduct { typeName; values }` を書く。値の中のアセット参照は `AssetReferenceScanner` で集めて **Hard の依存**として Imports に入れる(ZTFS のバイト列は自動の依存収集に乗らないため)。型名の解決(旧名含む)と ScriptData の派生かを検査し、失敗はエラー |
| ランタイム(C++) | `ResScriptData`: 型名と値のバイト列を持つだけ(解釈しない)。`ResourceManager` に載るので、ロード状態・依存の読み込み・cook 結果の版照合は他のアセットと同じ |
| ランタイム(C#) | `ScriptDataRef<T>.Load()` / `LoadAsync()`: native から型名と値を受け取り、クラスを作って値を適用する(スクリプトコンポーネントの値の適用と同じ生成コード)。**アセットごとに 1 インスタンスを共有し、読み取り専用として扱う** |

- 参照するフィールドの型: `ScriptDataRef<T>`(`ResourceId` の一種。エディタでは ScriptData アセットのうち、型が T の
  派生のものだけを選べる)。
- ホットリロード: ゲーム側の型のインスタンスは破棄し、次の `Load` で作り直す。

## 5. 採らないもの

- エディタでゲームのアセンブリを読み込むこと(エディタでの C# コード実行・独自の入力 UI)。エディタの設計変更が大きい。
- ScriptData の実行時の書き換え(共有インスタンスは読み取り専用)。可変の状態は Participant などのランタイムの側に持つ。
- 旧名の一括書き換えコマンド(改名が実際に起きてから)。

## 6. 受け入れ条件

- 抽象の中間基底を挟んだスクリプト型で、エディタが「GameRules の派生」を判定できる。
- `SubclassOf<T>` の値がエディタ・cook・ランタイム(C# / C++)を往復し、T の派生でない名前は cook で落ちる。
- 型を改名して `FormerName` を付けると、既存のアセット・レベルの型名が読み替えられる(C# / C++)。
- ScriptData アセットを作って値を編集し、cook し、ランタイムの C# でインスタンスとして読める。値が参照する Prefab が
  依存として一緒に読み込まれる。

## 7. 既知の制約

- ランタイムが一度もゲームのアセンブリを読んでいないと、エディタはゲーム側の型を知らない(スクリプトコンポーネントと同じ)。
- 型名の文字列は ZTFS に入るので、旧名の読み替えは「開いて保存」するまで旧名のまま残る。

## 8. 実装の段階

1. スキーマの継承関係(§1) — **実装済み**(2026-09-24。`ScriptingTests/ScriptSchemaHierarchyTest`・`ZenEditor.Tests/ScriptSchemaInheritanceTests`)
2. `SubclassOf<T>` の C# 側(フィールド・`[SubclassRoot]` の候補階層・型の解決表・エディタの選択欄と検査)— **実装済み**
   (`ScriptSubclassOfTest`・`TypeReferenceSchemaTests`)
3. `FormerName` の C# 側(スクリプトの型の解決・型参照・エディタの名前引き・スキーマ)— **実装済み**(`ScriptSubclassOfTest`・`FormerNameSchemaTests`)
4. ScriptData(基底・生成器・アセット型・エディタ・cook・`ResScriptData`・C# の読み込み)— **実装済み**
   (`ScriptingTests/ScriptDataTest`・`ZenEditor.Tests/ScriptDataAssetTests`。エディタ = `ZenEditor.ScriptData` / `ZenEditor.ScriptDataEditor`、
   interop v27 = `scriptDataGetInfo` / `scriptDataCopy`)
5. C++ 側: `TSubclassOf<T>` の保存(新しいフィールド種別。タグ付きシリアライザ・ZTFS の読み込み・Prefab の cook・SchemaDump)と
   `ZNCLASS(FormerName)`(HeaderTool・TypeInfo・`TypeRegistry::FindByName`・SchemaDump)。GameRules / Experience は C# だけで
   完結するので、ゲームフレームワークの段階の後に行う

**実装で決めたこと**:
- 型参照の候補になる C# の階層は、根に `[SubclassRoot]` を 1 回だけ付ける(派生には付けない)。`Component` の階層は付けなくても候補。
- 根(super を持たない class record)は schema で `"isClass": true` を出し、派生が無くても class として読ませる。
- エディタの `TypeRegistry.Find` は、正典名で見つからなければ旧名を引く。型参照の値が旧名のときの状態は `RenamedType`(解決できるので cook は通す)。
- `ScriptData` 自体を `[SubclassRoot]` にした(型参照の候補階層の仕組みをそのまま使う。ScriptData の型の登録・schema・解決表・値の適用は
  候補階層の生成コードが担う)。
- ScriptData の値の中のアセット参照は、資産側に写し(`References`)を持つ(ソースの ImportMap・参照の追跡用)。cook は値そのものから
  依存を取り直して Hard の Imports にする(写しの取り忘れに影響されない)。
- ランタイムの ScriptData インスタンスのキャッシュは Play 開始のたびに捨てる(編集した値が次の Play から効く)。
- 作成メニュー: 当面は "New > Script Data" 1 項目から型を選ぶ(`[CreateMenu]` の型は候補の先頭にまとめて出す)。型ごとのメニュー項目は後で。

**未対応(既知)**: `ScriptDataRef<T>` のアセットピッカーはクラス(`scriptDataType`)で絞らない(ScriptData アセットなら全部出る)。
絞るには候補アセットの型名を読む必要がある(アセットのメタデータに型名を載せるのが筋)。ランタイムは型が合わなければ null を返す。
