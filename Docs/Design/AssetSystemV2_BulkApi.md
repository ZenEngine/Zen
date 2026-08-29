# AssetSystemV2 追補: Bulk とソースデータ API

> 状態: **決定(案 A2)・StaticMesh で先行実装済(2026-08-27)**。検討経緯は §1〜§6、決定と実装は §7。本文は「現状の事実」→「未決の問い」→「候補案と比較」の順で、
> 決定は §6 の判断材料が揃ってから行う。親文書: `AssetSystemV2.md` §2(Identity)/§4(Source Package)/§7(residency)。

## 0. 合意済みの原則(この文書の前提)

1. **bulk は保存と遅延ロードの仕組み**であり、利用者(エディタ機能・Python・ツール)には**型付き API** を出す。
2. **source geometry(import 結果)と cook 済み render data は分離**する。描画の真実は product 側。
3. **ブラウズと統計は要約情報だけで完結**させる(bulk を開かない)。

## 1. 現状の事実(コード上の棚卸し・2026-08-26)

### 1.1 消費者とアクセスパターン(全 84 サイトの要約)

| 利用者 | 対象 | パターン | 型付き? |
|---|---|---|---|
| Importer(C#: `TextureImporter` / `TextureCubeImporter` / `MeshSourceComposer`) | Pixels / SourceFile / Geometry(+Lods) | **丸ごと置換**(`new AssetBulkData(bytes)`) | Texture2D のみ(PNG/TGA→RGBA8)。Mesh/Cube は不透明 |
| Import ツール(C++: Fbx2Asset / Gltf2Asset) | geometry artifact(→Geometry) | 丸ごと書き | `RenderMeshData` → ZMGI v2 |
| Cooker(C++: MeshCookHost / TextureCooker) | Geometry(+Lods) / Pixels / SourceFile | **丸ごと読み**。C# 側は**パスだけ**渡す | ZMGI→`RenderMeshData`、RGBA8、.hdr/.exr デコード |
| コリジョン生成(C++ `ZenGenerateConvexHulls`) | Geometry | 丸ごと読み | `RenderMeshData` |
| エディタ UI(`TextureAssetEditor`) | Pixels | 丸ごと読み(キャッシュ・解放なし) | `TexturePixelSource` |
| サムネイル(`Texture2DAsset.BuildThumbnail`) | Pixels | 丸ごと読み(**保存のたび**) | RGBA8 |
| プレビュー統計(`MeshPreviewViewModel.TryReadGeometryCounts`) | Geometry(+Lods) | 意味は「先頭 20B」、**実装は丸ごと読み→Unload** | magic/count のみ手書きデコード(version 未検証) |
| 保存(`AssetSerializer.Write`) | 全スロット | 全スロット丸ごと読み→書き | 不透明 |
| ヘッダ再構築(`RebuildWithHeader` / `ReplaceThumbnail`) | 全チャンク | 読み→そのまま書き(パススルー) | 不透明 |
| cook 鮮度判定(`BulkChunksResolvable`) | CAS チャンク | **サイズのみ**(I/O なし) | — |
| ランタイム(ResTexture / ResMaterial / RenderMesh) | **product** チャンク | 丸ごと読み→typed span / GPU | POD span(ゼロコピー) |

### 1.2 設計に効く発見

- **F1. 部分読み・ストリーム読みは source 側に存在しない。** 唯一の「ヘッダだけ」需要も実装は全読み。よって型付き API は「全読み or 未ロード」の二値で足りる(UE と同じ)。
- **F2. エディタ内で bulk を書き換える機能は存在しない。** 書き手は import / 再 import / cook / ヘッダパススルーだけ。「編集モデル(MeshDescription 相当)」は現時点で要件ではない。
- **F3. 要約の置き場が二流儀。** Texture: `Width/Height/Format` は payload、ピクセルは bulk(→ cooker は CLI 引数で受け、bulk だけで完結できない)。Mesh: 全部 ZMGI blob 内(→ cooker は **payload を読まず bulk だけで完結**)。LOD 数はどこにも数値として無く `GeometryLods.Count`(= bulk 行数)が暗黙の真実。
- **F4. CAS(ContentHash チャンク)は C#/C++ 両方で実装済み。** `cas/<hash16>.bin`・アセット隣接・write-if-absent・サイズ検証まで動いている。利用は material product の DXIL のみ。source bulk は全て `InlineOffset`。**「CAS にするか」は仕組みの新設ではなく型別ポリシーの問題**。
- **F5. C++ は BulkNames を無視し行番号で読む**(`AssetFile.h:49-51`)。LOD0 = 行 0 の暗黙契約。名前束縛は C# だけの概念。
- **F6. サムネイルは保存のたびにピクセル bulk を全読み**している(`AssetSerializer.Write` → `BuildThumbnail`)。大テクスチャの保存コストがここに乗る。
- **F7. `AssetBulkData` は byte[] の箱**(Load/Unload/RawSize/IsLoaded)。置換は「新インスタンスを代入」。Span/Range 読みなし。`Serialization/BulkData.cs` に未使用の別クラスが残っている(要整理)。
- **F8. codec 列(None/LZ4/Oodle/Zstd)は枠だけ**、全書き手が None。

## 2. 未決の問い(事実で絞り込んだ後の残り)

| # | 問い | 事実からの示唆 |
|---|---|---|
| Q1 | 利用パターン | F1/F2: **全読み・全置換・要約**の 3 つで閉じる。将来の Python バッチも同じ |
| Q2 | 型付き値の寿命・メモリ | F6 と `TextureAssetEditor` の「解放なし」が現状の穴。**所有者と解放規約**は未決 |
| Q3 | 同一性 | 親文書 §2 で **ChunkId=ContentHash** と決定済み。未決は「いつ計算するか」(Set 時 / 保存時)と「要約の鮮度をハッシュで結ぶか」 |
| Q4 | 自己記述 vs payload 記述 | F3: Mesh 流儀(自己記述)のほうが C++ ツールが単純。Texture を寄せるかは cooker CLI 契約の変更を伴う |
| Q5 | 複数スロット | F5: 行番号契約がある限り「LOD ごとに行」は既定路線。名前束縛を C++ にも広げるかは別論点 |
| Q6 | 変更の扱い | F2: 当面「import による丸ごと置換」のみ。Undo は対象外で問題ない |
| Q7 | 保存レイアウト(同居/サイドカー/CAS) | F4: API と直交。型別ポリシーとして後決め可 |

## 3. 候補案(API の形)

共通: `AssetBulkData` はストレージ実装として残し `[Browsable(false)]`。wire(ZNAS v2・BulkNames・行契約)は不変。

### 案 A: アセット型ごとの明示メソッド
```csharp
sealed class StaticMeshAsset {
    [ZnProperty, Browsable(false)] public AssetBulkData? Geometry { get; set; }
    public MeshGeometry LoadGeometry();            // 全読み+デコード(キャッシュ任意)
    public void ReplaceGeometry(MeshGeometry g);   // エンコード→新 AssetBulkData
}
sealed class Texture2DAsset { public TextureImage LoadImage(); public void ReplaceImage(TextureImage i); }
```
- 長所: 最小。型ごとに最適な API 名・戻り値を選べる。
- 短所: 型が増えるたび流儀が散る。Python/リフレクションから「この型の bulk は何か」を機械的に見つけられない。寿命・ハッシュ・要約更新の規約を各型が個別に守る必要がある。

### 案 B: 汎用 `BulkData<T>` プロパティ
```csharp
sealed class BulkData<T> where T : class {
    T Value { get; }             // 全読み+デコード。キャッシュ(解放規約は §4)
    void Set(T value);           // エンコード→bytes→ContentHash 更新→dirty
    bool IsLoaded; ulong RawSize; ContentHash Hash; void Unload();
    // codec は型 T に対して 1 つ登録(IBulkCodec<T>: Decode/Encode/Version)
}
[ZnProperty] public BulkData<MeshGeometry> Geometry { get; }
[ZnProperty] public BulkData<TextureImage> Pixels { get; }
```
- 長所: 全アセットで同じ語彙。リフレクション/Python が `BulkData<>` を見つけて型 T を知れる。寿命・ハッシュ・dirty の規約を 1 箇所に集約。`AssetBulkMap` は `BulkData<>` の中の `AssetBulkData` を今どおり名前束縛できる。
- 短所: codec の置き場(型 T を定義するモジュールに置く)と版管理(C++ 定数との突き合わせ)を規約化する必要。`List<BulkData<T>>`(LOD)の扱いを `AssetBulkMap` に足す。

### 案 A2: 領域別の型付きラッパー構造体(UE 同型)
UE は汎用 `BulkData<T>` を持たず、**型なし bulk(`FBulkData`/UE5 `FEditorBulkData`=IoHash で内容アドレス化)**の上に
**領域ごとのラッパー構造体**を手書きしている: `FMeshDescriptionBulkData{ bulk, Guid/ハッシュ, LoadMeshDescription/SaveMeshDescription }`、
`FTextureSource{ bulk, SizeX/SizeY/NumMips/Format, LockMip/GetMipData }`。要約は bulk の外、型付き Load/Save は構造体、
アセットはその構造体を持つだけ(`UTexture::Source`、`FStaticMeshSourceModel`)。
```csharp
sealed class MeshSourceData {                       // TextureSourceData と同じ流儀
    [ZnProperty, Browsable(false)] public AssetBulkData? Geometry { get; set; }
    [ZnProperty] public MeshSummary Summary { get; set; }   // 要約(import 時に機械生成)
    public MeshGeometryView Load();                  // 全読み+ビュー(呼び手所有)
    public void Replace(MeshGeometryBuilder g);      // エンコード→新 AssetBulkData→Summary/Hash 更新
}
[ZnProperty] public MeshSourceData Source { get; } = new();
```
- 長所: Zen の `TextureSourceData` が既にこの形の半分(寸法+Pixels)。Mesh を揃えるだけで UE 同型。アクセス単位が違う領域(mip 単位 vs 丸ごと)を無理に共通の `T Value` に押し込まない。要約の置き場が構造体内で自然に決まる。
- 短所: 案 A と同じく「規約を各構造体が守る」(寿命・Hash 更新・dirty)。共通部分(Hash/dirty/RawSize)は小さな基底かヘルパで括る余地あり。
- UE の寿命: ラッパーは呼び手所有(L1)、アセットが必要に応じてキャッシュ(L2)の併用。統一規約は無い。

### 案 C: SourceModel(UE の MeshDescription 型)
編集用の可変モデル + `Commit()` で bulk へ再エンコード。
- 長所: エディタ内編集が本格化したときに強い。
- 短所: F2 のとおり現時点で編集要件が無い。案 B の `Set(T)` の上に後から載せられる(排他ではない)。

### 3.1 型 T の表現(A/B 共通の論点)
- **ゼロコピー・ビュー**(`ReadOnlyMemory<byte>` 上の `MeshGeometryView`): 読み主体に最適。ランタイム側 `ReadBulkSpan<T>` と同じ発想で、C++ と同じ POD レイアウトを `MemoryMarshal.Cast` で読む。
- **所有型**(配列を持つ `MeshGeometry`): 書き(import/Set)に必要。
- 現実解は **読み=ビュー / 書き=所有型(Builder)** の二段。`BulkData<T>` なら `T` = ビュー型、`Set` は Builder を受ける(または `Set(ReadOnlySpan<byte> encoded)` を持ち Builder が encode する)。

## 4. 寿命とメモリ(Q2 の候補)

| 方式 | 内容 | 向き不向き |
|---|---|---|
| L1. 呼び手所有 | `Load*()` は毎回デコードして返す。キャッシュしない | 単純・漏れない。cooker/一回きりの UI に十分。同じ画面で何度も読むと重い |
| L2. アセット所有+明示解放 | `Value` をキャッシュ、`Unload()` で捨てる(UE 流) | 便利だが解放忘れで居座る(今の `TextureAssetEditor` がこれ) |
| L3. アセット所有+弱参照 | キャッシュを `WeakReference<T>`、GC 圧で自然に落ちる | 実装は軽い。ピークメモリの制御はできない |
| L4. residency 語彙に統合 | エディタの常駐管理(将来)に登録し、予算超過で退避 | AAA 規模の本命だが今は基盤が無い |

F6(保存のたびのサムネ生成)は方式に関わらず**要約/サムネの更新契機を「bulk の Hash が変わったとき」に限定**すれば消える(Q3 と連動)。

## 5. 要約と同一性(Q3/Q4 の候補)

- **要約の置き場**: 親文書 §4 の `[RegistryMeta]`(「エディタ/依存解析は payload を開かない」)が既に受け皿。Mesh は import 時に `MeshSummary{ lod[]: {vertices, triangles, uvChannels}, bounds }` を payload(ZTFS)に機械生成し、レジストリへも写す。プレビュー統計・詳細パネル・Python はこれを読む。**bulk 内ヘッダの覗き見は廃止**。
- **同一性**: `Set`/import 時に ContentHash を計算し `BulkChunkRef` に保持(保存時に InlineOffset でも Hash を併記できるよう `DiskChunkRef` の location を拡張するか、ヘッダ側に hash 列を足す=wire 変更の要否は要確認)。cook スタンプ・サムネ・要約の鮮度はこの Hash に紐づける。
- **自己記述への統一(Q4)**: Texture のピクセル bulk を「寸法+形式+ピクセル」の自己記述 blob にすれば cooker が payload/CLI を要らなくなるが、wire 変更+cooker 改修。**要約は payload に残す**(F3 の二重化は「要約」として正当化される)ので、統一は必須ではない。

## 6. 決めるために必要なもの(次の作業)

1. **利用シナリオの列挙**(ロードマップ側): Python バッチで何をしたいか(統計収集/一括再 import 設定/テクスチャのチャネル操作?)、UV ビューア等のエディタ機能を入れるか。→ Q1 の「編集あり/なし」が確定し、案 C の要否が決まる。
2. **メモリ上限の目安**(§4): エディタで同時に開く最大テクスチャ/メッシュの規模。→ L1〜L4 の選択。
3. **wire 変更の可否**: InlineOffset チャンクに Hash を併記する変更(親文書は v2 前方互換を前提)。→ Q3 の実装形。
4. 上記が揃ったら、案 A/B のどちらかを **Mesh 1 種(StaticMesh)で先行実装**し、`MeshPreviewViewModel` の 20B 読みと `TextureAssetEditor` の全読みを置き換えて評価する。

## 付録: インベントリ抜粋(file:line)

- `AssetBulkData` API: `ZenEditor.Core/Assets/AssetBulkData.cs:9-41`
- 名前束縛: `AssetBulkMap.cs:37-104,139-217`、payload 除外: `FieldTaggedSerializer.cs:251-255`
- 保存時の全読み: `AssetSerializer.cs:48-57`、サムネ全読み: `AssetSerializer.cs:32` → `Texture2DAsset.cs:33`
- 20B 覗き見: `MeshPreviewViewModel.cs:395-429`(magic のみ検証・version 未検証)
- C++ 行番号読み: `Asset/Public/ZnAsset/AssetFile.h:49-51`、`ImportedMeshGeometry.cpp:118-126,197-221`
- CAS: `AssetFile.cs:405-451,618-655`、`Asset/Private/AssetFile.cpp:396-440`、`AssetCas.cs`
- ZMGI 版: `ImportedMeshGeometry.h:35-42`(v2)、C# ミラー `FbxSceneManifest.cs:166-168`
- 未使用: `ZenEditor.Core/Serialization/BulkData.cs`

## 7. 決定と先行実装(2026-08-27)

**決定: 案 A2(領域別の型付きラッパー)+ 呼び手所有(L1)+ 要約は payload + Hash は Replace/import 時に計算。**
理由: 棚卸しの事実(全読み・全置換・要約の 3 パターンに閉じる/編集要件なし)に最も薄く合う。汎用 `BulkData<T>` は
「Python から機械的に見つかる」以外の利得が無く、mip 単位(Texture)と丸ごと(Mesh)の単位差を 1 つの `T Value` に押し込む歪みを抱える。

### 実装(StaticMesh 先行・SkinnedMesh は要約のみ)
- `ZenEditor.Mesh/ImportedMeshGeometry.cs`: ZMGI v2 の C# バイト互換ミラー。`MeshGeometryView`(ゼロコピー読み・C++ と同じ fail-loud 検証:
  magic/version/kind/stride/サイズ整合/余りバイト)、`MeshGeometryBuilder`(所有型・`Encode` は C++ `BuildImportedMeshGeometry` とバイト一致)、
  `MeshSummary`/`MeshLodSummary`(要約)。
- `ZenEditor.Mesh/MeshSourceData.cs`: 型付き正面玄関 `StaticMeshAsset.Source`(`Load(out bytes)` = 呼び手所有・bulk キャッシュを残さない /
  `Replace(builder)` = bulk・要約・ハッシュ同時更新 / `EnsureSummary()` = 旧アセットの一度きり計算)+ `Refresh(asset)`(import 経路共通)。
- アセット: `StaticMeshAsset` / `SkinnedMeshAsset` に `Summary`(ZTFS)+ `GeometryHash`(hex)追加。**bulk の位置・BulkNames・行契約は不変**
  (ストレージはアセット側に残し、ラッパーは facade。wire 互換のため構造体へ移していない=A2 の「精神」を wire 制約下で実装)。
- 書き手: `MeshSourceComposer` が compose / merge / migration の全経路で保存直前に `Refresh`(壊れた ZMGI は import 失敗として表面化)。
- 読み手の置換: `MeshPreviewViewModel` の 20B 覗き見を削除 → `Summary`(旧アセットは初回だけ bulk から計算)。`TextureAssetEditor` は読んだピクセルを
  ビューアが所有し bulk キャッシュを残さない(L1)。
- テスト `ZenEditor.Tests/ImportedMeshGeometryTests`: 往復・ヘッダオフセット・**C++ 正典ヘッダとの定数ロック**(`kImportedMeshGeometryVersion`/magic/
  `sizeof(StaticMeshVertex)==48`/`sizeof(SkinWeight)==16` をソースから正規表現で読む)・破損 5 種の fail-loud・要約/ハッシュ/Replace/永続化/EnsureSummary。

### 残
- Texture を同じ facade(`Texture2DAsset.Source.Load()/Replace()`)に揃える(`TextureSourceData` は既に半分その形)。
- 要約を `RegistryMeta`/ContentDatabase のタグへ写す(ブラウズ側)。サムネ再生成を `GeometryHash`/pixel hash の変化時に限定(F6)。
- InlineOffset チャンクへの Hash 併記(wire)・CAS 型別ポリシーは規模が見えてから。
- skinned の `Encode`(書き手が Fbx2Asset しか無いので未実装)。
