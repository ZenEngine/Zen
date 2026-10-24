# マテリアルの既定テクスチャ

マテリアルのテクスチャ欄が実テクスチャを持てない間(未指定・読み込み中・未解決)に何を結線するか。

## 1. 問題(2026-09-30 まで)
- パラメータブロックのテクスチャ欄は、未指定・読み込み中(表示待ち)・未解決のあいだ `0xFFFFFFFF` のまま GPU へ渡っていた。
- 生成マテリアルの `sampleBindless2D*`(`ZnShaders/Scene/ZenMaterial.slang`)はガードせずサンプルするので、範囲外の bindless 参照
  (SRV 0xFFFFFF + サンプラ 255)= 未定義動作。GPU-based validation では「未初期化ディスクリプタ(サンプラ 255)」の ERROR。
- 起動直後の読み込み中にも起きる(未解決の資産に限らない)。

## 2. 調査(他エンジンの扱い)
- 型付きの既定: Texture Sample ノードがサンプラ型(Color / Normal / Masks …)を持ち、型ごとの既定テクスチャ(法線は平ら)を使う。
  ストリーミング中も低 mip を常駐させ「無い」状態をシェーダに見せない(UE)。
- シェーダのプロパティ宣言に既定値(`white` / `black` / `gray` / `bump` = (0.5,0.5,1))を書き、未割り当てはそれ(Unity)。
- `None` は 1x1 白の `FallbackImage`(乗算で無変化)。StandardMaterial は法線マップ無しならサンプル自体を省く。
  読み込み中はマテリアルの準備を `RetryNextUpdate` で先送り = 描かない(Bevy)。欠落を目立つ色で示したいという議論(Bevy #4637)。
- 実行時生成の「システム画像」を配り、マテリアルはスロットごとに `useTexture` のシェーダオプションでサンプルを省く(O3DE)。

共通点: **シェーダへ無効 index を渡さない**。既定値は**スロットの意味**で決まる(法線に色の既定を入れると陰影が壊れる)。
読み込み中と欠落は分けて扱う。

## 3. 決定
- **エンジンの既定テクスチャ**(`RenderTextureSystem::DefaultTexture`。1x1 RGBA8 リニア。構築時に作り常駐):
  `Gray` (0.5,0.5,0.5,1) / `FlatNormal` (0.5,0.5,1,1) / `Magenta` (1,0,1,1)。
- **欄の役割を cook で確定**: `MaterialProductTexture::kind`(`MaterialTextureKind`: 0=Color / 1=Linear / 2=Normal)。
  Texture Sample ノードの `SamplerKind`(Auto / Color / Linear / Normal)。Auto はコンパイラがノードグラフで決める:
  Output.Normal から上流へたどって届くサンプル = Normal、それ以外 = Color。明示指定が優先。関数ノードの内側は見ない。
  FBX / glTF 取り込みのグラフは役割を明示する(Albedo = Color / Normal / Roughness・Metallic = Linear)。
- **結線(`MaterialBindingCache::PatchBlock`)が 0xFFFFFFFF を書かない**:

  | 状態 | Color | Linear | Normal |
  |---|---|---|---|
  | 読み込み中(表示待ち) | Gray | Gray | FlatNormal |
  | 未指定・未解決・読み込み失敗(欠落) | **Magenta**(Retail は Gray) | Gray | FlatNormal |

  欠落は既存の警告ログ(`テクスチャ未解決`)も出る = RenderCheck はログで失敗にする。
  非 Retail ではブロックに無効参照が残らないことを Assert。既定テクスチャはストリーミングの要求先に積まない。
- **キューブ欄(TextureCube Sample ノード。2026-10-09)**: `MaterialProductTexture::dimension`(`MaterialTextureDimension`: 0 = 2D / 1 = Cube)。
  キューブ欄にはキューブの既定(`GrayCube` / `MagentaCube`。1x1 × 6 面 RGBA16F)を結線する(2D の既定を渡すとシェーダが
  `TextureCube` として誤った型の SRV を読む)。法線のキューブは無い(Normal 指定でも灰)。キューブは全 mip を同期で常駐させ
  (`TextureResidency::EnsureCube`)、ストリーミングの要求先に積まない。未ロードは読み込みを要求して既定で描き、キューブの Ready で
  引き直す(`RenderSceneBinder` がキューブの Ready でも `OnTextureStateChanged` を呼ぶ)。サンプラは override が無ければクランプ。
  マテリアルインスタンスの上書きは未対応(パラメータ種別 `textureCube` = 2D の上書きの対象に混ざらない)。
- 読み込み中は描かない(先送り)方式は採らない: ポップインが出るうえ、表示待ちの間も影・深度が欠ける。
- シェーダには分岐を入れない(暗黙微分が分岐内で未定義になる・全サンプルに比較が乗る)。

## 4. 互換
- product のレイアウトが変わる(ProductVersion が変わる)ので旧 cooked マテリアルは読めない → 再 cook(`zen cook <level> --runtime --closure`)。
- 旧いマテリアル資産(ノードに SamplerKind が無い)は Auto = 推定で入る(移行処理なし)。

## 5. 検証
- C#: `MaterialCompilerTests.TextureSample_AutoKind_*` / `TextureSample_ExplicitKind_OverridesInference`、golden(`MaterialProductGoldenTests`
  と C++ `MaterialProductBlobTest` で kind の wire 値を往復)。
- 実機: `Zen-Entry --gpuvalidation` で Sponza を描き、未初期化ディスクリプタの ERROR が出ないこと(2026-09-30 確認)。
