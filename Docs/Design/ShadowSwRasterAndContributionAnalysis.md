# 影の SW ラスタと寄与カリングが効かない理由の調査

状態: 調査済み(2026-10-10)。Codex と議論した(トピック shadow-sw-contrib-analysis)。改善は §4 の順で進める候補(未着手)。

## 1. 実測(Venice c01・1080p・RTX 3070・Profile・GPU フィット SDSM・影の LOD 1 影テクセル・不透明のビン済み・2 巡)

| 条件 | GPU 全体(Graphics) | 影の HW ラスタ(4 カスケード) | SW ラスタ | SW のクリア |
|---|---|---|---|---|
| Occlusion 2 | 13.49 / 13.67 ms | 3.41 ms | — | — |
| + SwRaster(閾値 8 影テクセル) | 13.41 / 13.40 ms | 3.14 ms | 0.32 ms(SW 198 万三角形 / 22,333 クラスタ) | 0.19 ms |
| + SwRaster(閾値 16) | 13.43 / 13.91 ms | 2.86 ms | 0.64 ms(SW 359 万三角形 / 38,068 クラスタ) | 0.19 ms |
| + MinContribution 2 | 13.10 / 13.56 ms | ほぼ同じ(三角形 −0.5%) | — | — |
| Occlusion 0 | 18.11 / 18.18 ms | 8.0 ms | — | — |
| Occlusion 0 + SwRaster 8 | 18.13 / 17.65 ms | 6.73 ms | 1.08 ms(SW 860 万三角形) | 0.20 ms |

- 影の三角形(Occlusion 2): c0 93 万 / c1 227 万 / c2 432 万 / c3 416 万。影マップは 2048² × 4、D32。
- 合成(SW の深度を影マップへ書く全画面の SV_Depth パス)は HW の影ラスタのパスの中で走るので、上の「HW ラスタ」は合成込み(Codex 指摘)。
  合成の描画だけを外した版(閾値 8): HW ラスタ 2.99〜3.02 ms → **合成 ≈ 0.14 ms**。
- 閾値 8 で SW へ移した 198 万三角形: HW の減り 3.41 → 3.00 = **0.41 ms(0.21 ms / 100 万)**、SW のラスタ **0.32 ms(0.16 ms / 100 万)**。
  SW は HW より約 25% 速いだけ(他社の 2〜3 倍ではない)。固定費 = クリア 0.19 + 合成 0.14 = **0.33 ms** が得(0.09 ms)を上回る。
- 他社: Capcom(REAC 2025 p.60)カスケード 2 で SW 0.381 ms / HW 0.824 ms、遮蔽後 SW 0.094 / HW 0.304。Anvil(GDC 2026 p.52, 57〜59, 87)は
  SW と HW の併用・SW 用の 32bit バッファを全影で 1 枚にして 1 回だけクリア(上位 8bit = 影の番号・下位 24bit = 深度。−0.2 ms)・
  SW の影のラスタを async compute でマテリアルの解決と並行(−1 ms。Switch 2)。
- 寄与カリング: 影の LOD が 1 影テクセルで粗い段を選ぶので、切り口のクラスタはほとんど閾値より大きい(c3 で −1.2〜2.3%)。
  インスタンス単位では 1 つも落ちない。Docs/Design/ShadowContributionCulling.md §6。

## 2. 関連コード
- SW ラスタ: `Engine/Shaders/Private/Passes/MeshletShadowSwRaster.slang`(CsShadowSwClear / CsShadowSwRaster / VsShadowSwMerge・PsShadowSwMerge)、
  `Engine/Sources/Renderer/Private/Shadow/MeshletShadowPass.cpp`(AddSwRasterPasses・Dispatch の合成)、`CascadedShadowRenderer.cpp`(カスケードごとに積む)。
- 振り分け: `MeshletCull.slang`(swPixelThreshold・partitionByRasterClass・[HW][SW] の詰め)。
- HW の影ラスタ: `MeshletShadowRaster.slang`(MsMeshletShadowRaster)。
- 寄与カリング: `MeshletCull.slang`(BelowMinContribution)。

## 3. 議論したいこと
1. SW が小さいクラスタで HW より速くない理由(SW ラスタのスレッドの割り当て・三角形の走査・アトミック・頂点の変換の重複など)と、
   他社並み(HW の 2〜3 倍)にするための改善。
2. 固定費(SW のクリア・合成の全画面の SV_Depth パス)の削り方: タイルの印で使った所だけ合成 / クリア、全カスケードで 1 枚の SW バッファ、
   async compute で HW と並行。
3. 寄与カリングを効かせる余地があるか(遠いカスケードだけ・インスタンス単位・LOD との関係)。無いなら既定 0 のまま捨てる判断でよいか。

## 4. 結論と改善の候補(Codex と議論した結果)
- **SW が他社ほど速くない理由(コードから。どれが支配的かは未計測)**:
  1. 三角形 1 枚を 1 レーンが担当し、包む矩形を二重ループで逐次走査する(`MeshletShadowSwRaster.slang:119`)。細長い三角形のレーンが wave を引き延ばす。
  2. 候補の画素ごとに、辺の関数 3 本を 64bit の掛け算で評価する(`VisBufferRasterMath.slang` の EdgeFixed)。
  3. 三角形ごとの準備(逆面積・深度の勾配・`log2`/`exp2` のバイアス)が、1〜数画素の三角形には割高。
  4. 被覆画素ごとに無条件の `InterlockedMin`(奥の三角形も発行)。
  5. 振り分けの閾値はクラスタの境界球の投影半径であり、三角形の大きさ・走査量ではない(半径 8 = 直径 16 テクセルまで)。
  - 頂点の変換はクラスタ内で 1 回だけ(共有メモリ)なので重複はない。
- **固定費**: クリアは 2048² × 32bit × 4 枚 = 64 MiB を毎フレーム全面。合成は全画面 × 4。SW が 0 件のカスケードでも積む。
- **寄与カリング**: 「LOD が同じ仕事をする」は言い過ぎ(LOD は簡約誤差、寄与は境界球の投影直径で別の量)。Venice では上積みが小さい、が正確。
  インスタンス単位の判定が最も価値があるが、Venice では 1 つも落ちない。**既定 0・追加開発は保留**(小物が多い場面・簡約が止まる資産で一度だけ分布を見る)。
- **改善の候補(優先順)**:
  1. 計測を分ける(クリア / SW / 合成 / HW。半径 2 / 4 / 8 / 16)、三角形の矩形の面積・走査長の分布を取る。
  2. 辺の関数を増分で更新する(行・列で加算。画素ごとの 64bit の掛け算をやめる)、小さい矩形向けの処理。SW の 0.32 ms を削る本命。
  3. SW が 0 件なら クリア / 合成を省く(SW の件数から起動引数を作る)、使ったタイルだけ合成する(タイルの印 → 間接描画)。合成 0.14 ms を削る。
  4. クリアを減らす: 全カスケードで 1 枚の SW バッファを順に使い回す(影の番号 + 24bit 深度・次の影が書く前に前の影を合成する契約)、
     または使ったタイルだけクリア。目安 −0.14 ms(帯域比例なら)。
  5. 合成と async の再配置(HW と SW を並行 → 合成で両方を待つ)。依存と GPU の余力次第。
