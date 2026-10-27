# コンポーネントの依存宣言(RequireComponent)の形 — 検討メモ

状態: **検討メモ(2026-10-25)。決定前。Codex 相談 1 巡を反映(§5)。** 関連: `ComponentBinding.md` D6(保証は追加直後だけ)、`EntityCreationAndValues.md`、
`CommandController.md`(#146)。

## 0. 問い

1. C# の依存宣言は、今のジェネリック属性 `[RequireComponent<T>]`(`ComponentModel.cs`。`AllowMultiple`)のままか、
   非ジェネリックの `[RequireComponent(Type, …)]`(Unity 形。Unity の公開 API は 1〜3 引数のオーバーロード)へ揃えるか。
2. 依存は**具体型**で宣言するか、**能力**(基底クラス / インターフェース / O3DE のサービス名)で宣言するか。
3. 不足の扱いは**自動追加**(今: C++ `Entity::AddComponent` → `ResolveRequiredComponents`、C# `ScriptHost` の attach 時)のままか、
   **付けさせない / 保存・cook で落とす**(O3DE 型)へ寄せるか。
4. 「無ければ実行時に探す」(Unity の `Awake` で `GetComponent` を拾う)を Zen でどう封じるか。

## 1. 今の Zen(Codex 相談で訂正済み)

| 層 | 宣言 | 検査 | 充足の判定 | 不足時 |
|---|---|---|---|---|
| C++ | `ZNCLASS(RequireComponent = TransformComponent)`(名前。`TypeInfo::GetRequiredComponents()` に型 id の列) | HeaderTool が型名と循環を静的に弾く | **is-a**(`Entity.cpp` `HasComponentOfType` = `IsChildOf`) | `Entity::AddComponent` が基底チェーンを辿って自動追加(`ResolveRequiredComponents`。孫依存も再帰)。**型が未ロードなら `continue`、`CreateComponent` の失敗(構築不能)は確認しない** = 保証は「解決でき生成に成功したとき」だけ |
| C#(native 型を要求) | `[RequireComponent<T>]`(ジェネリック属性。`where T : Component`。基底の宣言は source generator が集約) | source generator(ZENSG 系)と `where` 制約 | **is-a**(`Native.HasComponent` = 型 id の多相一致) | `ScriptHost.ResolveRequiredComponents` が `entity.AddComponent(typeName)`。生成の成否は確認しない |
| C#(managed 型を要求) | 同上 | 同上 | **完全一致**(`FindInstance` は `record.TypeName == typeName`)= `Derived` が居ても `Base` を足しに行く。C++ / エディタ(`EntityEdits.DerivesFrom`)と**食い違う** | アンカー追加。descriptor 不在なら要求元はそのまま `OnAddedToWorld` へ進む |
| エディタ | schema の `requires`(型名の配列) | `EntityFactory` は `FindClass` で解決できない要求を**無視** | is-a(`DerivesFrom`) | 追加時に補う |
| schema | C++(`SchemaDumpCommandlet`)も C#(`SchemaExport` / source generator)も **既に同じ形**(型名の `requires` 配列)。差は内容(C++ = 直接宣言ぶん、C# = 基底集約済み) | − | − | − |
| 保証 | 追加直後だけ(D6)。依存先を後から外す経路(`DestroyComponentImmediate`)は逆依存を見ない | − | − | 結線層は sibling が無ければ結線しない(null を踏まない) |

利用: C++ は Transform 依存が主(Camera / Collider / Biome / CharacterController …)。C# は自己テスト(`RequireComponentProbeScript`)と、
2026-10-25 に SpeedSter の `GimmickComponent`(`[RequireComponent<BoxColliderComponent>]`)。

## 2. 他エンジン

| | 宣言 | 不足の扱い |
|---|---|---|
| Unity | `[RequireComponent(typeof(A), typeof(B))]`(非ジェネリック。1〜3 引数) | エディタが自動追加。実行時 `AddComponent` も自動追加。慣習として `Awake` で `??= GetComponent` が蔓延(null を返す便利関数で失敗を無視できる) |
| O3DE | 提供する / 必要な / 両立しない**サービス**(名前)を各コンポーネントが宣言 | エディタが「必要なサービスを提供するコンポーネントが無い Entity には付けさせない」。起動順も依存で並ぶ。相手は EBus で話す = 具体型を持たない |
| Bevy | `#[require(Collider)]`(required components。insert で既定値が一緒に入る) | 構造で欠けない。システムは両方持つ Entity だけを回る(欠けは黙って対象外)。同型は 1 Entity に 1 つ |
| Verse(UEFN) | `@editable` の欄で明示配線。Scene Graph の `Entity.GetComponent[T]` は failable 式 | 「拾う」書き方が言語レベルで無い |

## 3. 案(Codex 相談後)

- **A. 宣言の形**: 非ジェネリック `[RequireComponent(params Type[] types)]` を正にし、ジェネリック版は消す。理由は 2 つに絞る:
  (1) **属性を直接読む実装が単純になる**(閉じた型ごとに属性型が分かれるジェネリック属性は、反射で open generic との一致を調べる特別扱い。
  `ReflectionScriptSupport` / `SchemaExport` / source generator の 3 か所が同じ正規化を持つ必要がある)、(2) **能力型(基底・インターフェース)を受理できる**
  (`where T : Component` はインターフェースを拒む)。「schema が 1 つになる」は理由にならない(既に同じ形)。「C# 11 未満の道具が読めない」は対象ツールを
  示せるまで理由に数えない。`where` の代わりは source generator の診断 = 「`Component` 派生、または登録済みの能力契約」を受理する規則。
- **B. 能力での宣言 + 既定生成型の分離**: 要求は能力(基底 / インターフェース / 具体型)で書く。充足は **全経路で is-a に統一**(managed の完全一致を直す)。
  自動生成は「登録済み・構築可能・自動生成を許可された型」だけで、能力を要求するときは**既定生成型を明示**する
  (例 `[RequireComponent(typeof(ColliderComponent), Default = typeof(BoxColliderComponent))]`)。既定生成型が能力を満たすことはビルド時に検証。
  ロード済みの型から暗黙に選ぶ・候補の列挙順で決めるはしない。
- **C. 検査の時点**: **cook で拒否**(Prefab のネスト・上書きを解決した最終構成 = `PrefabCooker.Materialize` → `CookMerged` の入口)。**通常保存は拒否しない**
  (未完成の状態を保持し、診断を残す)。実行開始(Play / `--level`)も cook と同じ検査。実行時の自動追加は編集の利便として残すが、検証の主役にしない。
  導入前に既存の全レベル・Prefab を監査する(実行時自動追加に頼っているデータは「誤検出」ではなく「移行違反」)。
  D6 の穴(実行時の削除)は保存 / cook では塞げない = 削除時の拒否・依存元の停止・再結線のどれかを別に決める。
- **D. 「拾う」の封じ方**: `RequireComponent` で欠けない構造にするのが本線。参照の欄(`[ZnProperty] T? Ref`)は**別 Entity と、同じ Entity の特定の 1 個**
  (同型複数のとき)を指すのに使う。「存在すればよい要求」(RequireComponent)と「特定個体への結線」(参照の欄)は別の契約。
  `Required` 印(空なら cook で落とす)は**検査時点の参照**しか保証しない(不在・型不一致・実行時削除は防げない)ので、組み合わせる:
  必須参照は開始前に生成コードで結線し不成立なら開始させない / 失効の規則を決める / 必須依存を任意検索(`GetComponent`)で取るコードを analyzer で診断。
  `GetComponent<T>()` が null を返す API は残す(無いことが正しい使い方もある)。
- **E. 同型複数と提供側の宣言**: 充足の多重度を区別する: **1 個以上**(RequireComponent の既定)/ **ちょうど 1 個**(`DisallowMultiple` 相当)/ **明示参照**(D)/
  **全提供者**(走査)。提供側が名乗る `Provides`(O3DE のサービス)は、型継承で表せない能力・言語をまたぐ能力が出た段階で足す(今は基底・インターフェースの
  実装 = 提供の宣言で足りる)。存在依存の循環と初期化順の循環は別物として扱う。

## 4. 次の一手(決めたら)

1. managed の充足判定を is-a に直す(`ScriptHost.FindInstance` の型名一致 → 派生を含む)。テスト = `Derived` が居る Entity に `[RequireComponent<Base>]` を付けて `Base` が増えない。
2. 非ジェネリック属性 + source generator の診断。ジェネリック版の利用(自己テスト・SpeedSter)を置き換えて消す。
3. 解決失敗(未登録・構築不能)で依存元を開始しない契約 + テスト。
4. cook の検査(最終構成)と既存資産の監査。
5. 既存の `ComponentFieldAccessTest.cpp:173` の `int transformCount` は `int32_t` に(規約。別件)。

## 5. レビューの記録

Codex 相談 1 巡目(2026-10-25。`Saved/CodexReview/component-requirements-design/01-*`。指摘 6 件、すべて採用): 「追加直後の保証」は解決でき生成に
成功したときだけ(型未ロードは `continue`、構築不能は未確認)/ managed の充足は完全一致で C++・エディタの is-a と食い違う / A の「`Component` 派生だけ」の
検査は B のインターフェース要求を拒む(→ 能力契約も受理)/ D の「別 Entity だけ」と E の「特定個体は参照の欄」が矛盾(→ 同一 Entity の明示参照も可)/
「schema が 1 つになる」は既にそうで非ジェネリック化の効果ではない(→ 理由を 2 つに絞る)/ 既存テストの `int`(別件)。
§4 の問いへの答え: A 賛成(規模だけでは必須ではない。生成コード・反射・SchemaExport の正規化を揃えることが本体)/ B は能力と既定生成型を分けて明示 /
C は cook で拒否・通常保存は診断のみ・全資産の監査が前提 / D の `Required` 印だけでは実行時探索は封じられない(開始前結線 + analyzer)/
E の `Provides` は型継承で表せない能力が出てから。多重度(1 個以上 / ちょうど 1 個 / 明示 / 全部)の区別が先。
