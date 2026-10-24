# Volumetric Fog(froxel 型 統一ボリューメトリック)設計 — M1

真実(実装済みの契約)。近〜中距離(既定 0〜500m)の大気散乱をカメラ錐台に沿ったボクセル格子(froxel)で統一的に扱い、
太陽の影(CSM + 雲影)による**光芒**、ローカルライト(クラスタリスト)の散乱、高さフォグ、局所フォグボリュームを
1 つの解で描く。遠景(500m 以遠)は既存のスカイ大気パースペクティブ LUT が受け持ち、境界で連続にする。

## 0. 参照(設計の根拠)
- B. Wronski, "Volumetric Fog: Unified Compute Shader-Based Solution to Atmospheric Scattering", SIGGRAPH 2014
  (Assassin's Creed 4)。froxel 格子 + material/lighting 注入 + 積分の 3 段構成の原型。
  https://bartwronski.com/wp-content/uploads/2014/08/bwronski_volumetric_fog_siggraph2014.pdf
  (GDC 2014 版 https://bartwronski.com/wp-content/uploads/2014/03/ac4_gdc.pdf)
- S. Hillaire, "Physically-based & Unified Volumetric Rendering in Frostbite", SIGGRAPH 2015。
  物理単位(散乱/吸収係数・アルベド・位相関数)、エネルギー保存の解析積分、時間再投影、ローカルボリューム。
  https://www.ea.com/frostbite/news/physically-based-unified-volumetric-rendering-in-frostbite
- F. Bauer, "Creating the Atmospheric World of Red Dead Redemption 2: A Complete and Integrated Solution",
  SIGGRAPH 2019 Advances in Real-Time Rendering。近距離 froxel と遠距離レイマーチの統合、空の環境光との整合。
  https://advances.realtimerendering.com/s2019/index.htm

## 1. 固定仕様
- **格子**: 幅/8 × 高さ/8 × 64 スライス(1080p で 240×135×64 ≈ 2.1M froxel)。深度分布は指数
  `z(s) = near · (far/near)^(s/N)`(near = カメラ near、far = `maxDistance`)。フレームごとにスライス内オフセットを
  ジッタ(Halton)し、時間再投影で均す。
- **単位**(Frostbite 準拠): 密度 = 消散係数 σt [1/m]、散乱係数 σs = σt · albedo、位相関数 = Henyey-Greenstein(g)。
  1 froxel の放射輝度 `L = σs · Σ_lights (visibility · phase · radiance) + σs · ambient`。
- **テクスチャ**(RGBA16F ×3。履歴だけ永続、他はトランジェント):
  - `FogMaterial`: rgb = σs、a = σt(注入)
  - `FogScattering`(ping-pong 永続 = 時間再投影の履歴): rgb = L(in-scatter)、a = σt
  - `FogIntegrated`(永続 = 水パス等が bindless で読む): rgb = 視点までの累積 in-scatter、a = 透過率 T
- **パス**(全て CS。`Passes/VolumetricFog.slang`):
  1. `CsFogInject`: froxel 中心(ジッタ込み)のワールド位置で密度を評価。
     `σt = globalDensity · exp(−heightFalloff · (y − baseHeight))`(高さフォグ)+ Σ 局所ボリューム(箱。境界フェード)
     × オプションの 3D ノイズ(風で移流)。出力 = FogMaterial。
  2. `CsFogScatter`: 太陽(`ComputeSunShadow` = 不透明と同じ CSM + SDSM フィット、× `SampleCloudShadow`、× 大気透過率)
     × HG(g)、環境光(立体角平均の放射輝度 × 等方位相。GI ボリューム内は `SampleProbeVolumeIsotropic` でその場の照度場、範囲外・無効プローブは空 SH の `IsotropicRadianceSh` へ連続に移る)、ローカルライト(`ComputeClusterIndex` で froxel の属する
     クラスタのリストを走査。距離減衰 × 円錐 × 影 × HG)。**時間再投影**: froxel 中心を `prevViewProj` で前フレームへ
     戻し、履歴を trilinear で読んで 0.9 ブレンド(画面外・深度範囲外は棄却)。出力 = FogScattering。
  3. `CsFogIntegrate`: xy 列ごとに z を前から後ろへ走査。スライス長 d、σt、L から Frostbite の解析積分
     `S = L · (1 − e^{−σt d}) / σt`(σt→0 で L·d)、`accum += T · S`、`T *= e^{−σt d}`。出力 = FogIntegrated。
- **合成**: `PsFogComposite`(フルスクリーン。スカイ/雲の後・水パスの前): 不透明/スカイのピクセルで
  `color = color · T + accum`。空(深度 0)は最終境界。
- **積分済みボリュームの読み方(契約。2026-10-02)**: 書き手は `integrated[s]` = **境界 s+1(スライス s の終端)まで**の累積。
  視線距離 → 境界座標 b ∈ [0, N](`b = N · log(z/near) / log(far/near)`)、読むテクセル座標は `(b − 0.5) / N`、
  b < 1(スライス 0 の途中)は霧なし(0, T=1)と `integrated[0]` の線形補間。スライス座標 b/N のまま読むと半スライス奥の値になり、
  霧の手前の面にも 1 枚分の霧が乗る(2026-10-02 修正)。**読み手(合成・水・デバッグ表示)はすべて正典モジュール
  `ZnShaders.Shading.VolumetricFogVolume` の `SampleIntegratedFog` を通す**(写像を各所で書き直さない)。
  水パス/半透明は `FogIntegrated` の永続 SRV をヘッダ経由で読み、自分の深度で同じ関数を使う。
  検証: `VolumetricFogVolume.SamplingAtSliceBoundaryReturnsAccumulationUpToThatBoundary`(境界 b でちょうど b が返る)。
- **遠景との接続**: `maxDistance` 以遠は従来どおりスカイの aerial perspective LUT。froxel 側は最終スライスで
  `T` を 1 に向けてフェードせず、そのまま aerial perspective を上に重ねる(両者は別の距離帯を受け持つので二重計上しない:
  aerial perspective の開始距離を `maxDistance` に合わせる)。
- **Debug**: `r.Fog.DebugView`(0 通常 / 1 = 透過率 / 2 = in-scatter / 3 = 密度スライス)。

## 2. 結線
- `VolumetricFogComponent`(1 世界 1 個。`_density`(σt 1/m。既定 0.02)/ `_albedo`(0.9)/ `_anisotropy`(0.3)/
  `_baseHeight` / `_heightFalloff`(1/m)/ `_maxDistance`(500m)/ `_sunScale` / `_ambientScale` / `_noiseScale`/`_noiseStrength`/
  `_windXZ` / `_temporalBlend`(0.9))→ `RenderSceneBinder::SyncVolumetricFog` → `VolumetricFogFeature`(単一レコード)。
- `FogVolumeComponent`(局所。箱 = entity transform の OBB。`_density` / `_albedo` / `_falloff`(縁のフェード幅 m)。
  最大 16 個)→ `VolumetricFogFeature::SetVolumes`。
- `RenderPipeline::AddVolumetricFogPasses`(`AddSkyAndCloudPasses` の直後・`AddVelocityPass` の前)。
  cvar `r.Fog`(0/1)/ `r.Fog.DebugView`。履歴は viewport(pipeline)ごとの永続テクスチャ(雲の履歴と同じ流儀)。

## 3. 検証
- `Zen-RendererTests.exe --gtest_filter=VolumetricFog*`: 均一密度・ライト無し・環境光 1 で、積分の透過率が
  `exp(−σt·距離)` と一致(解析値)、in-scatter が `albedo·(1−T)` と一致(エネルギー保存)。時間再投影 2 フレームで発散しない。
- 実機: `r.Fog 1` + DirectionalLight + 遮蔽物 → 光芒(影の筋)。ポイントライトの周囲の散乱球。`r.Fog.DebugView 1/2`。
