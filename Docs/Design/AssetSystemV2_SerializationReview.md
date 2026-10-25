# シリアライズ層レビュー — ResXXX / XXXProduct の二重化と blob 寿命

作成: 2026-07-25。対象: `AssetSystemV2.md` §5(Product Package)の実装状況。
結論の一行: **問題は「Res と Product が両方あること」ではなく「product blob の寿命と型安全が規約化されていないこと」。**

---

## 1. 中心診断 — blob の所有権がフレームワークに無い

設計文書 §5 はロードを「blob を 1 回展開して view を開く」と定義している。実装はそうなっていない。

- `Engine/Sources/Engine/Private/Assets/ResourceManager.cpp:84` — ロード側がローカルの
  `std::vector<std::byte> payload` を持ち、`Serialize` へは**借用スパン**として渡して直後に破棄する。
- 結果、view を保ちたい型は自分でコピーするしかない。
  `Engine/Sources/MeshCook/Private/RenderMesh.cpp:386` のコメントがそのまま述べている:
  「payload は呼び出し側の一時なので所有コピーする」。

これは明確な設計・実装不一致であり、本レビューで唯一「仕様が実装に負けている」箇所。
Res/Product の二重化はここから派生した症状であって、原因ではない。

派生している具体例:

| 型 | payload の扱い | コスト |
|---|---|---|
| `ResStaticMesh` / `ResSkinnedMesh` | `LoadedRenderMesh::payloadBlob` へ所有コピー → view | payload 全体の複製 1 回 |
| `ResPrefab` / `ResUiLayout` | `ProductSpan<uint8_t>` を `_cooked` へ丸コピー | 実質 payload 全体の複製 |
| `ResMaterial` | 全フィールドを個別メンバへ copy-out | 複製 + 手ミラー型(§3) |
| `ResTexture` / `ResTextureCube` | スカラのみ copy-out(ピクセルは bulk) | 実害小 |

---

## 2. 比較 — 三態は C# 境界「だけ」の産物ではない(初版の修正)

初版では「三態は C# cooker の必然」と書いたが、これは狭すぎる。正しくはこう:

- **役割の分離(authoring / cooked data / live instance)は言語に関係なく有益**であり、先行事例にもある。
  UE は `UStaticMesh::SourceModels`(エディタ専用)と `FStaticMeshRenderData`(cooked)を分けており、
  O3DE は source asset → Builder → **Product Asset**(`ModelAsset`)→ **instance**(`RPI::Model`)を明示的に分ける。
- **C# 境界が追加で要求するのは「独立した wire 宣言」だけ**。UE(memory image/`LAYOUT_FIELD`)や
  O3DE(SerializeContext reflection)は cooker と runtime が同じ C++ 型を共有できるので、
  レイアウトの真実を runtime 型に載せられる。Zen は cooker が C# なので、
  両言語が合意する中立宣言(= `ZNSTRUCT(Product)` の POD)を別に立てる必要がある。

対応関係:

| | authoring | cooked レイアウトの真実 | cooked データ(runtime) | live instance |
|---|---|---|---|---|
| UE | `FMeshDescription` / `SourceModels` | 同じ C++ 型(`Serialize` / memory image) | `UStaticMesh` | `FStaticMeshSceneProxy` |
| O3DE | source asset + Builder 入力 | 同じ C++ 型(reflection) | `ModelAsset` | `RPI::Model` |
| Zen | `StaticMeshAsset`(C#) | `MeshProduct`(C++ POD 宣言) | `ResStaticMesh` | bridge の `RenderMeshSystem` |

**Zen の層数は UE/O3DE と同数で、違いは「レイアウトの真実をどこに置くか」だけ**。設計判断として妥当。

---

## 3. 手ミラー — 実在するが、素朴な view 公開では直らない

`ResMaterial.h:33-37` の `ResMaterial::TextureRef{offsetInBlock, guid}` は
`Products/MaterialProduct.h:18-27` の `MaterialProductTexture{offsetInBlock, texture}` の手写しで、
`ResMaterial.cpp:50-56` が 1 要素ずつ詰め替えている。同期義務が発生しており、
文書 §3「ミラーではなく cook で繋がる別物」に反する。

ただし**単純に wire の Span を公開すると `ResMaterial.cpp:52` の
`offsetInBlock + sizeof(uint32_t) <= paramBlock.size()` 検証が失われる**。
正しい形は「所有 blob を保持 → **ロード時に全要素を検証** → 検証済み領域を alias/view として公開」。
検証を捨てずにコピーだけ捨てる。

---

## 4. `Resource::Serialize` — 矛盾ではない。契約が無いのが問題(初版の修正)

初版は「フックの存在自体が規約と矛盾」と書いたが、これは行き過ぎ。
型固有の検証・bulk 束縛は**どこかに必要**で、フックは正当。実際の問題は 2 つだけ:

1. 名前が実態と合わない(`Serialize` は双方向・reflection decode を連想させる)。
   `LoadProduct` / `InitializeFromProduct` が実態に近い。
2. **所有権と許される処理が規約化されていない** — だから `ResStaticMesh`(view)と
   `ResMaterial`(全 copy-out)が同じ規約下で正反対になる。

規約案(レビューで判定可能な形):

> `Res*::LoadProduct` がしてよいのは **① `ProductView<T>::Open` ② 全参照の検証
> ③ bulk チャンクの束縛 ④ 型固有の軽い正規化** のみ。
> **wire フィールドを Res のメンバへ 1 対 1 で写す実装を禁止**する(blob を保持して view する)。

---

## 5. Product 表現力 — 現状評価の訂正と、拡張の判断基準(初版の修正)

初版の「`ProductSpan` はフラット POD 要素のみ = struct span 不可」は**誤り**。
`ZenEditor.SchemaGen/ProductWriterEmitter.cs:47-57`(`EmitElementData`)が span 要素 struct の
データ型と `WriteTo` を生成しており、`ProductSpan<MaterialProductTexture>` が実動例。
未対応なのは**要素の中に span/string を持つ深いネスト**と**struct の直埋め**。

また `PrefabProduct` / `UiLayoutProduct` が二次 codec(タグ付きバイナリ)を span で包んでいることは、
それ自体が ProductBlob の設計失敗ではない。**異種コンポーネントのオブジェクトグラフは
実体化時にどのみち解釈が要る**ので、nested span を足しても二次 codec が消えるとは限らない。

方針: **表現力の拡張は「この型がこのアクセス様式を要求する」という具体要求と、
コピー量/ロード時間の実測が出てから**。先に仕様を広げない。

なお `MeshProduct` の `boundsMinX/Y/Z`(float バラ置き)は、struct 直埋め未対応の実害の一例として
記録しておく(優先度は低い)。

---

## 6. 見落としていた本丸 — `ProductBlobView` の安全性

`Asset/Public/ZnAsset/ProductBlob.h:168-228`。ここは寿命問題と同格で扱うべきだった。

1. **view が非型付き** — `Open<A>` の型が view に残らないため、`Root<B>()` を呼べる。
   `rootSize == sizeof(T)` しか見ていないので、同サイズの別型なら検証も素通りする。
2. **`Resolve` が不正 offset と正当な空 span を区別できない** — 範囲外は `{}` を返すだけで、
   呼び出し側にはデータ破損が「空配列」として見える(fail-loud にならない)。
3. **範囲チェックが緩い** — `begin + bytes > blob.size()` のみ。
   header/root 領域を指す offset(自己参照・重なり)が通る。
4. **アラインメント未検証** — `begin % alignof(T)` を見ずに `reinterpret_cast`。
   現在は「payload が `std::vector` 由来(new 既定 16B 整列)+ header 16B」で偶然成立しているだけで、
   §5 が想定する mmap 直読みへ進むと任意 offset で UB になる。
5. **C++ のオブジェクト寿命・ABI 前提が未明文** — `reinterpret_cast` した POD を
   「暗黙に生存しているオブジェクト」として扱う条件(implicit-lifetime / 表現の再解釈)を
   ヘッダに書いておく必要がある。

一方 **`totalSize == blob.size()` の完全一致要求は妥当な厳格検証**であり、緩めない
(初版はこれを「暗黙の前提」と書いたが、意図的な設計として正しい)。

---

## 7. 優先順位

1. **`ProductStorage` の所有権を `ResourceManager` から `Resource`/ロード済みレコードへ move できるようにする**
   — §1 の根治。これ無しに他の改善は形だけになる。
2. **`ProductView<T>` を型付きにし、alignment・範囲・全参照をロード時に検証する**
   — §6 の 1〜4。検証は「ロード時に 1 回」へ寄せ、以後のアクセスは無検査 view にできる。
3. **コピー量の大きい型(Mesh / Prefab / UI)から view 化する** — 1・2 が入った後の機械的作業。
4. **`Serialize` を改名し、「Open・検証・bulk 束縛だけ」という契約にする**(§4 の規約案)。
5. **Product の表現力拡張は具体的な型要求が出てから**(§5)。

補足(優先度低・独立): `Product` の語が ZPRB 汎用 struct-blob 機構(IPC メッセージも使う)と
アセットパイプラインの概念の両方を指しているため、機構側の呼称を分けると説明コストが下がる。
product 宣言の置き場所が writer-locality 規則で 3 箇所に分散しているのも同種の小問題。

---

## 8. 初版レビューからの訂正一覧

| 初版の主張 | 訂正 |
|---|---|
| 三態は C# cooker の必然 | 役割分離は言語非依存で有益。C# 境界が要求するのは独立 wire 宣言だけ |
| `Resource::Serialize` の存在自体が矛盾 | フックは必要。問題は名前と、所有権・許容処理の未規約化 |
| `ResMaterial` は wire の Span を直接公開すればよい | それでは `offsetInBlock` 検証を失う。所有 blob + ロード時全検証 + alias |
| `ProductSpan` は struct span 不可 | **誤り**。生成器は span 要素 struct に対応済み。未対応は深いネストと直埋め |
| Prefab/UI の二次 codec は設計失敗 | 強すぎる。実体化時の解釈は不可避で、計測と要求で判断すべき |
| `totalSize == blob.size()` は暗黙の前提 | 妥当な厳格検証。維持する |
| (未記載) | `ProductBlobView` の型付け・fail-loud・範囲/整列検証が本丸の 1 つ |

---

## 9. 修正案(段階実装)

各段は独立してビルド・テストが通る単位に切ってある。S1/S2 は同一 PR でよい(S2 の検証が S1 の
所有権を前提にするため)。S3 以降は型ごとに分割できる。

### S1 — `ProductStorage`: blob の所有権をロード側から Resource へ move する

**目的**: §1 の根治。「payload は呼び出し側の一時」という前提を消す。

```cpp
// ZnAsset/ProductBlob.h
/** product blob の所有バイト列。**アラインメントを型として保証する**(view の前提)。 */
inline constexpr size_t kProductAlignment{ 16 };

class ProductStorage final   // move-only
{
public:
    ProductStorage() = default;
    static ProductStorage Adopt(std::vector<std::byte>&& bytes); // 既存 vector から(new 既定整列)
    static ProductStorage Allocate(size_t size);                 // operator new(align_val_t{16})

    [[nodiscard]] Span<const std::byte> Bytes() const noexcept;
    [[nodiscard]] bool Empty() const noexcept;
    // move してもバッファのアドレスは動かない = 開いた view は無効化されない(契約として明記)
};
```

```cpp
// Resource.h
struct ResourceLoadContext final
{
    ProductStorage payload;          // 値。callee が std::move で奪う(借用ではない)
    const AssetFileHeader& header;
    const char8_t* path;
};

class Resource
{
    // 非 const 参照 = ctx.payload を move できる
    virtual bool LoadProduct(ResourceLoadContext& ctx) { (void)ctx; return false; }
protected:
    ProductStorage _product{};       // 保持した blob(view の裏付け)
};
```

- `ResourceManager.cpp:84` はローカル vector を `ProductStorage::Adopt` して ctx へ move するだけ。
- 各 `Res*` は `_product = std::move(ctx.payload);` の後に view を開く。
- 手続き生成(`FromPixels` / `FromParamBlock` / テストの `SetCookedEntities`)は空 storage のまま
  従来どおり動く(必要なら `ProductStorage::Allocate` + コピーで合成 blob を作る)。

影響範囲: `ResourceManager`(1 箇所)・`Res*` 9 型・テストの `Serialize` ダミー 4 箇所。

### S2 — `ProductView<T>`: 型付け + ロード時の全参照検証

**目的**: §6 の 1〜4。検証をロード時 1 回へ寄せ、以後のアクセスを無検査 view にする。

```cpp
template<class TRoot>
class ProductView final
{
public:
    static_assert(alignof(TRoot) <= kProductAlignment);

    /** version は ProductTraits<TRoot>::kVersion を内部で使う(引数で渡さない=取り違え不能)。 */
    [[nodiscard]] static std::optional<ProductView> Open(Span<const std::byte> blob);

    [[nodiscard]] const TRoot& Root() const noexcept;   // 型引数なし = Root<B> 誤用が起きない

    /** 妥当性を**区別して**返す: nullopt=破損 / 空 Span=正当な空。 */
    template<class T>
    [[nodiscard]] std::optional<Span<const T>> TryResolve(const ProductSpan<T>& span) const;
    [[nodiscard]] std::optional<std::u8string_view> TryResolve(const ProductStringRef& text) const;
};
```

`Open` / `TryResolve` が足す検証(現行に対する差分):

| 検証 | 現行 | 追加後 |
|---|---|---|
| magic / version / rootSize / `totalSize == size()` | あり | **維持**(妥当な厳格検証) |
| blob 先頭のアラインメント(`% kProductAlignment`) | なし | あり |
| 要素 offset のアラインメント(`% alignof(T)`) | なし | あり |
| offset が **tail 領域内**(`>= sizeof(header) + rootSize`) | なし | あり(header/root を指す参照を弾く) |
| 破損と空 span の区別 | 不能(両方 `{}`) | `optional` で区別 |
| `Open<A>` 後の `Root<B>` | 可能 | 型的に不能 |

`ProductBlobView` は削除し、呼び出し 8 箇所(`Res*` 5・`ZnMeshCook` 3・IPC dispatcher 1・テスト)を置換。
IPC 経路(`EditorMessageDispatcher`)の payload も `std::vector` 由来なので整列検証は通る
(前提が明文化されるだけ)。

寿命・ABI 前提はヘッダに明記する: 「blob は `kProductAlignment` 整列の生バイト列であり、
product 型は POD(implicit-lifetime)である」「view は非所有で、裏付けとなる `ProductStorage` /
借用 span より長生きしてはならない」。

### S3 — コピー量の大きい型から view 化

順に、各段で独立に測って進める(コピー量が減ることの確認までを 1 段とする)。

1. **Mesh** — `ReadMeshAsset(header, Span payload, path, out)` を
   `OpenMeshProduct(header, ProductStorage&&, path, LoadedRenderMesh&)` にし、
   `LoadedRenderMesh::payloadBlob` を `ProductStorage` に置換。`RenderMesh.cpp:388` の
   所有コピーが消える。`ReadMeshAssetFile`(cook/テスト用の path 直読み)は自分で
   `ProductStorage` を作るだけで検証経路は共有のまま。Skinned/Skeleton/AnimClip も同形。
2. **Prefab / UiLayout** — `_cooked`(payload 全体の複製)を廃し、`_product` 内の
   `ProductSpan<uint8_t>` を検証済み `Span` として保持。`PrefabInstantiator` /
   `UiLayoutHost` は `Span` を受け取るまま無改造。テストの `SetCookedEntities` は
   合成 blob を作る形に置換。
3. **Material** — §3 の形にする。`_product` を保持し、`LoadProduct` で
   `Span<const MaterialProductTexture>` を **1 回全走査して `offsetInBlock + 4 <= paramBlock.size()`
   を検証**(1 件でも不正なら fail-loud で false)。検証を通ったら
   `ResMaterial::TextureRef` を削除し `Span<const MaterialProductTexture>` を公開。
   消費側は `MaterialBindingCache.cpp:39,97` の 2 箇所のみ。
4. **Texture / TextureCube** — スカラ copy-out は実害が無いので**据え置き**
   (view 化の対象外。規約上も「軽い正規化」に収まる)。

### S4 — `Serialize` → `LoadProduct` 改名と契約の明文化

`Resource` の仮想 + 9 型 + テストダミー 4 箇所の機械的リネーム。同時に §4 の規約を
`Resource.h` のコメントとして固定する:

> `LoadProduct` がしてよいのは ① `ProductView<T>::Open` ② 全参照の検証 ③ bulk 束縛
> ④ 型固有の軽い正規化 のみ。**wire フィールドを Res のメンバへ 1 対 1 で写す実装を禁止**。

### S5 — 表現力拡張は保留

深いネスト(span を含む要素・struct 直埋め)は**具体的な型要求と実測**が出るまで着手しない。
`MeshProduct.boundsMinX/Y/Z` は既知の実害例として記録するに留める。

### 検証

- 既存: `MaterialProductBlobTest` / golden fixture(C#⇄C++)/ 決定性テスト(2 回 cook のバイト比較)。
- 追加: `ProductView` の**否定テスト**(非整列 blob / tail 外 offset / root 領域を指す offset /
  count 過大 / `Open` 後の版数不一致)が **nullopt を返し、空 span にならない**こと。
- 実機往復(import → 保存 → cook → ランタイム表示)を S3 の各段で 1 回。

---

## 10. 実装状況(2026-07-25)

**S1・S2・S4 完了。S3 は 1〜3 完了(4 は据え置きが結論)。S5 は着手しない。**

| 段 | 状態 | 実装 |
|---|---|---|
| S1 | 完了 | `ProductStorage`(16B 整列・move-only・`Allocate`/`Copy`)を `ZnAsset/ProductBlob.h` に追加。`ReadAssetPayload` に `ProductStorage` 版を追加し、`ResourceLoadContext::payload` を所有型へ。`Resource` が `_product` を持ち `AdoptProduct`/`ProductBytes` を提供 |
| S2 | 完了 | `ProductBlobView` を削除し型付き `ProductView<T>` へ全面置換(8 箇所)。`Open` は版数引数を取らない。`TryResolve`(optional)/`ResolveInto`(fail-loud 糖衣)/`ResolveOr`(取りこぼし可な IPC 用の明示 API) |
| S3-1 | 完了 | `LoadedRenderMesh`/`LoadedSkinnedRenderMesh::payloadBlob` を `ProductStorage` 化。`ReadMeshAsset`/`ReadSkinnedMeshAsset` は `ProductStorage&&` を受け取り **payload の所有コピーが消滅**(旧 `RenderMesh.cpp:388`) |
| S3-2 | 完了 | `ResPrefab`/`ResUiLayout` の `_cooked`(payload 全体の複製)を廃止し blob 内 view に。`SetCooked*` は合成 blob を所有 |
| S3-3 | 完了 | `ResMaterial::TextureRef` を削除し `Span<const MaterialProductTexture>` を公開。`offsetInBlock` は `LoadProduct` が**全件検証**(1 件でも不正ならロード失敗)。`SourceHash` も blob 内 view(`std::string_view`)。消費側は `MaterialBindingCache` の 2 箇所のみ変更 |
| S3-4 | 据え置き | `ResTexture`/`ResTextureCube` のスカラ copy-out は契約上の「軽い正規化」。view 化しない |
| S4 | 完了 | `Serialize` → `LoadProduct`(9 型 + テストダミー)。契約(①Open ②全参照検証 ③bulk 束縛 ④軽い正規化 / 1 対 1 写し禁止)を `Resource.h` に明記 |

検証結果: Debug x64 フルビルド通過。非 GPU 系全スイート PASS(Asset 9 / Core 316 / Engine 80 /
Physics 26 / Scripting 21 / UiCore 98 ほか)、GPU 系も PASS(RenderCore 31 / Renderer 71 / Rhi 36。
`RendererTests` は cooked シーンを実ロードするため、新しいロード経路の実地検証を兼ねる)。
追加した否定テスト 5 件(golden / 版数不一致 / **非整列** / **破損 span が nullopt** / **move 後も view 有効**)も PASS。

未着手(意図的): 深いネスト対応(S5)、Prefab/UI の二次 codec、`MeshProduct.boundsMinX/Y/Z`。

### 追記(2026-07-26): S5 の一部が具体要求で解禁

「表現力拡張は具体的な型要求が出てから」(§5)の初例: マテリアルの**パラメータ表**
(`MaterialProductParameter{ parameterId, name, offsetInBlock, componentCount }`。同一性 = parameterId・
name は副索引)が**要素内 `ProductStringRef`** を要求した。offset が blob 先頭基準である設計のおかげで
要素は固定幅のまま可変長名を運べる = フォーマット変更なしで writer(`ProductWriterEmitter` が
要素内文字列の tail 予約+書き込みを生成)と HeaderTool の許可だけで成立。**span を内包する要素**は
引き続き未対応(要求が出ていない)。

`ResMaterial` は name 参照も `LoadProduct` で全件検証し、`Name(const ProductStringRef&)` を
無検査 view として公開(契約どおり「検証はロード時 1 回」)。cook CacheStamp v11 = 全マテリアル再 cook。

### 追記(2026-07-31): struct 直埋め解禁(S5 の第 2 例)

`Vector3f` を組み込み wire 型に昇格(12B/align4。Guid/ProductStringRef と同列。HeaderTool
Primitives+Writer/Reader emitter 両対応)。`MeshProduct`/`SkinnedMeshProduct` の
`boundsMinX/Y/Z` 散らしを `Vector3f boundsMin/boundsMax` 直埋めに置換(旧 Field 6..9 は
tombstone。ProductVersion 変化=ツール stamp 変化で自動再 cook)。

**wire 公認 = Vector3f のレイアウト凍結を約束した**(オーナー判断)。SIMD 化・成分順変更・
アライン変更は不可。理由: C++ 読み書きは実型直読みだが C# writer は x@0/y@4/z@8 を決め打ち
するため、内部レイアウトが動くと**版数不変のまま**クロス言語で割れる。この前提は使用
モジュールの generated.cpp が sizeof/alignof/トリビアル性の static_assert で固定する
(割れたら公認の約束違反=設計からやり直し)。代替案だった wire 専用 POD(ProductFloat3)は
cook/load 境界の詰め替え 1 行と引き換えに却下。なお同モジュール product struct の値埋め
ネストは HeaderTool が元々再帰解決しており(`ProductLayout.Resolve`)、未対応だったのは
横断利用できる数学型の公認と C# emitter のみだった。

### 追記(2026-07-31): ZTFS ビット契約の C# 実装を一本化

`ZtfsWire.cs`(`ZtfsWire` enum + `ZtfsWireFormat`)を新設し、magic/version ヘッダ・
フィールドフレーミング(`WriteField`/`ReadFieldStrict`)・配列要素フレーミング
(`WriteArrayCount/Item`・`ReadArrayCount/Item`)・varint/zigzag を単一実装に集約。
`FieldTaggedSerializer`(reflection 入力)/`StructValueTaggedCodec`(C++ スキーマ駆動入力)/
`AssetReferenceScanner`(参照スキャン)は入力モデルだけを持ち、バイト列の形をこの層以外で
知らない。旧: 3 実装が手書きで同じフレーミングを重複(ビット契約の一致はゴールデンテスト頼み)。
スキャナは厳格読み(`ReadFieldStrict`)へ寄せたため、不正 UTF-8 フィールド名を含む壊れた
payload は従来同様「そこで打ち切り=参照なし扱い」(`InvalidDataException` を握る)。
残る別実装は C++ `FieldTaggedReader`(言語境界・読み専用)のみで、これは意図的
(C#↔C++ の一致は両言語ゴールデンテストが担保)。

### 追記(2026-10-02): ZTFS の読み書きを Span / IBufferWriter へ(バイト列は不変)

`ZtfsWireFormat` の入出力を `BinaryReader`/`BinaryWriter`+`MemoryStream` から
`ZtfsReader`(`ReadOnlySpan<byte>` を前へ進む ref struct)/ `ZtfsWriter`(`IBufferWriter<byte>`・ArrayPool)へ置換。
- 書き: 値ごとの一時 `MemoryStream`+`ToArray` を廃止。`BeginField`/`BeginArrayItem` が長さ 1 バイトを仮置きし、
  値を writer へ直接書いて `EndField`/`EndArrayItem` で確定(長さ ≥128 のときだけ値をずらす。varint は常に最短形 = 決定的)。
  書けない値は `CancelField`/`CancelArrayItem` で巻き戻す(StructValue の省略・配列の Null スロット)。
- 読み: 入力全体の `ToArray` と値ごとの `byte[]` を廃止。`ReadField`/`ReadArrayItem` は入力の区間(span)を返し、
  入れ子はその区間に新しい reader を張る。旧 `ReadFieldStrict` は `ReadField` に改名。
- 途中切れ・長すぎる varint も `InvalidDataException` に統一(旧: `EndOfStreamException`/`FormatException` が漏れていた)。
- 対象 = `FieldTaggedSerializer`/`StructValueTaggedCodec`/`AssetReferenceScanner`/`AssetReferenceRewriter`。
  バイト列は旧実装と同一(既存ゴールデン+`ZtfsWireTests` が `BinaryWriter` で組んだ期待値と突き合わせる)。
- 残り: reflection の値アクセス(`PropertyInfo.GetValue/SetValue` の boxing)とフィールド名の string 化は未着手。

### 追記(2026-07-31): 数学型を first-class ワイヤ型へ昇格

ZTFS v2 に追加タグ: `Float2=11`(Vector2)/ `Float3=12`(Vector3)/ `Float4=13`
(Vector4・Quaternion=x,y,z,w・LinearColor=r,g,b,a)/ `Color32=14`(u8 RGBA)/
`Guid=15`(RFC 4122 big-endian。旧 `Wire.Bytes` 特例から独立)。version は 2 のまま
(追加タグは旧リーダーがフィールドレベルで length skip する=additive)。

- 動機(§旧指摘 6): `IFieldWireAdapter` の `Wire.Bytes` は C++ から不透明で、数学型が
  増えるたび adapter ハードコードが再発する構造だった。first-class 化で adapter 不要・
  C++ が型として読める・scanner も型で除外できる
- `LinearColorWireAdapter` 削除(ZenEditor.Core → ZenEditor.Mathematics 参照を追加し
  serializer が直接符号化)。**旧形式の互換読みは維持**: 宣言型 Guid/LinearColor +
  `Wire.Bytes`(16B)は読める(再保存 = `zen resave-assets` で新タグへ移行)
- C++ `FieldTaggedReader`: 新タグの parse(サイズ固定・不一致は破損=nullopt)+
  `TryGetFloats/TryGetColor32/TryGetGuidBytes`。Array 要素の新タグも可
- golden fixture 追加(両言語同一バイト列): C# `FieldTaggedMathTypesTests` ⇄
  C++ `MathGoldenFixtureFromCSharpParses`
- **StructValueTaggedCodec(コンポーネント経路)は対象外**: そちらの数学型は C++
  reflection スキーマ由来の `Wire.Struct`(`_x/_y/_z` フィールド)で、ランタイム適用
  (`ApplyTaggedFields`)・prefab 差分・detail panel が全てその形に依存する。変更する
  動機(計測された問題)が無い

### 追記(2026-07-31): リネーム移行窓([ZnPropertyAlias] / [ZnClassAlias])

旧指摘 1(ZTFS にリネーム機構が無い)を解消。Unity の `FormerlySerializedAs` 方式:

- `[ZnPropertyAlias("旧名")]`(AllowMultiple)— **読み込みだけ**旧 wire 名を現行プロパティへ
  解決する。書き込みは常に現行名 = `zen resave-assets` で焼き直したら属性を外す運用。
  alias で解決したフィールドは未知フィールドバッグに入らない(孤児バイトを残さない)
- `[ZnClassAlias("旧SchemaName")]` — 多相判別子 "$type" の旧名を型解決する読み移行窓。
  クラス名だけ変えたい場合はこれではなく `[ZnClass("旧名")]` で wire 名を固定すればよい
- 衝突宣言は fail-loud: alias×現行プロパティ名 / 同一 alias の複数プロパティ共有 /
  schema alias×他型の schema name は初回使用時に `InvalidOperationException`
- UE の Core Redirects(中央 ini)方式は不採用 — 宣言のそばに履歴が置ける属性方式が
  「宣言だけで完結」の方針に整合し、規模的にも十分

なお C++ コンポーネント(ZNPROPERTY)のリネームは別問題として残る(level/prefab の
ComponentRecord は C++ フィールド名がキー。対策するなら reflection 側の alias metadata)。

### 追記(2026-07-31): 型変更の移行パターン(IPostDeserialize + LegacyReadOnly)

リネームでなく**型を変える**移行(Unity の ISerializationCallbackReceiver +レガシーフィールド
パターンの Zen 版):

- `IPostDeserialize.OnAfterDeserialize(DeserializeContext)` — record(root・ネスト Struct・
  配列要素)の読み直後にシリアライザが呼ぶフック。書き込み側では呼ばれない。
  `DeserializeContext`(readonly struct・値渡し)は最初から引数に置き、現在は
  `Version(systemId)`(CustomVersions の受け口。記録なし = 0 = 最古)のみ —
  CustomVersions 本稼働時にフック署名を変えずに封筒の版が流れ込む
- `[ZnProperty(LegacyReadOnly = true)]` — レガシー受けプロパティ。**読みには参加・書きには
  出ない**(依存面 AssetDependencyVisitor からも除外)。旧型のままデータを受け、フックで
  新プロパティへ変換 → 再保存で旧フィールドが消える → プロパティごと削除する運用。
  Unity と違い「変換済みレガシーが永久に書き出され続ける」汚れが無い
- 数値の拡幅(varint→任意整数幅・Fixed32⇄Fixed64)は従来どおり自動(UE の
  ConvertFromType の主要部相当)。それ以外の型不一致は fail-loud のまま
- 大規模構造変更用の CustomVersions 本稼働は引き続き保留(実需が出てから)

### 追記(2026-07-31): bulk の宣言的スロット化(IAssetWithSourceBulk 廃止)

単一 bulk 前提の手書き配線(`IAssetWithSourceBulk.SourceBulk/AttachSourceBulk`)を廃止し、
**[ZnProperty] 付き AssetBulkData プロパティ = 宣言的 bulk スロット**に統一(`AssetBulkMap`):

- 発見 = payload の [ZnProperty] オブジェクトグラフを再帰(ネスト可: Texture2D の
  `SourceData.Pixels`)。AssetBulkData 型は payload からは従来どおり自動除外
- 束縛 = 新設 **BulkNames セクション(tag 11)**: BulkIndex 行と同数・同順の宣言パス名
  ([count u32]+count×[len u16][UTF-8])。**行番号でなくパスで束縛** = スロットの追加/
  削除/リネーム([ZnPropertyAlias] が末端セグメントに有効)に耐える。複数 bulk 対応
- 旧形式(無名)互換: 宣言スロットが 1 個の型だけ行 0 を束縛(再保存で名前付きへ移行)。
  既存の全アセット型は 1 スロットなので全量が互換読みできる
- native は行番号直参照のまま(product の vertexChunk 等)。C++ リーダーは未知セクションを
  スキップする設計なので BulkNames は enum 追加のみ(読まない)
- 制約(意図的): コレクション要素・多相メンバ配下の bulk は非対応。中間セグメントの
  alias も非対応(必要になったら)

### 追記(2026-07-31): 堅牢性クラスタ(旧指摘 5/7/8/11/12 の解消)

1. **C++ FieldTaggedReader の strict 化**(#5)— 不正 UTF-8 フィールド名(overlong/
   サロゲート/範囲外も拒否)・同一 record 内の同名重複を破損として nullopt。
   C# ReadFieldStrict と判定が一致(同じバイト列で言語により判定が変わらない)
2. **死んだ寛容の除去**(#7)— Fixed32⇄Fixed64 の暗黙変換を廃止(writer が出さない
   組合せ=破損を精度落ちで隠すだけだった)。整数 wire も対象型を整数/enum に限定し、
   範囲外は OverflowException でなく InvalidDataException に統一(正当な整数拡幅は維持)
3. **CreateDefault の例外握りつぶし修正**(#8)— ctor 本体の例外は原因を保って
   InvalidOperationException(引数なし ctor 不在 = MissingMethodException だけは
   従来どおり null = 全フィールド書き込みへのフォールバック)
4. **ProductWriterEmitter の予約/書き込み突合**(#11)— 生成 writer が要素内文字列
   tail の予約(Utf8Size)と書き込み(WriteTo 前進量)の一致を実行時検証(ズレ=生成器
   バグを静かな blob 破損でなく例外に)
5. **ReplaceThumbnail の後始末**(#12)— Move 失敗時の .thumb.tmp 孤児化を finally で掃除

### 追記(2026-07-31): 静かな劣化の可視化(SerializationDiagnostics)

耐性挙動(未知フィールド保持・未知コンポーネント型 skip・壊れフィールドの既定値維持)は
正しい設計だが**無警告**だった — `SerializationDiagnostics`(Core の静的 sink・WarnOnce で
同一キー 1 回)を新設し、挙動は変えずに観測点だけ追加:

- `FieldTaggedSerializer`: 未知フィールドを保持したとき(削除残骸/alias 漏れの検出。
  ConditionalWeakTable 保持が clone/undo で消える問題=旧指摘 9 の観測点を兼ねる)
- `EntityAssetPersistence.Hydrate`: 未知コンポーネント型 skip(**このまま保存すると消える**旨を明記)
  / 壊れ fields の既定値維持
- 結線: App 起動時に ILogService(Output Log の Warning・category "Serialization")、
  CLI は Console.Error。未結線(テスト)は破棄。sink はグローバルなので、これを触る
  テストは xunit collection "SerializationDiagnostics" で直列化する

### 追記(2026-07-31): 未知フィールドは即捨てへ(保持機構の撤去=旧指摘 9 の解消)

未知フィールドの ConditionalWeakTable 保持+再出力を**撤去**し、UE 同方針の
「**破棄(警告付き)**」に変更(オーナー判断)。理由:

- 保持はインスタンスキーのため clone/undo/差し替えで**静かに消える半端な保証**だった
  (旧指摘 9)。「保持しているつもり」の方が、確実に消えると分かっているより危険
- 移行の実体は宣言側に揃った: リネーム=[ZnPropertyAlias]・型変更=LegacyReadOnly+
  IPostDeserialize・掃除=resave-assets。未知フィールドが長生きする正当な理由が無い
- UE も Unity も未知フィールドは即捨てで、補償は redirect/resave 文化 — Zen は
  さらに**破棄時に WarnOnce**(型名.フィールド名+対処)を出す分だけ安全側
- 運用規約: スキーマ変更(プロパティ削除・alias 卒業)の後は resave-assets を回して
  警告が出ない状態に戻す(未知フィールドの寿命を最短にする)

### 追記(2026-07-31): CacheStamp の統一公式(段階 1)

cook キャッシュの stamp を全 cooker で単一公式に統一:

```
CacheStamp = Hash 入力(変換コード, レイアウト版[], generator版, 外部ツール[], 意味論版)
```

- **native ツール委譲**(Mesh/Texture/Prefab/UiLayout)= `ToolStamp(バイナリ)` — 全項が
  成果物に物理的に閉じる**縮退形**(従来どおり・完全自動)
- **純 C#**(Material 系)= `CookStamp.Compose(semanticRevision, productVersions[], toolStamps[])`
  - `productVersions` = 生成 Writer 定数の**明示宣言・直参照**(reflection 列挙はしない —
    Writer が Core に集約生成されるためスコープ汚染し、AOT/trimming とも非互換)
  - generator 版 `ZProductWriterGen.Version`(SchemaGen が生成・emitter 変更で bump)は自動合成
  - `semanticRevision` = どこにも現れない cook 意味論変更専用の手動版号(**廃止ではない** —
    false hit(旧成果物の誤認)だけは絶対に避ける。迷ったら bump)。Material は v12 で移行
- 設計判断の記録: false miss(過剰再 cook=遅いが正しい)は許容、false hit は不許容。
  UE の DDC 版 GUID 手動 bump と同じ残余が semanticRevision で、レイアウト起因の bump
  (v9/v11 の類)は自動化により今後不要
- 段階 2(zen-cook 分離)で cook コード+依存ツール閉包の Tool Manifest ハッシュへ移行し、
  C# 側も縮退形に畳んで semanticRevision を廃止する(そこで初めて完全自動)

### 追記(2026-07-31): 段階 2 実施 — Tool Manifest で完全統一(semanticRevision 廃止)

段階 2 は zen-cook のプロセス分離を**待たずに**実施できた — 必要条件は「変換閉包を
成果物として同定できること」であり、in-proc のままアセンブリ実体をハッシュすれば足りる:

```
CacheStamp = ToolManifest.Compute(
    assemblyAnchors: [型アンカー…],   // 宣言的・コンパイル時検査・AOT 安全(reflection 列挙なし)
    toolFiles:       [外部ツール…],   // Zen-ShaderCompiler 等(slang/DXC を内包)
    contentStamps:   [内容ハッシュ…]) // 焼き込むシェーダモジュール等
```

- Material 系 = v13 で移行(閉包 = ZenEditor.Material / Core / Mathematics / Primitives +
  Zen-ShaderCompiler + ZnShaders/*.slang)。**手動版号(semanticRevision)は廃止** —
  v1〜v12 の「上げ忘れ」事故クラスが構造的に消滅。MaterialInstance は親の manifest を共有
- CookStamp.Compose(段階 1 の合成)と生成 ZProductWriterGen 定数は撤去 — ProductVersion/
  generator 版は Core.dll のバイト列に包含されるため冗長
- 唯一の false hit 源 = **閉包の宣言漏れ**(cook が新依存を得たら宣言に足す)。トレードオフ:
  Core 変更で Material が再 cook される(false miss = 遅いが正しい・許容)。決定的ビルド前提
  (同一ソース → 同一バイト列。崩れても false miss 側に倒れる)
- 縮退規約: コンパイラ/シェーダ不在環境は "unavailable" 固定(cook 自体が走らないため
  誤った安定キーにならない)。single-file/AOT で Assembly.Location が取れない場合は fail-loud
- これで全 cooker が統一公式の同じ埋め方(成果物閉包のハッシュ)になった。zen-cook 分離は
  stamp 統一の前提ではなくなり、純粋に AOT/配布の動機で行う

### 追記(2026-09-01): C++ コンポーネントのリネーム移行窓(ZNPROPERTY(Alias = 旧名))

C# アセット型には [ZnPropertyAlias]/[ZnClassAlias]+IPostDeserialize があるが、C++ 宣言の
コンポーネント(ZTFS bag = level/prefab の ComponentRecord.Fields、prefab の葉上書き=FieldPath)
はリネーム・型変更が**無警告で既定値化**する穴だった。対策を実装:

- **宣言 = C++ ヘッダ**: `ZNPROPERTY(Alias = 旧名)`(複数可・値は識別子=lexer が文字列を捨てるため
  引用符なし)。HeaderTool が型内衝突(現行名/他 alias)を生成時 fail-loud。
  生成コード `ZEN_REFLECT_FIELD_ALIASES` → `ReflectedField.aliases` → SchemaDump が
  schema.json の `fields[].aliases` へ出力(モジュール schema.json にも同名キーで出す)。
- **消費 = C# のデコード境界に集中**: `Property.Aliases`+`MatchesName`。
  `StructValueTaggedCodec.ReadObject`(bag: root/ネスト struct)と `FieldPath.TryApply`
  (prefab 葉上書き: root/ネスト両セグメント)が「現行名優先 → alias」で解決。
  **置き場・書きは常に現行名**(resave/再保存で旧名が消える=移行が一方向に完了)。
  C++ 読み側(FieldTaggedReader/SceneSync)は変更なし — IPC は両端同一ビルド、cooked は
  Field 番号キーで alias 不要。
- **静かな劣化の可視化**(SerializationDiagnostics 経由):
  bag の未知フィールド破棄・型不一致(wire vs スキーマ kind)での既定値維持、
  prefab 上書きの宛先消滅・適用失敗、をすべて WarnOnce で観測可能にした
  (挙動は従来どおり耐性=落とさない。「保存すると旧データは失われます」を明示)。
- **運用**: リネームは Alias を書いて resave-assets → 属性を外す(C# 側と同じ移行窓の規律)。

**保留(実需まで遅延)**: ①型変更のカスタム移行 = ComponentMigration 登録
(bag の legacy フィールドを捨てる前にコードへ渡す層。型変更頻度が低い間は警告+手動再設定で回す)。
②legacy 破棄後の**保存ブロック**(警告どまり。ブロックはセッション統合が要る)。
③enum の名前保存(現状 underlying int の zigzag = 値の並べ替えが無言で意味を変える。
wire 追加が要るため別途)。④C# スクリプト型(SchemaExport)の aliases 出力。
⑤prefab 葉上書きの「型変更のパス書き換え」(_speed → _speed._z)は救済しない方針
(頻度×価値が低い。警告で可視化し再設定)。

### 追記(2026-10-07): 保存できないコレクション型は止める(map は未対応のまま)

`FieldTaggedSerializer` が配列として書けるのは `T[]` / `List<T>` だけ。それ以外のコレクション(`Dictionary` / `HashSet` /
`IReadOnlyList` など)を `[ZnProperty]` に付けると、従来は「入れ子の struct」として書かれ、`[ZnProperty]` を持たないので
**中身が黙って空になっていた**(読み戻すと空。例外も警告も無い)。型を集める時点(`GetMembers`)で `InvalidOperationException` に
した(配列・`List` の要素の型も辿る)。C++ のリフレクションは同じ型(`std::unordered_map` 等)をリンクエラーで止める = 両言語で
「保存できないなら止まる」。テスト: `ZenEditor.Tests/FieldTaggedUnsupportedCollectionTests.cs`。
map を保存したいときは、キーと値の組の `List<T>` を `[ZnProperty]` にする(ZTFS の Array = C++ の読み手もそのまま読める)。
map を一級で持つ(書式の種類・C++ リフレクションの種類を足す)かは未決。

既知の課題(map を一級で持たない・Prefab の上書きでコンテナの要素を識別できない)と他エンジンの調査は `ContainerSerializationKnownIssues.md`。
