# ボリューメトリック雲: Nubis 資料と実装の対照(正典 = Nubis Evolved 2022 / Nubis³ 2023)

更新: 2026-09-03。資料は `E:\Cloud` の
- [2015] "The Real-time Volumetric Cloudscapes of Horizon: Zero Dawn"(SIGGRAPH 2015, 99p)
- [2017] "Nubis: Authoring Real-Time Volumetric Cloudscapes with the Decima Engine"(SIGGRAPH 2017, 108p)
- [2022] "Nubis, Evolved: Real-Time Volumetric Clouds for Skies, Environments and VFX"(SIGGRAPH 2022, 207p)
- [2023] "Nubis³: Methods (and madness) to model and render immersive real-time voxel-based clouds"(SIGGRAPH 2023, 208p)

方針(2026-09-03 決定): **正典は 2022/2023**。対象は "Skies"(大気雲: 2022 の Vertical Profile Model + 2.5D cirrus)。
2022 の Envelope Model(飛行用 orographic)、Superstorm VFX、2023 のボクセル雲(NVDF/SDF)は対象外。
2023 のうち Skies にも適用できるサンプラ改良(Alligator ノイズ、二重折り返し高周波、距離 mip、指向性環境光)は取り込む。
2017 版の実装は `scratchpad/clouds_2017_snapshot.patch` に退避(参考)。

凡例: ✅一致 / △部分・逸脱(理由付き) / ❌未。

## 1. データ(NDF / テクスチャ)

| 項目 | 資料 | 実装 | 判定 |
|---|---|---|---|
| NDF 定義 | Vertical Profile: Min Height, Max Height(0..1→256m〜2048m), Coverage, Bottom Type, Top Type [2022 p20]。cirrus: Coverage, Type [p64] | ndfA=(coverage,bottomType,topType,minHeight01), ndfB=(maxHeight01,cirrusCoverage,cirrusType,mask)。高度範囲は `layerMinKm/layerMaxKm`(既定 0.8〜3.2km) | ✅ |
| NDF マッピング | 16km × 16km [2022 p18] | `ndfExtentKm`=16(タイル) | ✅ |
| NDF の出所 | NDF Generator(手続き・実時間パラメータ)/ Houdini NDF Editor / Influence NDF(+mask)[2022 p69-76] | 生成器 CS を入力変更時のみ実行(天候状態=生成器パラメータ、進化時間は 0.1s 刻み)。Influence NDF は外部 SRV 2 枚 + mask で合成(`SetInfluenceNdf`)。Editor 相当のツールは無し | △ ツール未 |
| 天候状態/地域 | 生成器の状態セットを地域ごとに選び Influence を保つ [2022 p77-78] | `CloudWeatherState` + `SetWeatherState(target, 秒)` lerp。地域/スケジューラはゲームプレイ層 | △ |
| 3D ノイズ | 2022: 128³ 4ch(Perlin-Worley + Worley×3)[p33]。2023: 128³ 4ch(LF/HF Curly-Alligator, LF/HF Alligator)[p94] | 両方をベイク可(`r.cloud.noiseSet` 0=2022 / 1=2023、変更で再ベイク)。**既定は 2022**: 実機比較で Skies には Perlin-Worley+Worley の方が積雲/層積雲らしい(Alligator は粒状・角ばる)。Alligator は自前実装で定数は選定 | ✅ |
| Vertical Profile LUT | TopType LUT(x=type, y=height)× BottomType LUT [2022 p22-28]。画像のみ | 128² RG を手続き生成(stratus/stratocumulus/cumulus の 3 勾配を type で加減速ブレンド、bottom は幅 0.03〜0.35 のフォールオフ) | △ 数値は図から決定 |
| cirrus テクスチャ | cr_streaky / cr_wispy / cr_round の 3 タイル [2022 p65] | 512² RGB を手続き生成 | △ 手続き |

## 2. 密度モデル

| 項目 | 資料 | 実装 | 判定 |
|---|---|---|---|
| dimensional profile | `vertical_profile × cloud_coverage` [2022 p29] | 同 | ✅ |
| 空領域判定 | dp > 0 のみ(3 read + 乗算)[2022 p40, p91] | 同(`kDimensionalProfileThreshold`=0.005) | ✅ |
| ノイズ合成 | `wispy = lerp(r, g, dp)`、`billowy = lerp(b×0.3, a×0.3, pow(dp,0.25))`、`composite = lerp(wispy, billowy, type)` [2023 p99-108]。2022 は「高さで wispy→billowy」[p33] | 同式。type = 高さ(0→0.55)と bottomType/topType から算出(2022 の「高さでブレンド」と 2023 の detail type の折衷)。**0.3 係数は `billowyScale`=2.5 で 0.75 相当へ拡大**: Skies の dp は VP×coverage で 1 に届かず、0.3 のままだと billowy 域(雲の上半分)の密度が消える(2023 は SDF 由来の dp が内部で 1 に達する前提) | △ 逸脱明記 |
| 密度 | `saturate(composite - (1 - dp))` [2022 p34] | 同 | ✅ |
| 近距離高周波 | 二重折り返し(hhf)へ 150m でブレンド [2023 p113-114] | 同式。`hhfDistanceKm`=0.5(Skies は雲が遠いので延長) | ✅ |
| 距離 mip | `log2(1 + dist × scale)` [2023 p96] | 同。scale は画素フットプリント÷テクセル(≈0.06/km)。0.35 では遠景がテクセル数個分ぼける | ✅ |
| 風 | ノイズと NDF を風で減算スクロール [2022 p37] | 同(`windSpeedMps/windDirectionDeg`) | ✅ |
| 2023 の sharpen/density scale | `pow(x, lerp(0.3,0.6,…))`、Density Scale NVDF [p118] | 無し(ボクセル NVDF 依存) | ❌ 対象外 |

## 3. ライティング

| 項目 | 資料 | 実装 | 判定 |
|---|---|---|---|
| 構成 | Direct + Ambient; Direct = T×Phase1 + ms_volume×Phase2 [2022 p42-43] | 同 | ✅ |
| 透過率 | Beer-Lambert `exp(-Σ density)` [p46] | 同(密度 × extinction × step) | ✅ |
| 位相 | HG g=0.2 [p48]、複数 HG の art 合成で銀縁 [p49] | `max(HG(0.2), silverIntensity × HG(0.99-spread))` | ✅ |
| ms_volume | `Remap(dp×step,0.1,1,0,1) × pow(cov×type,0.25) × pow(attenuated, DepthPower) × pow(h, HeightPower)` [p54] | 同(step は m 換算) | ✅ |
| ambient | `pow(1-dp, 0.5)` [p59]、2023: `× exp(-summed_ambient_density)` [2023 p144] | 同(天頂方向 1 サンプル)。資料の summed density は消散係数を掛けない「密度」なので、物理光学的深さをそのまま入れると雲底が真っ黒になる→`ambientOcclusionScale`=0.05 で資料のスケールへ | △ 係数 |
| ambient 色 | amb_color(空)[p61] | 物理量: 空 E/(4π)(=SH/4)×(0.5+0.5h) + 地面バウンス(アルベド×E_sun×cosZ/π)/2×(1−h)。`ambientStrength`=1 | △ 物理寄り(逸脱) |
| 積分 | `absorption += d(1-a); intensity += E d (1-a)` [p61] | front-to-back(可視量 = d×(1-a_before)、その後 a += 可視量)。スライドの並び(absorption 先)だと不透明サンプルの寄与が 0 になる。d は `1-exp(-density×ext×step)`(可変ステップ) | △ 順序を物理側に |
| 太陽マーチ | 256m / 10 サンプル、間隔は距離で拡大、noise 込み [p41]。2023 p95: サンプルごとに LOD を下げる。2015 p86: alpha>0.3 で軽量版 | 同(等比 1.35)+ サンプル i に mip +0.4i、absorption>0.3 で サンプル数半分・mip +1.0+0.8i | ✅ |
| PS4/PS5 差 | ライト 6/10、ビュー 60-90/96-180 [p183] | 既定 = PS5 値 | ✅ |
| 直射倍率 | 資料に無し(art) | `lightEnergyScale`=12 | 独自 |

## 4. レイマーチ / 再構成 / 統合

| 項目 | 資料 | 実装 | 判定 |
|---|---|---|---|
| ステップ | `3 + 60×dist/16384`(m)、成長は距離で制限 [2022 p39] | 同(km 換算、16.384km で打ち切り、ステップ数上限で下限を決める)。マーチ区間は stratus 層 [layerMin, layerMax] のみ(cirrus 高度まで含めると予算が空区間に消える) | ✅ |
| 終了 | 不透明で終了 [p40] | absorption>0.995 | ✅ |
| cirrus | 上端 2048m で 1 サンプル、type で 3 パターン選択・coverage で pow 侵食、4 ライトサンプル、最後の 3D サンプルとして統合 [p64-67] | 同(4 サンプルはテクスチャ平面上の自己遮蔽) | ✅ |
| 時間再構成 | 480×270 で 4×4 中 1 画素/フレーム → 1080p、16 フレーム [p81]。スクロール用モーションベクトル [p157] | `r.cloud.resolutionDivisor`=4(1/16)。**担当画素だけ新サンプルで更新し、非担当画素は再投影履歴をそのまま通す**(隣レイを混ぜると履歴が低解像度へ収束する=2026-09-03 修正)。更新間隔ぶん blend を累乗。非担当画素はフル解像度深度で「雲の代表距離より手前にジオメトリ」なら履歴を棄却(建物貫通防止)。風のワールド移動で再投影補償、分散クリップ | ✅(フィルタは簡易) |
| 大気 | 不透明度加重の平均距離で大気散乱をブレンド [p187] | 同(AP LUT) | ✅ |
| 雲影 | 資料外(Envelope は fog のシャドウマップを参照 [p112]) | 正射影透過率マップ(独自) | 独自 |
| Superstorm / Envelope / ボクセル | [2022 p84-185, 2023] | 未 | ❌ 対象外 |

## 5. 実機確認(旧 --devsky = 既定パラメータの空/雲、1278×684, 1/16 更新。2026-09-05 に --devsky は廃止し `--project` + `--level=<identity>` のレベル起動へ移行。Docs/Design/StandaloneLevelLaunch.md)

積雲の雲塊(暗い底・白い頂)、地平線の雲帯、cirrus の薄膜、上空からの雲頂を確認(`Saved/ScreenShots/ad_*.png`)。
Renderer テスト 108 件 PASS。GPU 全体 2.7ms(雲は ≈1ms 前後、内訳未計測)。

## 5b. 精査ログ(2026-09-03 後半、資料突き合わせで見つけた実装バグ)

1. 再構成で非担当画素に隣の低解像度サンプルを毎フレーム混合 → 履歴が 1/4 解像度へ収束(「解像度が低い」の真因)。担当画素のみ更新へ。
2. 担当画素の混合率が毎フレーム前提(0.95)のまま 16 フレームに 1 回 → 収束が 20 倍遅い。divisor² 乗に。
3. 距離 mip 係数 0.35 → 画素フットプリント比 0.06。
4. 非担当画素の履歴がジオメトリ手前に残る(建物貫通)→ フル解像度深度と代表距離で棄却。
5. 2023 の `exp(-summed_ambient_density)` を物理光学的深さ(≈17)で評価 → 雲底の環境光が 0。係数 0.08。
6. 積分順序: absorption 更新後の (1-a) を可視量に使用 → 不透明サンプルの寄与が 0(遠景で暗い)。front-to-back へ。
7. マーチ区間に cirrus 高度まで含めていた → ステップ予算が空区間に消える。層のみへ。
8. 風の再投影補償の符号(サンプル座標を pos - wind へ変えた後に未更新)。
9. 非タイルのノイズ座標(uv×0.5)で世界 x=0 に縦の継ぎ目。
10. サンプラ s2 二重宣言(SkyAtmosphere と衝突)。
11. 地平線下(地面画素)の白いちらつき: 雲の無いレイの代表距離 0 → 再投影点がカメラに退化して無効 → 非担当画素が隣の低解像度サンプル(雲)へフォールバック。代表距離を無限遠/ジオメトリ距離にし、非担当画素のジオメトリ遮蔽判定を履歴の有無に関わらず先に行う。

12. (独立レビュー) 雲影マップ: 射影平面点から太陽方向に前方しかマーチせず、太陽と反対側の遠方で平面点が層の上に出ると影が消える → 直線の上向き交点区間 [iBottom.y, iTop.y](負 t 可)を丸ごとマーチ。
13. (独立レビュー) 太陽が地平線下でも透過率 LUT が大きな値を返し雲が照らされ続ける → 入射点の地平線角で earthShadow(SkyRayMarching と同形)。
14. (独立レビュー) 雲に当たらない画素の代表距離が tStart(=0: カメラが層内/層上)に退化 → ジオメトリ距離/無限遠へ。
15. (独立レビュー) カメラが cirrus より上のとき cirrus を層の「後ろ」に合成していた → 上から見るときは先に合成。
16. (独立レビュー) 風オフセット = 壁時計×速度(24h wrap で 560km 跳ぶ、dt クランプで履歴とずれる) → 毎フレーム v×dt を累積し同じ delta を再投影補償に。
17. (独立レビュー) Alligator のカーネル半径(≤1.3 セル)が ±1 セル走査を超えセル境界で不連続 → 半径 ≤ 1。
18. (独立レビュー) ノイズセット変更フレームで影パスが再ベイク前のテクスチャを未宣言で読む(1 フレームのレース) → 変更検出を両パスの入口で行い、そのフレームは両方スキップ。

実測(旧 --devsky 1278×684, 1/16 更新, 古い常駐プロセスを止めた後): 雲なし 1.9〜2.4ms / あり 2.9〜3.0ms → **雲 ≈ 1.0ms**。
内訳(CVar 切替の差分): フル解像度マーチ 4.6ms(=5.3ns/画素) → 1/16 で 0.29ms、NDF 生成(512²) ≈0.3ms → 生成器の入力(天候状態/Influence/進化時間 `r.cloud.ndfEvolutionStep`=0.1s 刻み)が変わったときだけ再生成(風はサンプル時スクロールなので NDF は静止)。既定では ≈13 フレームに 1 回 → 平均 0.02ms、雲影 ≈0.05ms、残り(再構成/合成/その他) ≈0.3ms。
ライトマーチの LOD 段階化 + alpha>0.3 軽量化後: 雲 ≈0.35ms(あり 2.57 / なし 2.22)、フル解像度マーチ 3.6ms(=4.1ns/画素 ≈ 資料の 3070 換算 3.9ns と同等)。
粗/細ステップ(2017)と太陽/天頂密度グリッド(2023 p123)を実装して計測(1278×684, 1/16, RTX 3070):
- 粗/細ステップ(`r.cloud.coarseStep` 3): 雲 0.72→0.91ms と**逆効果**。2022 型の空領域判定は NDF 2 read + LUT 2 read だけで安価なうえ、ヒット時の一歩戻りが増える。2017 が効いたのは粗フェーズでも 3D ノイズを読んでいたため。既定 1(無効)で残す。
- 密度グリッド(128×128×32 RG16F、2 スライス/フレーム=16 フレーム償却、ダブルバッファ、先頭 2 サンプルは明示): 1/16 で 0.72→0.79ms(差は計測ノイズ内)、フル解像度で 3.54→3.64ms。alpha>0.3 の軽量化と LOD 段階化で既にライトマーチが軽く、削減分と生成コストが相殺。ただし層上端(最大 4km)まで積分するので離れた雲の影(2023 p125)が出る品質利点があり、既定は有効(`r.cloud.sunGrid`)。
レビュー指摘(P1〜P3)対応(2026-09-04):
19. 太陽密度グリッドの各スライスがフレームごとの定数(太陽方向/風/NDF/層)で生成され 16 フレーム分が混在 → 周回開始時の定数スナップショットで全スライス生成、太陽が 2° 超/層が変わったら周回やり直し。
20. グリッドの太陽方向積分が 4km 打ち切り → 層上端まで(最大 20km、等比 16 ステップ)。
21. カメラカットで履歴が残る → 位置 50m/フレーム超 or 向き 30° 超で色/距離履歴を無効化(view state ごとに前カメラを記憶)。
22. 非担当画素の遮蔽/再投影がブロック代表レイの距離依存 → 画素ごとの代表距離履歴(R16F)を追加し、履歴距離で再投影と遮蔽判定(2022 p155 の attribute buffer 相当)。
23. `r.cloud.evolution` が効かない(CVar 適用前の値で進化) → 修正。
24. 風向の補間が 0/360 を跨ぐと逆回り → 最短弧補間。
25. cirrus 上下でライティング式が違う → 同一関数(4 サンプル自己遮蔽)に統一。
26. ノイズ MIP の箱フィルタが粗い MIP で 4³ 上限 → 16³ まで。風 wrap 周期を NDF/ノイズ/cirrus の公倍数(既定 240km)に。
計測(3 フレーム中央値): 雲あり 2.72ms / なし 1.77ms → 雲 ≈0.95ms(距離履歴と二重再投影で +0.25ms)。NDF 再生成フレームは +0.3ms のスパイク。
HFW 比較: 2022 資料は 480×270(1/16)→1080p を PS5 で 2ms、素の全画面 1080p が 16ms(=7.7ns/画素・PS5)。RTX 3070 は PS5 の約 2 倍なので、資料の画素単価は 3070 換算 ≈3.9ns/画素。本実装 5.3ns/画素は資料比 ≈1.35 倍。1080p・1/16 更新なら本実装 ≈0.7(マーチ)+0.45(固定) ≈1.2ms(3070) ≈ PS5 換算 2.4ms で、資料の 2ms と同程度。
`r.AutoExposure 0`(マニュアル露出)で比較すると空は青・雲は白で HFW の見え方に近い。自動露出は明るい雲に引かれて空が暗く写る(露出系の課題)。
27. 雲底が暗い(太陽直上でも底/頂 0.35、Nubis の見た目は 0.6〜0.75)。原因 2 つ: (a) ambient 色を `lerp(地面, 空, 0.3+0.7h)` で混ぜており、地面項(アルベド 0.25)が空より暗いので雲底が空色の 1/3 に落ちる。(b) 直射だけ lightEnergyScale=12 で持ち上げ、環境光は ×1 のままで相対的に弱い。修正: ambient 色 = 空 SH + 地面バウンス×(1-h)(加算のみ)、`ambientStrength` 1→3、`ambientOcclusionScale` 0.08→0.05。計測(r.AutoExposure 0、camera.set 0 2 0 0 15、8bit 平均): 底 40→82 / 頂 115→121、底/頂 0.35→0.68。
28. 地平線帯の 2x2 市松(位相平均 136〜147、`r.AA 0` で消失)。真因=エアリアルパースペクティブ LUT(32² フロクセル)が TAA ジッタ入り行列で組まれ、雲は 4x4 の各位相を別フレームで確定するため、位相ごとに別ジッタぶん LUT の地平線勾配がずれて履歴に固定されていた。雲のレイ行列を unjittered にしても変化なし(元々ジッタは LUT 経由)。修正=AP LUT を unjittered で生成(RenderPipeline `AddSkyAtmospherePasses`)。診断法=位相(x%4,y%4)別の平均輝度表+TAA パススルー/再投影恒等/深度 0/ジッタ定数の二分法。
29. 遠景の粒立ち: (a) ステップ足元 LOD `stepLodScale`(mip = log2(step/2texel)、距離 mip との差分をバイアス)、(b) 再構成の遠景フィルタ `farFilterStartKm/RangeKm/Strength`(担当画素の今サンプルを低解像度 3x3 平均へ寄せ、履歴重みを上げ、分散クリップを緩める)。地平線帯の隣接画素差 3.6→1.6(横)/14.7→7.7(縦)。
30. 多重散乱オクターブ `msOctaves`=3(`msAttenuation/Contribution/Eccentricity`=0.5): Σ b^k exp(-a^k od) HG(g c^k) を od=0 で 1 に正規化(薄い縁の露出は不変)。資料の ms_volume 項は併存。厚い雲の芯が明るく内部に階調。GPU フレーム 2.73→2.72ms(中立)。
31. **VolumetricCloudComponent 化(2026-09-04)**。UE と同じく雲はコンポーネント(`ZnEngine/Components/VolumetricCloudComponent.h`、1 ワールド 1 つ、置かなければ描かない)。経路 = component → `RenderSceneBinder::SyncVolumetricClouds` → `VolumetricCloudsFeature`(RenderScene 単一レコード、Revision 付き)→ `RenderPipeline::ApplySceneCloudParams` → `VolumetricCloudsPass::ApplySceneParams`(revision 変化時のみ取り込み、天候は weatherBlendSeconds で遷移)。`CloudWeatherState`/`VolumetricCloudsSettings` は `ZnRenderer/VolumetricCloudsFeature.h` へ公開移動。`r.cloud.*` は従来どおり <0 = 上書きなしのデバッグ上書き(既定値はコンポーネント側)。CVar のみ残るもの = resolutionDivisor / noiseSet / ndfEvolutionStep / sunGrid* / coarseStep / forceScene / r.VolumetricClouds(品質・デバッグ)。--devsky と MeshletPerfBenchmark は feature に既定パラメータを直接 Set。C# ラッパは generate-components.ps1 で再生成済(SchemaDump は `$LASTEXITCODE` 空で誤失敗するので手動実行)。**残**: Influence NDF のテクスチャアセット参照(TResourcePtr→SRV のブリッジ)は未。既存レベルは component を置かないと雲が出なくなる。
32. **見た目系 `r.cloud.*` を削除(2026-09-04)**。UE の r.VolumetricCloud.* が品質/デバッグだけであるのに合わせ、真実をコンポーネント 1 か所にした。残る CVar = `r.VolumetricClouds`(0/1/2〜4 デバッグ表示)、`r.cloud.resolutionDivisor`、`r.cloud.shadow`(0 = 強制無効)、`r.cloud.sunGrid/sunGridKm/sunGridSlices`、`r.cloud.coarseStep`、`r.cloud.noiseSet`、`r.cloud.ndfEvolutionStep`、`r.cloud.forceScene`。本ログの過去項目にある `r.cloud.ambient` 等の値は VolumetricCloudComponent の同名プロパティで読み替える(既定値は同一)。検証スクリプトで見た目を振る場合は devsky の既定 `VolumetricCloudsParams` を変えるか、レベルにコンポーネントを置く。
33. **ライティングを物理量へ(2026-09-04、three-geospatial 比較の 1 群)**。(a) 位相を 2 ローブ HG(前方 0.7 / 後方 −0.2、mix 0.5)にし、多重散乱オクターブごとに g を減衰(`CloudPhase(c, cos, atten)`)。2022 の主 HG 0.2 + 銀縁 max は廃止(順光/逆光の差が出ない)。(b) オクターブは正規化せず 6 段(od=0 で総和 ≈ 2)。これがかつての `lightEnergyScale`=12 の art 倍率を置き換え、既定 1 に。`ambientStrength` も 1。空は E/(4π) = SH/4 × (0.5+0.5h)、地面バウンスは放射輝度の 1/2。(c) 太陽の大気透過率を層の下端/上端で 2 回引き heightFraction で補間(夕方に雲頂が先に赤くなる)。direct は float3 で積分(`directRadiance`)。結果: 順光で雲全体が明るく、逆光で縁が光り、陰面に階調が残る。固定露出では以前の 1/2 の明るさになるので露出側で取る(devsky は地面が黒く測光が引かれるため `r.AutoExposure.Compensation 1.5` で写真的)。GPU 2.73→2.75ms(中立)。コンポーネントのプロパティ名: phaseG/silverIntensity/silverSpread → phaseForwardG/phaseBackwardG/phaseLobeMix、msOctaves 既定 6。C# ラッパ再生成済。
34. **TAA の空/雲の再投影(2026-09-05)**。`TaaResolve.slang` は depth==0 の画素を「前フレームと同位置」として履歴を引いていたため、カメラの回転で空側の中身(雲・太陽・地平線・ジオメトリ縁の履歴)が画面に貼り付いて残像になっていた。無限遠として視線方向だけを prevViewProj(w=0)で再投影する形に修正。雲は数 km 先なので無限遠扱いで十分。同日: エディタの Add Component に VolumetricCloudComponent が出なかった原因は `<Project>/Intermediate/Reflection/schema.json` が手動生成で古かったこと(09-04 18:01)。再生成し、`AppModule` にランタイム exe がスキーマより新しければ起動時に SchemaDump を回す処理を追加。
35. **地平線帯のブロックノイズ調査(2026-09-05)**。校正レベル(`/Game/Calibration/PL_Calibration`: 太陽 10 万 lux 仰角 48°・SkyAtmosphere・VolumetricCloud・Sponza メッシュ 1 個)を headless 生成して `--level` で撮影。(a) 再構成の遠景フィルタが低解像度 3x3 の**ブロック平均**だったため、担当画素がブロック内で同じ値に揃い 4 行単位の横縞になっていた → 低解像度テクスチャを画素位置で bilinear に引く形へ。画面外から現れた非担当画素のフォールバック(ブロック代表値)も bilinear に(カメラ回転の先端の 4x4 帯を除去)。(b) NDF(512²/16km = 31m テクセル)を mip 0 で点サンプルしていた → mip チェーン(6 段、2x2 箱、`CsCloudNdfDownsample`)を生成直後に作り、主マーチはステップ長に合わせた `CloudNdfLodForStep` で読む(定数 `ndfTexelKm` 追加)。残る地平線の細い横縞は resolutionDivisor 1(フルレゾ、再構成なし)でも同じで、層を斜めに横切るレイが遠距離の coverage パッチを行ごとに拾う構造由来(NDF 16km タイル/数 km 粒)。次の手は地平線帯の maxMarchKm 短縮 or stepCountHorizon 増(級数的ステップの最小 0.28km を詰める)。検証ツール: `camera.spin yawDegPerSec pitchDegPerSec [vx vy vz]`(連続回転/移動)、`--exec2/--exec2-frame`。TAA の空再投影修正後、回転/移動どちらも静止基準との差は 1〜2 階調で残像なし(スタンドアロン Profile)。エディタ側の残像は未再現。
36. **要件確定(2026-09-05)**: 飛んで雲の中に入らない。よって Skies(Vertical Profile)単系統で良く、資料の Envelope Method / Nubis³ ボクセル雲は導入しない。層内視点(実測: 近景の網目・GPU 7.7ms)は対象外。
37. **レビュー P1 2 件(2026-09-06、妥当と判定し修正)**。(a) 太陽/天頂密度グリッドは 32 スライスを 16 フレームで焼くが、NDF は同じ永続テクスチャを途中で再生成していたため 1 枚のグリッドに複数時点の天候/進化が混在し得た(進化刻み 0.1s ≈ 13 フレーム < 16 フレーム)。定数のスナップショットだけでは不足 → NDF の再生成をグリッドのサイクル境界(スライス 0)まで先送り(`EnsureNdf`)。(b) 非担当画素がジオメトリで遮蔽されると 0 色+ジオメトリ距離を雲履歴へ書き、物体が退いた後もその 0 履歴が『有効な雲履歴』として再投影され、担当になるまで最大 15 フレーム黒い穴/尾が残っていた → 遮蔽時は距離を負(遮蔽マーカー)で保存し、次フレームは履歴無効として低解像度 bilinear へフォールバック(`CloudTemporalResolve.slang`)。
38. **レビュー P2 3 件(2026-09-06)**。(4) 完成グリッドの鮮度: 償却(最大 2 周回分古い)は 2023 の設計どおりだが、条件変化時の再開が太陽 2°/層のみだった → 設定(feature revision)変更・カメラが原点から extent の 25% 超移動でも周回をやり直す。(5) 太陽方向の光学的深さ: 仰角 1.15° 未満で 0、かつ 20km 打ち切りだった → しきい値撤廃、上端シェル出口と下端シェル侵入の近い方まで(上限 60km、20 ステップ等比 1.25)。低太陽レベル(仰角 ≈3°)で雲底が暗く縁だけ暖色に光る妥当な絵を確認。(6) 雲履歴の無効化: 設定の即時変更で色/距離履歴を捨てる(`_historyInvalidatePending`、フレーム進行で解除)。カメラカット判定に FOV 変化(射影 y スケール 1% 超)を追加。位置 50m/向き 30° の独自判定は維持(エディタの正式なカット信号はランタイムへ来ないため)。検証レベル `/Game/Calibration/PL_CalibrationLowSun`(生成器に太陽方向引数を追加)。

## 6. 残課題

- NDF Editor 相当(手描き/ステンシル)と Influence NDF の実データ供給経路(現在は SRV 引数のみ)。
- 天候サイクル/地域ゾーン(ゲームプレイ層)。
- 再構成のアップスケールフィルタ、履歴無効化の条件、ジオメトリ輪郭のハロー。
- 雲影の実機目視、基準画像/GPU 内訳の計測基盤。
- 見た目チューニング(Alligator の定数、VP LUT の数値、lightEnergy)。
