# シャドウマップ・WorldPosition 調査

調査日: 2026-09-12。対象は E:/Zen の作業ツリー（既存の未コミット変更を含む）。

ユーザー報告: 通常の Lit 表示に縞状のアーティファクトがあり、通常のシャドウアクネより間隔が大きく見える。WorldPosition のデバッグ表示も不自然。Lit 表示であることはレビュー後の追加確認で判明した。提示されたレビューでは対象 GPU は RTX 3070 とされている。

## 結果

今回の Lit 表示の縞の原因は未特定。確認できた影のロジック不具合は③のカスケード境界フォールバックと④の受光面オクルージョン。どちらも条件付きで、今回の縞との因果は確認できていない。

①の `nonuniform` 指定欠落は別件の仕様適合性・移植性の問題として扱う。コンパイル結果は指定漏れの証拠であり、この GPU で縞が発生する証拠ではない。初版で「今回の縞の最有力」と評価した根拠は不足していたため、その順位付けを撤回する。

②の WorldPosition は意図した 1 m 周期表示の特性と、その見やすさの改善候補。整数座標の面で通常の丸め誤差を色差に増幅することは数値再現したが、座標復元の不具合を示すものではない。通常の Lit 表示ではこの式は使われないため、今回の縞の原因から外す。「エンジン不具合4件」という初版の分類も訂正する。

Engine の実装・設定には調査による変更を入れていない。検証用コピーと診断結果は [.codex-build/shadow-investigation-20260912](E:/Zen/.codex-build/shadow-investigation-20260912) に保存した。

## 1. 別件の仕様適合性・移植性: nonuniform 指定の欠落

該当箇所:

- [SceneLighting.slang:234](E:/Zen/Engine/Shaders/Private/ZnShaders/Shading/SceneLighting.slang:234): PCF 用 descriptor の生成・参照。
- [SceneLighting.slang:319](E:/Zen/Engine/Shaders/Private/ZnShaders/Shading/SceneLighting.slang:319): カスケードの深度読み取り。
- [SceneLighting.slang:385](E:/Zen/Engine/Shaders/Private/ZnShaders/Shading/SceneLighting.slang:385): 視深度による選択と、後続の画素ごとのディザ昇格。

同じ GPU 実行グループ内でも、画素の視深度・ディザ値によって選ぶカスケードが変わる。その結果 `shadowMapIndices[cascade]` が画素間で異なるが、descriptor は全レーンで共通と扱われる形で参照されている。

DirectX の仕様では、descriptor heap の添字が実行レーン間で異なる場合は非一様な参照であることを明示する必要があり、欠落時の結果は未定義となる。[Microsoft DirectX 仕様](https://microsoft.github.io/DirectX-Specs/d3d/HLSL_SM_6_6_DynamicResources.html)。Slang の `DescriptorHandle` も既定では動的に一様であると仮定され、参照直前に `nonuniform(handle)` を使う契約になっている。[Slang 公式ガイド](https://docs.shader-slang.org/en/latest/external/slang/docs/user-guide/03-convenience-features.html)。

### 確認した証拠

同梱 Slang 2026.5.2 で現行 DeferredLighting を HLSL / DXIL にコンパイルした。

- 現行 HLSL: `ResourceDescriptorHeap[((uint2)mapIndex).x]`。必要な指定がない。
- 現行 DXIL: 該当する `createHandleFromHeap` の `nonUniformIndex=false`。
- 実装を変更せず、検証用コピーだけで `nonuniform(handle)` を指定すると、HLSL に `NonUniformResourceIndex` が現れ、該当 DXIL フラグが `true` に変わった。

証拠: [現行 HLSL](E:/Zen/.codex-build/shadow-investigation-20260912/csm-current.hlsl:890)、[現行 DXIL](E:/Zen/.codex-build/shadow-investigation-20260912/csm-current.dxil.txt:2287)、[指定追加後 DXIL](E:/Zen/.codex-build/shadow-investigation-20260912/csm-fixed.dxil.txt:2287)。

実害の有無・模様は GPU・ドライバ・シェーダに依存し、現コンパイル結果だけから今回の縞の原因とは判断できない。「NVIDIA は常に安全」「AMD だけで起きる」「必ず点状になる」という保証も一次資料では確認できていない。仕様上の不正と実機の症状を分けて扱う。

修正方針は、影だけに限定せず、エンジン全体の実際に divergent な descriptor 参照を監査して必要な指定を付けること。PCF、カスケードの直接深度読み、ポイント影の面選択、画素ごとに異なるスポットライト、マテリアルやメッシュ経由の参照が対象になる。全 descriptor 変換へ機械的に付ける方針ではなく、wave 内で一様な参照は区別する。

## 2. 表示特性・改善候補: WorldPosition の frac が丸め誤差を強調する

該当箇所: [DebugView.slang:578](E:/Zen/Engine/Shaders/Private/Passes/DebugView.slang:578)。

現在の表示は `color = frac(worldPos)`。RGB が X/Y/Z に対応する 1 m 周期の色帯自体は意図された仕様。しかし整数の前後では色が不連続になるため、Y=0 の床や整数位置の壁は、十分小さい復元誤差でも強い色むらになる。

実際の `Matrix44.h` の射影・逆行列・ベクトル乗算をコンパイルし、カメラ (0,1,0)、前方 −Z、FOV 45°、16:9、near=0.1、1080p の Y=0 平面で確認した。

| 画面の行 | 復元した Y | 緑成分 frac(Y) |
| --- | ---: | ---: |
| 542 | −6.07073432×10⁻⁸ m | 0.99999994 |
| 543 | 0 m | 0 |

下半分 540 行中、負の誤差が108行、正の誤差が42行、ゼロが390行。最大座標誤差は約1.19×10⁻⁷ mに留まる。これは実際のCPU実装とfloat深度による数値再現であり、GPU画像での行番号・模様は演算融合やラスタ精度によって変わる。

[診断結果](E:/Zen/.codex-build/shadow-investigation-20260912/worldposition_numeric.txt)。

モード番号、深度入力、描画に使った ViewProjection の逆行列、列優先配置、UV の Y 反転は整合していた。デバッグ分岐ではジッタ・アップスケールも無効。この範囲では、座標復元の取り違えを示す根拠は見つかっていない。

見やすさを改善するなら `abs(frac(worldPos) - 0.5) * 2` のような連続した三角波が候補になる。これは可視化方式の変更であり、座標復元を修正するものではない。生の座標を確認する用途には、座標値の読み取りや範囲指定の表示が適している。今回の Lit 表示の縞には影響しない。

## 3. P2: カスケード境界の深度範囲外をフォールバックしない

該当箇所: [SceneLighting.slang:313](E:/Zen/Engine/Shaders/Private/ZnShaders/Shading/SceneLighting.slang:313)、[SceneLighting.slang:412](E:/Zen/Engine/Shaders/Private/ZnShaders/Shading/SceneLighting.slang:412)。

カスケード境界では一部の画素を次のカスケードへ切り替える。`SampleCascade` はXYまたはZがマップの範囲外なら「照らされている」を返すが、元のカスケードへ戻す処理はXYしか検査していない。次のカスケードのXY内にありZだけが外れる受光点では、本来の影を参照せずに明るくなる。境界の帯状の光漏れの候補。

フィット式と比較式の数値再現で確認した。解像度2048、normalBiasScale=1.5、casterMargin=30、FOV約60°の正方形ビュー、SDSM範囲[0.1,1.2⁸]、guardFar=60、光方向(0,−0.1,1)、法線(0,1,0)の場合、受光点(−2.16033,−2.16033,−3.77960)はカスケード2に属する。

- 法線バイアス後のカスケード2: clip.z≈0.923760で有効。
- 切替先のカスケード3: clip.z≈1.002535で範囲外だが、XYのcoverage≈0.058767なので復帰しない。
- この点の切替率は約5%。その画素は影の有無に関係なく明るくなる。

[再現スクリプト](E:/Zen/.codex-build/shadow-investigation-20260912/csm-z-repro.js)、[検証手順・詳細](E:/Zen/.codex-build/shadow-investigation-20260912/csm-evidence.md)。これは数式の再現であり実シーンのGPU画像比較ではない。修正方針は範囲内かどうかをXYZ全体で返し、Z範囲外でも元のカスケードへ戻すこと。最小変更として、Z範囲外で返すときに coverage を1以上にすれば既存のフォールバックが動く。発生条件の存在は確認できたが、実シーンでの頻度や今回の縞との一致は未確認。

## 4. P2: 受光面オクルージョンで移動物体の旧座標を使う

該当箇所: [MeshletCull.slang:533](E:/Zen/Engine/Shaders/Private/Passes/MeshletCull.slang:533)、[CascadedShadowRenderer.cpp:694](E:/Zen/Engine/Sources/Renderer/Private/Shadow/CascadedShadowRenderer.cpp:694)。

`r.Shadow.Meshlet.Occlusion=2` では今フレームのシーン深度から受光面 HZB を作るが、物体の判定位置は常に前フレームの変換を使っている。現在位置で見える床へ影を落とす物体でも、旧位置に受光面がなければ棄却される。単相処理のため救済されない。

発生条件は mode 2 に加え `r.Shadow.SDSM.Gpu=0`、SDSM無効、または正射影。既定の GPU フィット経路はこのオクルージョンを使用しないため、今回の既定設定の縞の主候補にはしない。

数値例: 半径0.2の物体がX=−4→4へ移動。現在位置での比較は `.38 > .8 = false` で描画すべきところ、旧位置の空の受光面を読み `.38 > 0 = true` となり影を除外する。受光面モードは現在座標・現在半径で判定し、前フレームの HZB を使う mode 1 は旧座標を維持する必要がある。

## 検証の範囲

既存 profile バイナリで以下を実行し、合計14件が成功した。フルビルド・全テストの実行ではない。

| 対象 | 結果 |
| --- | --- |
| ShadowCascadeFit* | CPUテスト7件成功 |
| MeshletVisBufferTest.*Shadow* | GPUテスト6件成功 |
| RenderPipelineBranch.* | GPUテスト1件成功（WorldPosition 分岐を含む） |

既存テストはカスケードの基本数学、描画パスの実行、静止した受光面、リソース宣言・出力寸法等を確認している。複数カスケードを同じ wave 内で選ぶ場合の画素値、整数面のWorldPositionの色、mode 2の移動物体は十分に検証していない。テスト合格だけでは上記の問題や表示特性は評価できない。今回の報告訂正では再実行していない。

追加監査候補として、VisBufferResolve の画素ごとに異なるメッシュ・頂点バッファの descriptor 参照にも非一様なアクセスがある。ただしこのresolveは深度を書かないため、それだけでWorldPositionデバッグ表示の深度破損と結び付けることはできない。

## Lit 表示の縞の次の切り分け

通常の Lit 表示であることは確認済み。同じカメラ・シーンで、設定を一つずつ変えて比較し、比較後は元の値に戻す。

1. `r.Shadow 0` で縞が消えるかを確認する。消えればこのスイッチが止める CSM / ローカル影に絞れる。消えなければ雲影、SSAO、法線・マテリアル等も含む別経路を調べる。
2. 影を有効に戻し、`r.Shadow.Visualize 1` で縞とカスケード境界の位置関係を確認する。
3. `r.Shadow.SDSM.Gpu 0` と通常値を比較してGPUフィット経路への依存を見る。この切り替えはCPUフィット・履歴等も変えるため、差が出ても単独の不具合の特定にはならない。

これらの実シーン比較結果はまだ得られていない。①〜④のどれかに原因を決め打ちせず、Lit の症状を説明できる証拠を集める。

