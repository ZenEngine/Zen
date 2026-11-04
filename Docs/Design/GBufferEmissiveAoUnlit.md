# G-Buffer のエミッシブ・マテリアル AO・Unlit

不透明(Opaque / Masked)のマテリアルで、エミッシブ・アンビエントオクルージョン(AO)テクスチャ・Unlit を描けるようにする。
GltfFeatureTests.md の段 3 の最初の 3 項目(エミッシブ → AO → Unlit)。2026-10-01 起草。

## 1. 現状と問題
- G-Buffer は 3 枚 + 深度で空きが無い(SceneTextures.h): baseColor RGBA8(sRGB。a = シェーディングモデル。§5)/ normal RG16F(octahedral)/
  rm RGBA8(粗さ・金属度・クリアコート量・クリアコート粗さ)。
- `MaterialSurface.emissive` は評価されるが、不透明では G-Buffer に置き場が無く捨てている(Material.slang)。半透明(forward)だけが使う。
- AO: マテリアルの出力ピンも `MaterialSurface` のフィールドも無い。地形のリゾルブは AO を計算しているのに捨てている(TerrainResolve.slang)。
- Unlit: シェーディングモデルが無い(Default / Subsurface / Foliage / ClearCoat)。半透明の forward も baseColor を照らす(`baseColor × irradiance + emissive`)
  ので、Translucent での代用もできない。今回は Opaque / Masked の Unlit を入れる(半透明の Unlit は「Lit な半透明」と一緒に扱う)。

## 2. 決定

### 2.1 4 枚目の G-Buffer
`kGBufferEmissiveFormat = R16G16B16A16_Float`(8 B/画素。1080p で 16.6 MB、4K で 66 MB)。
- rgb = エミッシブ(**シーンカラーの空間** = 物理輝度 × kLightPreExposure。半透明の forward が足している値と同じ単位。
  1.0 ≈ 66,700 cd/m² ≈ 日中の太陽で照らされた白い面の約 2 倍)。
- a = マテリアル AO(0..1。既定 1 = 遮蔽なし)。
- 別案と不採用の理由: baseColor.a(シェーディングモデル)の上位ビットに AO = 量子化が粗く帯が出る / R11G11B10 + AO 別 = 枚数が増える /
  エミッシブを G-Buffer パスでシーンカラーへ直接書く = ライティングがシーンカラーをクリアして書く作りで、合成の順番を変える必要がある。
- 背景(深度 0)の画素はライティングが読まない(DeferredLighting.slang の早期 return)ので、VisBuffer の compute リゾルブはクリア不要。
  ラスタの G-Buffer パスは他の 3 枚と同じく Clear_Store(rgb = 0, a = 1)。

### 2.2 Unlit
- シェーディングモデルの値 **224**(baseColor.a の空き 193..254 の中。Default 255 / Subsurface 0..127 / Foliage 128..191 / ClearCoat 192)。
- Unlit の画素は G-Buffer の rgb にマテリアルの **Emissive** を書き、ライティングを全部飛ばして emissive だけを出す
  (UE と同じく「Unlit の色 = Emissive ピン」)。BaseColor・Normal・粗さ等のピンは使わない(エディタで無効表示)。
  Masked は使える(Opacity Mask)。影は落とす(シャドウパスは変えない)。
- SSS / Foliage / ClearCoat の判定は値の帯で分かれているので、224 は誤って拾われない。SSAO・SSR は Unlit の画素にも走るが、
  ライティングが使わないので影響しない。

### 2.3 シェーダ
- `MaterialSurface` にはフィールドを足さず、`IMaterial` に**既定実装つきのフック**を足す(既存の `evalClearCoat` と同じ流儀。
  既定マテリアルと組み込みマテリアルの生成ソースはバイト同一 = 構築箇所の全修正が要らない):
  - `float evalAmbientOcclusion(ctx, params)`(既定 1)
  - `bool isUnlit()`(既定 false。Unlit のマテリアルだけ true を返す実装を生成。定数の既定値より、既存のメソッドのフックと同じ形が確実)
- `GBufferOut` に `float4 emissive : SV_Target3`。パックは `MeshMaterialPixelStage` と `VisBufferResolveEvaluate` の 2 か所
  (共通の小関数 `EncodeGBufferEmissive(surface, ao, unlit)` を ZnShaders に置く)。
- VisBuffer リゾルブ: 定数の `_pad0` を `gGBufferEmissiveUav` に(生成ミラーのサイズ不変)。組み込みのリゾルブ材(地形・海・インポスタ)は
  共通関数を通すので自動で書く。**地形は計算済みの AO を `evalAmbientOcclusion` で渡す**(今は捨てている)。
- ライティング(DeferredLighting.slang): `gLightingConstants` に `gbufferEmissiveIndex`(無効 = 0xFFFFFFFF → emissive 0・AO 1)。
  - Unlit: `return emissive.rgb`(深度 > 0 の画素)。
  - それ以外: **`aoVisibility = min(aoVisibility, materialAo)`**(SSAO の値を置き換える。掛け算ではない。AO = 1 なら従来と同じ値)。
    掛かる範囲は今の SSAO と同じ(環境光・SSS の環境拡散だけ。直接光には掛けない)。最後に `lit += emissive.rgb`。
  - `gLightingConstants` は他のパス(半透明・水・エフェクト・霧・環境・テスト)でも構築するので、**定数を構築する箇所**で無効値を明示する
    (ゼロ初期化では index 0 が有効値になる)。影・プローブ項目だけを部分更新するヘルパー(`PipelineCommon` の 2 関数)はこのフィールドに触らない
    (呼び出し元が先に設定した SRV を消さない)。
- 新しいデバッグ表示(Emissive / Material AO)も深度 0 の画素は背景色(未初期化の 4 枚目を読まない)。Shading Model 表示に Unlit(224)の専用色を足す。
- AO の合成を min にする理由: 同じ遮蔽(凹み)を SSAO とテクスチャの両方が拾うと、掛け算では二重に暗くなる。

### 2.4 書き手・読み手の変更一覧(漏れ防止)
| 場所 | 変更 |
|---|---|
| `SceneTextures.h` | `kGBufferEmissiveFormat`、`GBufferOutput.emissive` |
| `GBufferPass.cpp` | 4 枚目の作成・Clear_Store・MRT 4 枚(`AddGBufferDrawPass` も) |
| `MaterialShaderCache.cpp` | G-Buffer PSO の `numColorTargets = 4` |
| `VisBufferResolvePass.cpp` / `VisBufferResolve.slang` | 4 枚目の作成(`CreateTargets`)と UAV |
| `GBufferNode.cpp` | 4 枚目を下流へ渡す |
| `DecalPass.cpp` | 変えない(デカールは 3 枚だけを Load でブレンド。4 枚目はバインドしない = 触らない) |
| `EnvironmentNode.cpp`(反射プローブのキャプチャ) | 面ごとに 4 枚目も作って Clear_Store(G-Buffer PSO が 4 枚を要求)。ライティングに渡す |
| `FoliageFeature.cpp`(インポスタのベイク) | 作成は `CreateTargets` 経由で自動。エミッシブ・AO は焼かない(既知の限界) |
| `MeshletVisBufferTest.cpp`(レガシー混在のリゾルブテスト) | G-Buffer を手で作っているので 4 枚目の作成・クリア・読み戻しを足す(async compute 経路も) |
| `LightingNode.cpp` / `DeferredLighting.slang` | SRV と合成 |
| 他の `gLightingConstants` の充填(半透明・水・エフェクト・霧・`PipelineCommon`・解析テスト) | `gbufferEmissiveIndex` = 無効 |
| `DebugView` | 表示モード「Emissive」「Material AO」を追加(ViewMode 40 / 41)。Shading Model 表示に Unlit(黄)。既存の「Unlit」表示は、Shading Model = Unlit の画素だけ G-Buffer3 の色を出す(他はアルベドのまま) |
| パストレーサ | 変えない(エミッシブ非対応のまま。既知の限界) |

### 2.5 エディタ(C#)
- `MaterialOutputNode`: 出力ピン **「Ambient Occlusion」を末尾に追加**(既定 1。保存済みグラフのピン index 互換の規約)。Opaque / Masked で使える。
- `MaterialShadingModel.Unlit = 4`。Unlit で使えるピン = Emissive・Opacity Mask(Masked のとき)・Position Offset。
- `SlangMaterialCompiler`: AO ピンが繋がっているか既定値以外なら `evalAmbientOcclusion` を生成。Unlit(Opaque / Masked)なら `isUnlit()` の true を返す override を生成。
  どちらも無ければ生成ソースは今と同一(既定マテリアルのソースハッシュ不変のテストを置く)。
- glTF(`GltfMaterialGraph` + `SceneAssetPipeline`):
  - occlusionTexture → AO = `1 + strength · (tex.R − 1)`(glTF の定義)。**SceneAssetPipeline が occlusion テクスチャを PackedMask として解決し、
    `GltfMaterialGraph.Textures.Occlusion` で渡す**(ORM の 1 枚パックなら metallicRoughness と同じアセット = キーが同じ)。既知の差から外す。
  - KHR_materials_unlit → Emissive = 係数 × baseColor テクスチャ。Opaque / Masked は ShadingModel = Unlit(Masked の alpha は今と同じ)。
    BLEND は cook 産の forward PS が `baseColor × 拡散照明 + emissive` なので、**Base Color = 黒**にして照明を消す(エンジン変更なし。
    段 3 の「Lit な半透明」で鏡面を足すときも Base Color = 黒なら照明項は 0 のまま、を保つこと)。
  - 不透明のエミッシブの既知の差を外す。

## 3. 検証
- GPU テスト(RendererTests):
  - VisBuffer リゾルブとラスタの G-Buffer パスが、エミッシブ・AO を 4 枚目へ、**Unlit の印 224 を baseColor.a へ**書く(両経路とも読み戻して照合。
    既定 255・ClearCoat 192 も)。
  - ライティング(実際のマテリアル出力 = G-Buffer を入力にする): エミッシブが加算される / Unlit の画素はライトを変えても emissive のまま /
    マテリアル AO: AO = 1 で従来と同じ値・SSAO = AO = 0.5 で 0.5(二重に暗くならない)・直接光は不変。
  - `gbufferEmissiveIndex` 無効なら従来と同じ出力(既存のゴールデン・解析テストが通る)。
- C# テスト: AO / Unlit の生成ソース、既定マテリアルのソース不変、glTF の occlusion / unlit / emissive の写像。
- RenderCheck: gltf-feature-tests の既知の差の減少を確認し、BoomBox / EmissiveStrength / TextureLinearInterpolation / AlphaBlendMode /
  NormalTangent 系 / UnlitTest の撮影を `Saved/GltfFeatureTests/01_emissive_ao_unlit/` に保存(00_before と並べて人が確認)。
  RenderCheck の全シナリオ(GBV を含む)が通ること。
- 再 cook: ZnShaders の変更で全マテリアルが再 cook される(SharedCacheStamp)。Sandbox のステージは生成スクリプトで作り直す。

## 4. 実装状況(2026-10-01)
- 実装済み: §2 の全項目(G-Buffer3・Unlit 224・IMaterial のフック・両書き手・ライティングの合成・デバッグ表示・エディタのピン/モデル・glTF 写像)。
- 後回し(既知の限界):
  - **地形の AO**: TerrainResolve が計算している AO はまだ `evalAmbientOcclusion` に渡していない(2 回目のテクスチャ読みが要り、地形の見た目が変わるため。
    地形の見た目を固定する作業と一緒に入れる)。
  - デカールは G-Buffer3 を触らない(デカールのエミッシブ・AO は無い)。インポスタのベイクはエミッシブ・AO を焼かない。パストレーサはエミッシブ非対応のまま。
- 副作用の修正: `LightingPassConstants` が 1 行(16 B)増え、粒ごとの照明パス(EffectFeature)の Execute ラムダが定数ブロックごと値キャプチャして
  キャプチャ上限(2048 B)を超えたので、照明ブロック以外の小さな値だけをキャプチャする形に変えた。
- テスト: `MeshletVisBufferGbvTest.GBufferEmissiveAoAndUnlitEncodedByBothWriters`(テスト材 = `ZnShaders.Scene.GBufferTestMaterials`)、
  `AnalyticLightingTest` の 3 件(エミッシブ加算・Unlit はライト不変・AO は min で環境光だけ。掛け算に壊すと落ちることを確認済み)、
  C# の `MaterialCookerTests` / `GltfMaterialGraphTests`。

## 5. ベースカラーは 8 bit の sRGB(2026-11-05)
- 問題: ベースカラーを線形の 8 bit(`B8G8R8A8_Unorm`)で持っていたので、ほぼ黒のアルベド(Venice の運河の水 0.003〜0.02)が
  チャンネルごとに 9〜10 段しか取れず、R/G/B の段のずれが色の塊になって強い直接光の下で「油膜」に見えた。
- 決定: `kGBufferBaseColorSrgb = true`(SceneTextures.h)。資源は `TextureDesc::srgb`(D3D12 では UNORM の資源に UNORM_SRGB の
  RTV / SRV を作る)。RTV で書く経路(レガシーの G-Buffer・グラフィクスのリゾルブ・デカール・プローブ面)は GPU が書き込みで符号化、
  SRV で読む側(ライティング・SSS・植生・デバッグ表示)は GPU が読み出しで線形へ戻すので、シェーダは変えない。
  デカールのブレンドも線形の空間で行われる。
- sRGB の形式は UAV にできない(どの API でも同じ)。UAV で書く**コンピュートのリゾルブだけ**は線形のビューへ、シェーダで
  `LinearToSrgb` してから書く(`VisBufferResolve.slang`)。A(シェーディングモデルの印)は sRGB の変換の対象外 = 線形のまま。
  手で符号化した値と ROP の符号化は丸めが 1 ULP 違いうる(許容)。
- 旧 cooked の検出: マテリアルの product の flags bit2 `kMaterialProductFlagResolveSrgbBaseColor`(このビルドの cook は常に立てる)。
  印の無い旧 cooked のリゾルブ(線形で書く = 暗くずれる)は使わずにレガシー描画へ回し、警告を 1 回出す(`MaterialBindingCache`)。
  product の版は上げない(旧 cooked も読めて、正しい色で描ける)。
- 確認: Venice の運河の見下ろしで、ベースカラーを 8 倍した表示の段がチャンネルあたり 9〜10 段 → 30〜38 段、色の塊は消えた。
  RTV の経路とコンピュートの経路の平均の線形値は一致。
