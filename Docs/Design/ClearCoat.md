# Clear Coat シェーディングモデル

状態: **実装済(2026-09-27)・実機目視未**。編集(出力ノード/コンパイラ/テスト)・G-Buffer 符号化・遅延ライティング・デバッグ表示まで一式。

## 0. 何か

「色付きの下地(base)の上に透明で薄い誘電体層(coat)が乗る面」= 車の塗装、ニス塗りの木、カーボン、ラッカー。
下地の GGX + 拡散に **2 つ目の GGX ローブ**(F0 = 0.04・IOR 1.5)を重ね、コート面で反射した分だけ下地への光を減らす。
出力ノードの `Shading Model = Clear Coat` で有効になり、専用ピンが 2 本出る。

| ピン | 型 | 既定 | 意味 |
|---|---|---|---|
| Clear Coat | Float1 | 1.0 | コートの量(被覆・マスク)。0 = 下地だけ(既定モデルと同じ見え方に収束) |
| Clear Coat Roughness | Float1 | 0.1 | コート面の粗さ(下地の Roughness とは独立。磨いた塗装 ≈ 0.05〜0.15) |

Opaque / Masked でだけ効く(半透明・水は G-Buffer を経由しない = 他モデルと同じ制約)。

## 1. データの通り道

| 段 | 実体 |
|---|---|
| 編集 | `MaterialShadingModel.ClearCoat = 3`。`MaterialOutputNode.ClearCoat / ClearCoatRoughness`(末尾追加 = 保存済みグラフのピン index 互換)。`IsClearCoatActive` でピンの有効/グレーアウト。 |
| 生成ソース | `SlangMaterialCompiler` が `public override float2 evalClearCoat(...)`(x = 量 / y = 粗さ、いずれも saturate)を焼く。**Default の生成ソースはバイト同一**(SourceHash/PSO 不変。Subsurface/Foliage と同じ約束)。 |
| マテリアル IF | `IMaterial.evalClearCoat` の既定 = `float2(-1, 0)`(x < 0 = 非対応)。`Scene/ZenMaterial.slang`。 |
| G-Buffer 書き | 2 つのテンプレートだけ(`Shading/Material.slang` の `MeshMaterialPixelStage`、`Shading/VisBufferResolve.slang` の `VisBufferResolvePixelStage`)。全 G-Buffer 書き手(Mesh/Impostor/Ocean/Terrain)はこれを経由する。 |
| 印 | G-Buffer0 alpha = **192/255**(1 値。`IsClearCoatPixel` = ±0.5/255)。枡の全体: 1.0 = 既定 / [0,0.5) = 肌+厚み / [0.5,0.75] = 植生+透過量 / 192/255 = クリアコート。 |
| パラメータ | **G-Buffer2 を RG8 → RGBA8 に拡張**(`kGBufferRoughnessMetallicFormat`)。r = roughness / g = metallic / **b = clearCoat / a = clearCoatRoughness**。非コート画素は b/a = 0。 |
| デカール | `DecalPass` の target 2 に `writeMask = RG`(b/a を潰さない。a はブレンド係数として PS が出すだけ)。 |
| 既存読み手 | SSR / SSS / DebugView(Roughness・Metallic)は `.x/.y` 読みなので無変更で動く。 |
| ライティング | `Passes/DeferredLighting.slang`(印の復号・下地の補正・IBL)+ `Shading/SceneLighting.slang`(`AccumulateDirectLight` / `ShadePointLight` / `ShadeSpotLight` の末尾引数 `clearCoat, clearCoatAlpha`。既定 0 = 従来どおり)。 |
| 共通部品 | `Shading/ClearCoat.slang`(符号化・BRDF 部品。他モデルと同じ 1 モジュール方式)。 |
| デバッグ | viewmode 21 ShadingModel: **青** = クリアコート(明度 = 量)。 |

## 2. モデル

出典: Burley 2012(Disney BRDF の clearcoat ローブ)、Kulla-Conty 2017(層のエネルギー配分)、実装近似は Filament の Clear coat 節(Apache-2.0。`Brdf.slang` と同じ由来)。UE のソースは参照していない。

- **コート**: `Fc = F_Schlick(0.04, cosθ) × clearCoat`。直接光は `D_GGX(αc) · V_Smith(αc) · Fc · N·L`(面積光源の正規化 `SphereLightEnergy` は下地と同じ式)。cosθ は直接光で V·H、環境光で N·V。
- **下地の減衰**: 拡散・鏡面ともに `(1 - Fc)` を掛ける(コートで反射した光は下地に届かない)。直接光・環境光の両方。
- **下地の F0**: 空気→下地ではなくコート→下地の界面になるので誘電体では下がる(`ClearCoatBaseF0`。0.04 → ≈0.007。金属はほぼ不変)。`clearCoat` で素の F0 と補間。
- **下地の粗さ**: コート層の散乱ぶん広がる = `lerp(r, max(r, rCoat), clearCoat)`(`ClearCoatBaseRoughness`)。
- **環境光**: コートは split-sum LUT を `(N·V, rCoat)`・F0 = 0.04 で引き(`ClearCoatSpecularIbl`)、放射輝度は **コート粗さの mip** で空プリフィルタ + 反射プローブ + SSR を下地と同じ層構造(`EvaluateAmbientIbl` を 2 回目)で取る。コート画素だけの分岐。
- **粗さ下限**: perceptual 0.045(下地と同じ。α = 0 の火花回避)。
- **排他**: 肌 SSS / 植生とは同時に成立しない(印が 1 枡)。Lighting Only(完全拡散のデバッグ)ではコートも落とす。

### UE との対応

| UE | Zen |
|---|---|
| Clear Coat / Clear Coat Roughness 入力 | 同名ピン(既定 1.0 / 0.1) |
| コートの F0 0.04・(1-Fc) の下地減衰・IBL の 2 層 | 同等 |
| Clear Coat Bottom Normal(下地専用の 2 枚目法線。プロジェクト設定で opt-in) | **未実装**(G-Buffer に枡が無い。必要になれば G-Buffer 追加 or 法線を 2 本持つ別レイアウトで) |
| 多重散乱の補償 | 下地は従来の `SpecularEnergyCompensation`。コートは F0 が小さく補償 ≈ 1 なので掛けない |

## 3. 検証

- `ZenEditor.Tests` `MaterialCookerTests`: ピンの有効条件 / 生成ソースの override と Default の不変 / **実 cook**(`Cook_ClearCoatGraph_CompilesBothGBufferTemplates`= ラスタ・リゾルブ両テンプレートで DXIL まで通る)。
- `ShaderAssets` ビルド(Slang → DXIL)緑。Renderer(Profile)ビルド緑。
- 実機目視: 未。見るなら磨いた球(Base Color 赤・Roughness 0.6・Metallic 0)に Clear Coat 1 / 0.05 を当て、
  太陽のハイライトが「広い赤い山 + 鋭い白い点」の二重になること、viewmode 21 で青く出ること、
  デカールを重ねても青が消えないこと(writeMask)。

## 4. コスト

- G-Buffer2 が 2B → 4B/画素(4K 内部解像度で +16MB)。
- コート画素だけ IBL 評価(プローブ走査 + LUT 1 回 + キューブ 1 回)と光源ごとに GGX 1 ローブが増える。非コート画素は `clearCoat == 0` の分岐で従来どおり。
