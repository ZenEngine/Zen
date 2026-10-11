# ライティング付きの半透明(Lit Translucency)

TranslucencyPass.md の T2(Forward+ lit)。glTF Feature Tests 段 3 の「Lit な半透明」。2026-10-02 起草。

## 1. 現状と問題
- cook 産の半透明 PS(`ForwardTranslucent.slang` `MeshMaterialForwardLitPixelStage`)は `baseColor × 拡散放射照度 + emissive`。
  拡散は `ForwardDiffuseIrradiance`(太陽 CSM + 雲影 + 環境光(GI ボリューム → 空 SH)+ クラスタのローカルライト。**wrap Lambert**・ローカルライトの影なし)。
- 欠けているもの: 鏡面(直接光の GGX・太陽円盤)、環境反射(空のプリフィルタ + 反射プローブ)、split-sum のエネルギー分割、
  GI プローブボリューム、ローカルライトの影、金属度・粗さ・法線マップ(ピンが無効表示)、両面、半透明の Unlit。
- 不透明と別の式で照らしているので、同じ素材を Opaque ↔ Translucent で切り替えると明るさ・色が変わる。

## 2. 決定

### 2.1 不透明と同じ式で照らす(共有の 1 関数 + 一致テスト)
- `ZnShaders.Shading.ForwardLighting` に **`ForwardSurfaceRadiance`** を足す。入力 = 位置・法線・視線・baseColor・metallic・roughness・
  マテリアル AO・画面位置(深度 / 画素)。出力 = 出射放射輝度(シーンカラーの空間・プリ露出込み)。中身は遅延ライティング
  (`DeferredLighting.slang`)の「既定シェーディングモデル」の経路と**同じ部品・同じ順序**:
  - 拡散の環境光: GI プローブボリューム(有効時)→ 空 SH(`SampleProbeVolumeAdaptive` / `EvaluateIrradianceSh`)。空可視率も同じ式。
  - 鏡面の環境光: 空のプリフィルタキューブ + 反射プローブ(`EvaluateAmbientIbl`。クラスタ index は画面位置から。**SSR は無し**)。
  - エネルギー分割: split-sum LUT(`ComputeIblEnergySplit`)・直接光の補償乗数(`SpecularEnergyCompensation`)。
  - 太陽: `AccumulateDirectLight`(CSM + 雲影 + 大気透過率 + 円盤の代表方向)。2 灯目以降の平行光も同じ。
  - ローカルライト: `ShadePointLight` / `ShadeSpotLight`(**影あり**・球面光源)。クラスタ(画面内)または全件。
  - 拡散は通常の Lambert(wrap なし)。
- **式を二重に持たない**: 遅延ライティングから次の 3 つを `SceneLighting.slang` の共有関数へ切り出し、遅延と forward の両方が呼ぶ
  (Codex 設計レビュー: 二重に持つと結線・処理の削除をテストで捕まえきれない)。
  - `EvaluateAmbientLighting`: 拡散の基底(GI ボリューム → 空 SH・空可視率)+ 空のプリフィルタ + 反射プローブ(+ SSR は遅延だけ渡す)
    + split-sum の分割と直接光の補償乗数。結果は構造体(クリアコートが中間値を使う)。
  - `EvaluateDirectionalLightRadiance`: 平行光 i の方向・影付き放射輝度(先頭 = 太陽の CSM・雲影・大気透過率)・肌用の厚み。
  - `AccumulateLocalLights`: ローカルライトのループ(クラスタ / 全件)。肌・植生・クリアコートは既定値の引数。
  forward 側に残るのは、これらと `AccumulateDirectLight` を並べる 20 行程度の組み立てだけ。肌・植生・クリアコート・SSR・SSAO・
  デバッグ表示の分岐は遅延だけ。
- 遅延との一致は GPU テストで固定する(§3)。
- 粒子(`ForwardDiffuseIrradiance`)はそのまま(拡散体の近似。粒ごとの照明のコスト前提)。

### 2.2 半透明 PS の出力
- 被覆率(glTF の alpha = coverage)の規約のまま: `rgb = (ForwardSurfaceRadiance + emissive) × opacity`、Translucent は `a = opacity`、
  Additive は `a = 0`(premultiplied の既存契約)。鏡面も opacity を掛ける(透明なガラスの映り込みを残す「透過」は glTF の
  KHR_materials_transmission = 対象外。必要になったら別モードで足す)。
- マテリアル AO(`evalAmbientOcclusion`)は環境光に掛ける(SSAO は無い = AO のみ)。
- 法線: `evalSurface` の `normalWS`(法線マップ込み)。両面(§2.4)の裏面は **`evalSurface` の前に `ctx.normalWS` を反転**する
  (G-Buffer の `MeshMaterialPixelStage` と同じ。後から全体を反転すると接線空間の x 成分の向きが G-Buffer と食い違う)。
- 幾何スペキュラ AA: G-Buffer と同じ `FilterRoughnessGeometric`(補間頂点法線の ddx/ddy・`gSpecularAaStrength`)を粗さに掛ける。

### 2.3 半透明の Unlit
- `MaterialShadingModel.Unlit` を Translucent / Additive でも有効にする(`IsUnlitActive` の条件を「G-Buffer に描くモード」から外す)。
  Unlit の半透明 PS は `emissive × opacity` だけ(ライトを読まない)。
- glTF の unlit + BLEND は「Base Color = 黒」の回避策をやめ、Shading Model = Unlit に統一する。

### 2.4 半透明の両面
- 経路全体を変える(どれか 1 つでも漏れると裏面が消えるか法線が反転しない):
  - cook: `SlangCompileResult.TwoSided` を半透明でも立てる(今は Opaque/Masked だけ)→ product flags bit0。
  - binding: `MaterialBindingCache` の半透明分岐で `binding.twoSided` を先に設定し、forward PSO(通常・鏡映)を twoSided 付きで作る。
  - PSO: `MaterialShaderCache` の TranslucentForward は twoSided なら cull None。
  - draw: `MeshFeature` の半透明 packet にも push の `gMaterialFlags`(bit0 = TwoSided)を入れる(今は設定前に continue している)。
  - 生成 PS: forward のエントリも `SV_IsFrontFace` を受けて渡す(G-Buffer と同じ。表固定の版は作らない)。
- 両面の半透明は前後の面の描画順が不定(1 回の draw で裏表が混ざる)。ソートは今と同じ物体単位で、面単位の正確さは非目標。

### 2.5 ランタイムの資源
- `TranslucentLightingInputs` に、遅延ライティングと同じ環境光の資源を足す: 空のプリフィルタキューブ・mip 数・split-sum LUT・
  反射プローブのバッファと数・クラスタの反射プローブリスト(RG の Read)・GI プローブボリュームの定数(`ProbeVolumeLightingParams`)。
  `GatherTranslucentLightingInputs` が `LightInputsProduct` / `ClusterGridProduct` / プローブボリュームから詰め、
  `FillTranslucentLightingConstants` が定数へ書く(無いものは無効値 = 今と同じ)。粒子の照明(`ForwardDiffuseIrradiance`)と髪の照明も同じ充填を通り、拡散の基底(`EvaluateAmbientDiffuseBase` = GI ボリューム → 空 SH)だけを読む(鏡面・反射プローブは読まない)。

### 2.6 エディタ
- `MaterialOutputNode.IsInputUsable`: Translucent / Additive でも Roughness / Metallic / Normal / Ambient Occlusion を有効表示。
  Unlit なら(G-Buffer モードと同じく)Emissive・Opacity(Translucent の Alpha)・Position Offset だけ。
- コンパイラ: 半透明でも AO ピンを lower(接続か既定値以外のとき)。Unlit の半透明は Base Color 等を lower しない(Alpha は残す)。

### 2.7 ついでに直す既存の規約違反
- `ForwardLighting.slang` の円周率リテラル → `Core.Math` の正典。`DeferredLighting.slang` の s2 静的サンプラの独自宣言 → `Scene.ZenMaterial` の正典。

### 2.8 対象外
- 半透明のクリアコート(glTF ClearCoatTest の Partial_Coating = 既知の差のまま)、屈折・透過、半透明への SSR、面単位のソート。

## 3. 検証
- GPU テスト(RendererTests・AnalyticLightingTest の枠): 同じ G-Buffer 入力(法線・粗さ・金属度・アルベドを画面全体で振る)を
  **遅延ライティング**と **`ForwardSurfaceRadiance` を呼ぶテスト用 PS** の両方で描き、画素ごとに一致すること。
  条件: 平行光 2 灯 / ポイント・スポット(全件ループ)/ 一様環境(空 SH + プリフィルタ + LUT)/ 反射プローブ / すべて同時。
  片方の組み立てだけ変えると落ちることを確認する。
- 資源の結線(gather / fill / Read 宣言)は、パイプライン全体を通す GPU テストで確認する: 同じ球を Opaque と Translucent(opacity 1)で
  描き、SSAO・SSR を切った条件で画素が一致すること(環境光・太陽・ローカルライトのどれかの結線が漏れると差が出る)。
- 半透明 Unlit: ライトを変えても出力が emissive × opacity のまま。
- C#: 半透明でピンが有効・Unlit の半透明の生成ソース(isUnlit)・glTF unlit + BLEND の写像。
- RenderCheck: gltf-feature-tests(AlphaBlendModeTest・ClearCoatTest・UnlitTest)を `Saved/GltfFeatureTests/04_lit_translucency/` に保存。
  Sponza 等の既存シナリオ(半透明あり)も通ること。

## 4. 実装状況(2026-10-02)
- 実装済み: §2 の全項目。共有部品 = `SceneLighting.slang` の `EvaluateAmbientLighting` / `EvaluateDirectionalLight` / `AccumulateLocalLights`
  (遅延 `DeferredLighting.slang` もこれを呼ぶ形へ置き換え。既存の解析テスト・クリアコート・肌・植生のテストは不変で通過)。
  forward = `ForwardLighting.slang` `ForwardSurfaceRadiance`、半透明 PS = `ForwardTranslucent.slang` `MeshMaterialForwardLitPixelStage`。
- メッシュの全ピクセル段(G-Buffer・シャドウ・半透明)の SurfaceContext 組み立てを `Material.slang` の `MeshSurfaceContext` 1 つに統合
  (使われていなかった `MeshMaterialSurface` / `MeshMaterialForwardPixelStage` は削除)。
- テスト:
  - `AnalyticLightingTest.ForwardSurfaceMatchesDeferredLighting`(平行光 2 灯 / ポイント + スポット / 一様環境 / 全部 × 誘電体・金属)。
    forward の環境光の組み立てを 1 か所変えると落ちることを確認。
  - `LitTranslucencyPipeline.TranslucentOpacityOneMatchesOpaque`(フル RenderPipeline・太陽の CSM + クラスタのポイントライト):
    Opaque と Translucent(opacity 1)の最終画像の差が最大 1 階調。forward のローカルライトを外すと 68 階調ずれて落ちることを確認。
  - C#: 半透明でピン有効・半透明の Unlit / 両面 / AO の生成・forward PS の DXIL コンパイル・glTF unlit + BLEND。
  - パイプライン全体のテストは一様な環境キューブ(空 SH・プリフィルタ・EnvBRDF LUT)を含み、値域外のマテリアル(baseColor > 1 / < 0・
    metallic / roughness > 1)も比べる。forward も G-Buffer と同じ値域(baseColor・metallic・roughness を [0,1]、emissive の負値を 0)。
    環境の結線を外すと 30 階調、値域のクランプを外すと 205 階調ずれて落ちることを確認。
- 未確認: 反射プローブ・GI ボリュームの結線(パイプライン全体のテストに入っていない。共有関数なので式は遅延と同じ)と実機目視。
