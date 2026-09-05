# サブサーフェス散乱(肌)— スクリーンスペース SSS

**状態**: 実装済(2026-09-04)。実機目視は未。
**真実の所在**: 本書 + `Engine/Shaders/Private/ZnShaders/Shading/Subsurface.slang`(符号化・プロファイル)。

## 1. 方針

キャラクターの肌向けに特化した**スクリーンスペース SSS**。コンソール系タイトルと同じ割り切りで、UE の
Subsurface Profile 群のような汎用性は持たない。

| 項目 | 採用 | 理由 |
| --- | --- | --- |
| 拡散プロファイル | Burley 正規化拡散(Christensen-Burley 2015)。色別拡散距離 d = CVar | 物理ベースで肌の赤い滲みが出る。UE/最近のコンソール実装と同系 |
| プロファイル数 | **肌 1 種固定**(`r.SSS.*`) | アセット依存の適応サンプルや境界判定を持たない = 一定コスト |
| カーネル形状 | 1 パス円盤・固定サンプル数(既定 24)・Burley 逆 CDF 重要度サンプリング + 黄金角 + IGN 回転 | 中間バッファ無し・肌画素以外は分岐でスキップ。ノイズは TAA で収束(TAA 無しは位相固定 = ちらつかない静的ディザ) |
| 分離方式 | ライティング PS が肌画素の**拡散放射照度(アルベド乗算前)**を UAV へ書き分け、鏡面は通常経路 | アルベド(そばかす等のテクスチャ細部)がぼけない。鏡面再合成のための別バッファが不要 |
| 判定 | G-Buffer0(RGBA8)の **alpha**: 1.0 = 既定、≤ 0.75 = サブサーフェス+厚み 7bit | 既存の全書き手が 1.0 を書いている = G-Buffer 追加ゼロ・既存 cooked と互換 |
| 透過(背面光) | **シャドウマップ深度差 = 光が通った肉の厚み**(太陽 CSM / スポット / ポイント距離マップ)+ 厚みピンの追加厚み → Burley 厚み透過率 × ラップ幾何項。表面の影は掛けない | 耳・鼻・指の逆光が任意形状で成立(UE と同方式)。厚みマップ無しでも動く |
| 鏡面 | **二層 GGX**(粗さ倍率 0.75 / 1.3・重み 0.85 で lerp)。直接光は 2 ローブ評価、IBL は混合比で補間した実効粗さ 1 本 | 油分の鋭いハイライト+角質層の広いハイライト。単層では樹脂質に見える |

## 2. データフロー

```
Material(Shading Model = Subsurface, Subsurface Thickness ピン)
  └ 生成 PS: evalSubsurfaceThickness() override → EncodeSubsurfaceGBufferAlpha() → GBuffer0.a
DeferredLighting PS (sssDiffuseUavIndex 有効時)
  ├ 非肌: 従来どおり SV_Target0 = ambient + Σdirect、UAV = 0
  └ 肌:   SV_Target0 = 二層鏡面(IBL + direct spec)、UAV = ambientIrradiance×AO + Σdirect Lambert + Σ透過
SubsurfaceScatteringPass (CS, r.SSS)
  └ 肌画素: Σ w_c(r)·UAV(x+r) / Σ w_c  ×  baseColor×(1−metallic)  + SV_Target0 → 新 SceneColor(UAV 付き)
     非肌: コピー
```

- `r.SSS 0` / 正射影ビュー / ReflectionProbe キャプチャ: `sssDiffuseUavIndex = Invalid` → 分離なし(肌も Lambert)。
- PathTracer override はこの後(PT が置き換える)。スカイ/半透明/TAA は新 SceneColor へ描く(Blackboard 再発行)。

## 3. カーネルの数式(Subsurface.slang)

- R(r) = A(e^{−r/d} + e^{−r/(3d)}) / (8π d r)。A は Σ 正規化で消える。
- 半径サンプル: 円盤 CDF = 1 − ¼e^{−r/d} − ¾e^{−r/(3d)} の閉形式逆関数(`SampleBurleyRadius`)。基準 d0 = d.x(赤 = 最大)。
- 重み: w_c = (d0/d_c)(e^{−r/d_c} + e^{−r/(3d_c)}) / (e^{−r/d0} + e^{−r/(3d0)}) × 深度重み。非肌サンプル・深度差 > `r.SSS.DepthReject`×d0 は 0。
- 画素半径 = r / (viewZ × 2 tanHalfFov / 解像度)。最大半径が 0.5px 未満なら中心値を加算して終了(遠景の肌はゼロコスト)。
- 透過: T(s) = ¼(e^{−s} + 3e^{−s/3})、s = 厚み / d_c。幾何項 = ½(背面 Lambert saturate(dot(−N,L)) + 前方散乱 pow(saturate(dot(V, −normalize(L+0.3N))), 4))。
  単純ラップは terminator に帯状の漏れを作るため不採用。
  厚み = 幾何厚み × `r.SSS.ShadowThickness` + ピン × `r.SSS.ThicknessCm`。幾何厚みはシャドウマップの
  「受光点の光源側深度 − 格納深度」をワールド距離へ戻したもの(CSM: ortho の clip.z 勾配 1/|g|、スポット:
  標準 Z 透視の逆線形化 near·far/(far − z(far−near))、ポイント: 正規化距離差 × range)。lit = 0、
  マップ範囲外 = 情報なし。情報なし & ピン 0 のときは透過しない(固定厚みを当てると厚い部位にも一律に乗る)。

## 4. CVar

| CVar | 既定 | 意味 |
| --- | --- | --- |
| `r.SSS` | 1 | 有効/無効(RenderPipeline 側ゲート) |
| `r.SSS.RadiusCm` | 1.2 | 赤の拡散距離 d(cm) |
| `r.SSS.GreenRatio` / `.BlueRatio` | 0.35 / 0.2 | 緑/青の d(赤比) |
| `r.SSS.Samples` | 24 | 円盤サンプル数 |
| `r.SSS.MaxRadiusU` | 0.97 | 逆 CDF の u 上限(裾切り) |
| `r.SSS.DepthReject` | 3.0 | 深度棄却距離(d0 倍) |
| `r.SSS.Transmission` | 1.0 | 背面光の強度(0 = 無効) |
| `r.SSS.ThicknessCm` | 2.0 | 追加厚み 1.0 の実距離 |
| `r.SSS.ShadowThickness` | 1.0 | シャドウ深度差 → 厚みの倍率(0 = 幾何厚み不使用) |
| `r.SSS.Roughness0` / `.Roughness1` | 0.75 / 1.3 | 二層鏡面の粗さ倍率 |
| `r.SSS.LobeMix` | 0.85 | ローブ 1 の重み(0 = 単層) |

## 5. オーサリング

- Material Output ノードの **Shading Model** = `Subsurface`(Opaque/Masked のみ有効。半透明/水では無視)。
- **Subsurface Thickness** ピン = **追加**厚み(0 = 幾何厚みのみ・既定、1 = `r.SSS.ThicknessCm` ぶん厚く扱う)。
  シャドウマップ解像度で拾えない薄部(耳・鼻翼)を締めたい/緩めたいときにマップで補正する。Default の生成ソースは
  従来とバイト同一(SourceHash/PSO 不変)。既存の肌マテリアルは Shading Model を変えて再 cook するだけ。
- wire(MaterialProduct)に列挙値は載せない。C++ ランタイムは画素の alpha でしか区別しない。

## 6. 既知の制約 / 残課題

- 幾何厚みはシャドウマップ解像度・PCF 無し点サンプル依存。カスケード境界やスポット外周で厚みが不連続になり得る。
- スカイ/プローブの環境光には透過項がない(直接光のみ)。
- 半解像度/チェッカーボード化は未(肌画素だけの負荷なので現状フル解像度)。IBL 鏡面の二層は実効粗さ 1 本の近似。
- デカールは dst alpha を温存するので肌フラグは残る(肌上のデカールもぼける)。
- SSR/反射プローブに写る肌は分離前の値(Lambert)= ぼかし無し。
- DebugView に SSS 拡散バッファの可視化は未。
