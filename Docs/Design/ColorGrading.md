# カラーグレーディング・ビネット・色収差

ポストプロセスの効果を 3 つ足す。カラーグレーディングは DaVinci Resolve のカラーページ(Primaries)の操作を手本にする。
置き場と合成は既存のポストプロセスの仕組み(`Docs/Design/PostProcessRegistry.md` / `PostProcessVolume.md`)に乗せる。

## 1. 目的と範囲

| 効果 | 今回 | 後続 |
|---|---|---|
| カラーグレーディング | ホワイトバランス(色温度・ティント)、Primaries のホイール 4 つ(Lift / Gamma / Gain / Offset。色 + 明るさ)、コントラスト・ピボット、彩度、色相 | Log ホイール(Shadow / Midtone / Highlight + Low / High Range)、カーブ(Custom / Hue vs Hue …)、LUT の読み込み |
| ビネット | 強さ・大きさ・ぼかし・丸さ | 色付き |
| 色収差 | 強さ・効き始めの半径 | レンズの歪曲 |

- エディタ: Lift / Gamma / Gain / Offset はカラーホイール(Resolve と同じく、円の中の点 = 色の向きと強さ、下の横棒 = 明るさ、数値欄)で編集する(§6)。
- Resolve の内部の式は公開されていない。**操作の意味(どの明るさに効くか・どこが固定されるか)を揃えた独自の式**にする(§4)。

## 2. 掛ける場所

トーンマップのパス(`ZnShaders/PostProcess/Tonemap.slang` の PsTonemap / PsTonemapHdr)の中、露出の後・トーンマップの前。

```
シーン(Rec.709 リニア。Upscale 後の出力解像度)
 → 色収差(シーンを読む位置を色ごとにずらす)
 → 露出(全体 + ローカル露出)
 → カラーグレーディング(§4。AP1 リニア → ACEScct → Primaries → AP1 リニア → Rec.709 リニア)
 → ビネット(リニアで掛ける)
 → トーンマップ(ACES 2.0 / GT / UCS)→ 表示
    SDR: → sRGB 符号化 → 画面フェード → 出力のディザ(HdrOutput.md §12)→ FinalColor(8 / 10 bit)
```

- シーン参照(トーンマップ前)で掛けるので、SDR と HDR 表示で同じグレードが同じ意味を持つ(Resolve のカラーマネージドの作業と同じ考え方。
  タイムラインの色空間 = 対数の作業空間でグレードし、出力変換は最後)。
- 対数の作業空間は ACEScct(AP1 原色)。18% グレー → 0.4136、リニア 1.0 → 0.5548。Lift / Gamma / Gain はこの値の 0〜1 を「黒〜白」とみなす。
- 何も変えていない(既定値)ときは計算を飛ばす(グレードは定数の印 enabled = 0、ビネット・色収差は強さ 0 で早期に戻る。シーンも従来どおり 1:1 で読む)。

## 3. 設定(Params)と入れ物(Effect)

1 効果 1 Params / 1 コンポーネント(既存の形式 = `PostProcessParamsCommon.h`。各項目に `override_<名前>`、`BlendOverridden` は手書き)。

| Params(Renderer) | Effect(RenderIntegration) | 項目 |
|---|---|---|
| `ColorGradingParams` | `ColorGradingEffect`(Rendering/Post Process/Color Grading) | temperature(K。6500 = そのまま)・tint(-100〜100)・lift / gamma / gain / offset(`Vector4f` = (r, g, b, master) + 属性 `ColorGradingMode`。既定 0 / 0 / 1 / 0。gain だけ掛け算なので既定 (1, 1, 1, 1))・contrast(既定 1)・pivot(既定 0.4136)・saturation(既定 1)・hue(度。既定 0) |
| `VignetteParams` | `VignetteEffect` | intensity(0〜1。既定 0)・size(暗くなり始める半径。既定 0.5)・feather(ぼかし幅。既定 0.5)・roundness(0 = 画面の縦横比に沿う / 1 = 真円。既定 1) |
| `ChromaticAberrationParams` | `ChromaticAberrationEffect` | intensity(画面の隅でのずれ。画面の幅に対する割合。0〜0.05。既定 0)・startOffset(効き始めの半径。0〜1。既定 0) |

- 補間: 値は線形。ホイール(`Vector4f`)は成分ごとに線形。色温度は逆数(mired)空間で混ぜる(色温度の見た目の変化は逆数に比例する)。
- ボリュームの合成で重ねるので、ホイールの値は「その層が主張する値」(加算の積み重ねではない。Resolve のノードの直列とは違う)。

## 4. 式

ここで x は ACEScct の値(成分ごと)。ホイールの値は w = (r, g, b, m)。チャンネル c の実効値は
lift_c = w.c + w.m、gamma_c = w.c + w.m、gain_c = w.c × w.m(gain だけ掛け算。既定 (1,1,1,1))、offset_c = w.c + w.m。

1. ホワイトバランス(リニア AP1): 色温度から**黒体の軌跡**(Krystek 1985 の有理式近似。1000〜15000 K)で白の CIE 1960 uv を求め、
   ティントは軌跡の接線に直交する向き(正 = v が増える = 緑側)へ Δuv = tint / 100 × 0.02 ずらす。基準の白も同じ式の 6500 K・ティント 0 で求め、
   Bradford の錐体応答で「その白 → 基準の白」に揃える行列を CPU で作る(定数 3×3)。6500 K・ティント 0 は単位行列(厳密に)。
   基準の白は D65 そのものではない(黒体 6500 K と D65 の色度の差は小さく、基準を同じ式にすることで既定値を単位行列にしている)。
2. ACEScct へ符号化。
3. Offset: x += offset_c(全体を平行移動。Resolve の Offset = 印画の光量と同じ意味)。
4. Lift: x = x + lift_c × (1 − x)(白 = 1 を固定して黒側を動かす)。
5. Gain: x = x × gain_c(黒 = 0 を固定して白側を動かす)。
6. Gamma: x = x^(2^(−gamma_c))(0 と 1 を固定して中間を動かす。gamma_c > 0 で明るく)。0 未満は符号を保って同じ式。
7. コントラスト: x = (x − pivot) × contrast + pivot。
8. 彩度・色相: ACEScct の値で、輝度(AP1 の Y の重み)を軸に色差を saturation 倍し、hue 度だけ回す。
9. ACEScct から AP1 リニアへ戻し、Rec.709 リニアへ。

- 3〜7 の順は Resolve の Primaries の見た目(Offset で全体、Lift / Gain で両端、Gamma で中間)に合わせた。
- ホイールの値の範囲(エディタ): lift / gamma / offset = −1〜1、gain = 0〜4(明るさの欄は 0〜4)。範囲外は Sanitized で寄せる。

### ビネット
画面中心からの距離 d(縦横比を roundness で補正。roundness 1 = 真円)。係数 = 1 − intensity × smoothstep(size, size + feather, d)。
リニアの色に掛ける(トーンマップの前 = 明るい光源は暗くなっても飽和する。レンズの周辺減光と同じ)。

### 色収差
画面中心から外向きの方向に、R を外へ・B を内へずらして読む(G はそのまま)。ずれ = intensity × 画面の幅 × smoothstep(startOffset, 1, r)
(r = 中心 0・隅 1)。読みは双線形(出力と同寸の 1:1 Load を、ずらすときだけサンプラで読む)。

## 5. 定数

`TonemapPassConstants` に `ColorGradeConstants`(行列 3×3・ホイール 4 本 × float4・contrast / pivot / saturation / hue の cos・sin・
有効の印)と、ビネット・色収差の定数を足す。CPU で Params から作る(`ColorGradeMath.h`。テストは CPU の参照と GPU を比べる)。

## 6. エディタ: カラーホイール

- **値は汎用の `Vector4f`、エディタは属性で選ぶ**(値の型をエディタの都合で増やさない。UE も `FVector4` + メタデータ `ColorGradingMode` で
  詳細パネルのカスタマイズがホイールを出す形)。C++: `ZNPROPERTY(EditCondition = override_gain, ColorGradingMode = Gain) Vector4f gain{ 1, 1, 1, 1 };`
- 属性の経路(エディタ向けの属性 = ランタイムは参照しない):
  - HeaderTool(`HeaderParser.EditorMetaKeys`)が許したキーと値だけを受ける。`ColorGradingMode` は Lift / Gamma / Gain / Offset、`Vector4f` にだけ付けられる
    (それ以外は生成時エラー)。生成コードは `ZEN_REFLECT_FIELD_EDITOR_META(name, u8"Key", u8"Value", ...)`。
  - `ReflectedField::editorMeta`(キーと値の交互の並び)→ SchemaDump の `"meta": { キー: 値 }` → `ReflectionSchemaLoader` が `Property.Meta` へ。
  - 詳細パネル(`PropertyEditorRegistry`)は `GetMeta("ColorGradingMode")` があり子が 4 つの項目にホイールを出す(属性の無い `Vector4f` は従来の数値の欄)。
  - 属性を足すときは `EditorMetaKeys` に足すだけ(TypeInfo / SchemaDump / ローダは汎用)。
- `Vector4f` の型情報(非侵入リフレクション)を Core に登録した(`ReflectionCoreType.cpp`。`Vector3f` と同じ形)。
- 見た目と操作(Resolve の Primaries に倣う):
  - 円(`HsvWheel` を流用。0° = 赤 = 右・反時計回り)の中の点 = rgb の**偏り**(rgb − 中立から平均を除いた成分)の色相と大きさ。
    半径 1 = 偏りの幅(最大 − 最小)が 0.25(Gain は 0.5)。点の操作は偏りの平均(全体の明るさ)を変えない。対応は `ColorWheelMapping`。
  - 下の欄 = Y(master)と R / G / B の数値(スクラブ・ステップ・入力)。
  - 点のダブルクリック = rgb を中立へ(master はそのまま)。
  - 中立は `ColorGradingMode = Gain` だけ 1(掛け算)、他は 0。4 成分は宣言順に r / g / b / master として読む。
- 点のドラッグ・数値のスクラブは 1 ジェスチャ = Undo 1 件(Begin / EndLiveEdit)。4 成分は 1 回の Set で書く。外からの変更は編集中でなければ再表示。
- テスト: `ZenEditor.Tests/ColorWheelMappingTests`(往復・平均の保持・中立)、`ZenEditor.Tests/EditorMetaSchemaTests`(schema の "meta" → Property.Meta)、
  `ZenEditor.UITests/ColorWheelEditorTests`(ドラッグで偏りだけ変わり Undo 1 件・数値欄が点へ映る・ダブルクリックで中立・Gain の中立・ドラッグ中に外されても
  Undo が閉じる・属性の無い Vector4f はホイールを出さない)、`AssetTests/HeaderToolEditorMetaTest`(生成コード・不正な値と型の拒否)、
  `RendererTests/ColorGrade.WheelFieldsCarryTheColorGradingModeAttribute`(実際の型情報)。

## 7. テスト
- RendererTests(GPU): 既定値ではトーンマップの出力が ACES 2.0 の CPU 参照と従来の許容(±2/255)で一致する(変更前のシェーダとの 1 bit 一致は測れない)。Lift で黒が上がり白は動かない・Gain で白が上がり黒は動かない・
  Gamma で 18% だけ動く・Offset で全体が動く、を CPU の参照式(`ColorGradeMath.h`)と比べる。ホワイトバランス 6500 K は単位行列、
  低い色温度で青く(白をその色温度の光として補正する)なる。ビネットで隅だけ暗くなる・中心は変わらない。色収差で隅の白い点の R と B が逆向きにずれる。
- Params: `BlendOverridden` の各項目(フラグの無い項目は動かない・Vector4 は成分ごと・色温度は逆数空間)、`Sanitized`。
- エディタ: ホイールの VM(点の位置 ↔ rgb、明るさの棒 ↔ m、リセット)を UITests で。
- わざと壊すと落ちることを確かめる。

## 8. 段取り
| 段 | 内容 | 状態 |
|---|---|---|
| G1 | Params / Effect 3 つ・CPU の式・トーンマップへの組み込み・GPU テスト | 済み(2026-10-09) |
| G2 | エディタのカラーホイール | 済み(2026-10-09) |
| G3 | Log ホイール・カーブ・LUT の読み込み | 未 |

### 実装状況(2026-10-09)
- Renderer: `PostProcess/ColorGradingParams.h` / `VignetteParams.h` / `ChromaticAberrationParams.h` / `ColorGradeMath.h`(CPU の式・定数)、
  組み込みの登録(`PostProcessRegistry.cpp`)、`TonemapPass` の `TonemapLook`、`TonemapNode` が view の解決済みポストプロセスから渡す。
- シェーダ: `ZnShaders/PostProcess/ColorGrade.slang`(グレード・ビネット・色収差のずらし)、`Tonemap.slang` が露出の後に掛ける。
- RenderIntegration: `ColorGradingEffect` / `VignetteEffect` / `ChromaticAberrationEffect`(Add Component の Rendering/Post Process)。
  トーンマップの演算子の選択は別の Effect(`TonemapEffect` / `TonemapParams`。HdrOutput.md §4)。
- テスト: `RendererTests/ColorGradeTest`(式の意味・合成)、`TonemapLookGpuTest`(既定で変わらない・グレードが CPU の参照と ±2/255 以内 = 実測の最大は 1/255・
  ビネット・色収差(正方形と横長の斜め))。それぞれ実装を壊すと落ちることを確かめた。
- 未確認: エディタで Effect を置いて実際のシーンで見た目を確かめること(目視)。
