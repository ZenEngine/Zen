レビュー実行日: 2026年10月5日。Claude Code CLI に `--model fable` を指定し、読み取り専用で取得したレビュー。以下はモデルのレビュー原文であり、指摘と修正案の採否は未確定。ビルド・実機検証は実施していない。対象計画書は変更していない。

# `DynamicGlobalIlluminationPlan.md` レビュー

実装(`GiProbeVolume.{h,cpp}` / `ProbeBake.slang` / `DeferredCommon.slang` / `SceneLighting.slang` / `RayTracingNode.cpp` / `RenderPipeline.cpp` / `EngineLoop.cpp` / `WaterAmbientTest.cpp` 等)と `RayTracing.md` / `RenderCheck.md` / `RenderPipeline.md` / `LitTranslucency.md` / `Ocean.md` / `GBufferEmissiveAoUnlit.md` を読んで照合した。重大度順。**[必須]** = 計画のままだと M2/M3 が破綻または完了条件を満たせない、**[改善]** = 計画に足すと手戻りが減る。

---

## 1. [必須] ベイクシェーダの構造が「32/64/128 レイ」に到達できない

- **条件**: M2「候補として 32/64/128 レイ程度を比較」を、現行 `CsProbeVolumeBake` の定数変更で行おうとする。
- **問題**: 最小レイ数は 256。`kThreads = 256` 固定で総レイ数 = `256 × raysPerThread`(`raysPerThread ≥ 1`)。SH のツリー縮約(256 スレッド前提)と深度モーメント書き出し(スレッド 0..63 が 64 テクセルを書く)もスレッド数に結びついているため、1 グループ = 1 プローブの形を崩さずにレイ数だけ下げられない。加えて thread0 が代表で virtual offset の 14 レイを直列に撃ち、他 255 スレッドが barrier で待つ(64 レイ時には 14/64 ≈ 22% の追加コストと直列遅延)。
- **根拠**: `Engine/Shaders/Private/Passes/ProbeBake.slang:72`(kThreads)、`:253`(totalRays)、`:259-272`(thread0 の offset 探索と barrier)、`:368-379`(縮約)、`:405-416`(モーメント書き出し)、`:421-423`(numthreads)。`GiProbeVolume.cpp:458`(raysPerThread=64)、`:501`(1 グループ = 1 プローブ)。
- **修正案**: M2 のタスクに「ベイクカーネルの再構成」を明記する。例: 1 スレッド 1 レイで 1 グループ = 複数プローブ(wave 単位縮約)、または 64 スレッド/プローブ。virtual offset / relocation は毎更新ではなく別の低頻度パス(分類パス)へ分離し、位置が変わったプローブだけ履歴を破棄する(計画 M2 の「位置補正を変えたプローブは…」はこの分離を前提に書き直す)。

## 2. [必須] レイ方向が固定列で、低レイ数の時間蓄積が収束しない

- **条件**: 低レイ数 + 履歴 α で蓄積する(M2)。
- **問題**: 方向は `FibonacciSphere(globalRay, totalRays)` の決定的列で、更新ごとの回転・ジッタが無い。毎回同じ方向しか見ないので蓄積してもサンプリングのバイアスが残り、8×8 oct のうち同じテクセルが永久に未観測になる(32 レイなら 64 テクセルの半分以上が常に空)。計画は「未観測セルを空やゼロで上書きしない」とだけ言い、方向の回転とそのシードの決定性を要求していない。
- **根拠**: `ProbeBake.slang:75-82`、`:288`。
- **修正案**: 「更新ごとに方向列をプローブ更新世代でシードした回転(または低食い違い列のオフセット)で回す」を M2 の必須項目にする。シードは壁時計やフレーム経過ではなく**プローブ更新世代**から導く(§3 の RenderCheck 決定性と両立させるため)。

## 3. [必須] RenderCheck の決定性(exact 2 回撮影・settle 中 dt=0)と時間蓄積が衝突する

- **条件**: M0「RenderCheck の正規経路」で動的 GI のシーンを撮る、または動的 GI を既定 ON にして既存シナリオを回す。
- **問題**:
  1. RenderCheck は全撮影を既定で 2 回撮って完全一致を要求し、時間蓄積する処理を cvar で止める方針。settle 待ちの間は **dt=0 だがフレームは進み、待ちフレーム数は実行ごとに違う**。継続更新 GI は更新回数が実行ごとに変わるので 2 回の撮影が一致せず、シナリオが INVALID になる。
  2. 既存シナリオ(texture-streaming / gpu-validation / mesh-streaming)は Sponza の `exact` 比較。動的 GI を既定 ON にすると全部壊れる。
  3. M3「点灯前・点灯後・消灯後の固定フレーム列」は、RenderCheck が撮影ごとに `Zen-Entry` を別起動する形なので 1 プロセス内の連続フレームは撮れない。
- **根拠**: `Docs/Design/RenderCheck.md:19-38`(決定性と `repeat`)、`:58`(撮影ごとに起動)、`Engine/Sources/Entry/Private/EngineLoop.cpp:1805-1810`(ホールド中 dt=0)、`:1477-1494`(screenshot-frame は 1 つ)。
- **修正案**: 計画に以下を明記。(a) 動的 GI の cvar(例 `r.GI.Dynamic`)を作り、既存シナリオの共通 `cvars` に 0 を足す(しきい値や `allowedWarnings` は触らない)。(b) GI 更新の進行を**シミュレーション時刻に従わせる**(dt=0 なら更新を止める)か、settle 条件に「全プローブが N 世代更新済み」を加えるか、どちらかを選ぶ。(c) 点灯/消灯のフレーム列は RendererTests の `CapturePipelineFrames` 経路(`WaterAmbientTest.cpp:252-263` と同じ形)で撮ると書く。RenderCheck で撮るなら `--exec-at` でライトを切り替え、(b) の決定性が前提。

## 4. [必須] 有効化とレイアウトのライフサイクルが未定義(「再ベイク操作なしに追従」と既存契約が衝突)

- **条件**: M2 完了条件「再ベイク操作なしに M0 の変化へ追従」。
- **問題**: 現状、レイアウト構築のトリガは `gi.bakevolume` コンソール要求だけで、インスタンスのワールド AABB から L0/L1/L2 を一度決める。再構築で `sameLayout` にならないと `_volumeReady = false` → 消費側は空 SH へ落ちる(ポップ)。動く扉・スキン遮蔽物・ストリーミングで入ってくるジオメトリは、初期配置の L0 ブリックに固定されるか、再構築で全履歴を失うかの二択になる。また `WaterAmbientTest` は「後から作ったシーンは焼き始めない」を期待し、プレビューシーンは bake を無効化している。計画は「誰がいつレイアウトを作り、何で再構築し、再構築時に履歴をどう引き継ぐか」を書いていない。
- **根拠**: `GiProbeVolume.cpp:40-60`(コンソールのみ)、`RayTracingNode.cpp:81-129`(AABB からの構築)、`GiProbeVolume.cpp:366-384, 402`(sameLayout と ready 落ち)、`WaterAmbientTest.cpp:280-291`、`PreviewScene.cpp:57`、`RenderScene.h:141-147`。
- **修正案**: M2 に「レイアウトのライフサイクル」節を足す: 初回構築のトリガ(シーン単位の opt-in 設定。既定はプレビュー/テストで OFF)、再構築の条件(ジオメトリ範囲の変化しきい値・手動)、再構築時の履歴移送(ブリック index ではなくワールド位置で旧プールを参照して初期化)、`VolumeSampleReady` / `HasPendingVolumeWork` の意味を変えるなら `WaterAmbientTest` を同時に更新する。

## 5. [必須] ヒット点の間接光フォールバックが「無遮蔽の空 SH」で、帰還ループにエネルギーを注入する

- **条件**: 閉空間で、ヒット点が範囲外・全隅無効(壁内)・未初期化のとき。初期化中(front が無い)も同様。
- **問題**: `ShadeHit` の間接項は `lerp(空 SH, ボリューム, weight)`。weight が 0 のヒットには遮蔽なしの空の放射照度が入り、それが次の更新の入力になる。継続更新では hysteresis と多バウンス帰還の両方で時定数が延びるうえ、全隅無効のヒットが常に存在する部屋(壁内プローブに囲まれた隅など)では定常的な漏れ光源になる。計画 M1 の「二重加算を避ける」と M2 の消費側の区別だけでは、この**生産側の**フォールバック契約が決まらない。消灯後の残光評価(M2/M3)にも直接効く。
- **根拠**: `ProbeBake.slang:164-183`(fallbackShIndex → lerp)、`RayTracingNode.cpp:145-150`(fallbackShSrv = 空 SH)、`DeferredCommon.slang:466-470`(全滅時 weight 0)。
- **修正案**: M1 の完了条件に「ヒット点の間接光は、ボリュームが無効なら 0 か skyVisibility 加重の空に限る(無遮蔽の空 SH を間接光として使わない)」を追加。消灯追従テスト(M3)は「履歴長の時定数」と「帰還ループの時定数」を分けて測る(α=1 で帰還だけの減衰を先に取る)。

## 6. [必須/現状認識] 「既存テスト = `GiProbeVolumeSamplingTest` のみ」は不正確

- **問題**: `WaterAmbientPipeline.GiProbeVolumeDarkensWaterUnderRoof` が DXR で実ベイクし、400 フレーム内の `VolumeSampleReady()`、`HasPendingVolumeWork()`、ベイク前後の比(0.5 / 0.65)に依存している。生産者の API 意味や更新速度を変えると落ちる。
- **根拠**: `WaterAmbientTest.cpp:182-306`。
- **修正案**: 「確認済みの現状」表に追記し、M2 の「既存ベイクは比較・診断経路として保持」をこのテストが通る形(`gi.bakevolume` のフルスイープ経路を残す)で具体化する。

## 7. [改善] RT シーンの対応範囲を M0 シーン選定に反映する

- **問題**: 地形ノードと海のクリップマップは TLAS から除外、半透明は不透明の灰として当たる。屋外で地形上にプローブを置くと下向きレイが地形を透過して空へ抜け、空可視率が上がり漏れる。計画は「対応範囲は RayTracing.md を照合」とだけ書く。太陽も先頭 `DirectionalLight` 1 灯だけ。
- **根拠**: `Docs/Design/RayTracing.md:113, 115`、`RayTracingNode.cpp:139-141`。
- **修正案**: M0 の表に「地形・海・半透明を含めない(含める場合は既知差として記録)」、M1 に「平行光は先頭 1 灯」を明記。

## 8. [改善] ローカルライトの式は PathTracer と共有できる(PathTracer に発光は無い)

- **確認**: ライトバッファはシーン所有(`PointLightFeature::BufferSrv()/LightCount()`)で PrepareScene から読める。PathTracer は太陽+点+スポットの全件 NEE を既に持ち、減衰は `PointAttenuation` / `SpotConeAttenuation`。PathTracer に emissive の評価は無い(`PathTracer.slang` に該当無し)。
- **根拠**: `PointLightFeature.h:52-53`、`PathTracer.slang:332-416`。
- **修正案**: M1「別々の同等式は増やさない」を「`ShadeHit` と PathTracer の NEE が同じ `ZnShaders` 関数を使う」と具体化。参照画像に PathTracer を使う範囲は「発光材なし」に限定する(計画の注意書きは正しい)。

## 9. [改善] 発光の物理量: 単位空間を明記する

- **確認済み**: SH は cos 畳み込み+1/π 込み、`ShadeHit` は `albedo × (E·nDotL/π + 間接)`、空キューブに太陽ディスクは含まれず二重照明なし。ここは計画どおり照合すれば足りる。
- **足りない点**: ライトは `kLightPreExposure` を掛けた空間、HDRI は `kHdriToSceneRadiance`。G-Buffer の emissive はシーンカラー空間へそのまま加算される。RT に発光を足すとき、どの空間で保持するかを決めないと、ラスタの発光と GI 側の発光が 16 EV ずれ得る。
- **根拠**: `SceneLighting.slang:876`、`ProbeBake.slang:159, 381-390`、`SkyLightCapture.slang:249-250`、`LightUnits.h:16, 33`、`GBufferEmissiveAoUnlit.md:46`。
- **修正案**: M1 完了条件に「発光は G-Buffer emissive と同じ空間(プリ露出込みシーンカラー)で RT へ渡し、ラスタの発光面とプローブからの間接発光の比で検証」を追加。

## 10. [改善] 部分更新の方式: 推奨案を計画に書く

- **問題**: 計画は「方式を決める」で止めている。2 面ピンポンのまま部分更新すると未更新領域のコピー(最大 27 MB/フレーム)が要る。
- **推奨**: 更新プローブだけを小さなステージング(更新数 × 416 B)へ書き → 1 本の正本プールへ `CopyBufferRegion`(または scatter CS)。消費側は正本、`ShadeHit` の帰還はコピー前の正本(= 前フレーム)を読む。同一 dispatch の相互読み書きが構造的に消え、2 面の 27 MB も不要。RenderGraph には `ImportBuffer` があるので、正本を Import して Read/Write を宣言し、現在の `SideEffect()` + 手動 `Barrier` を置き換えられる。PrepareScene のグラフは最初の view のグラフと同一なので、同じバッファを 2 回 Import しないよう、ハンドルを `ProbeBakeProduct` で渡すか消費側は bindless 直読みのままにするかを決める。
- **根拠**: `GiProbeVolume.cpp:485, 498, 502-503`、`RenderGraph.h:96-97`、`RenderPipeline.cpp:323-338, 574`。

## 11. [改善] 距離モーメントと比率量の履歴設計

- **問題**: 未観測テクセルの初期値は `mean = meanSq = 1.0`(= 無遮蔽)。新規/再配置プローブが「遮蔽なし」から始まるので漏れ側に倒れる。読みは最近傍テクセル。validity・skyVisibility は比率なので 32 レイでは 1/32 刻みで量子化し、`smoothstep(0.25, 0.6, validity)` の重みが更新ごとに揺れる。skyVisibility は鏡面の遮蔽に使うため揺れが見える。計画は「光と距離モーメント」の履歴しか挙げていない。
- **根拠**: `ProbeBake.slang:408-409`、`DeferredCommon.slang:402, 433-447, 463`、`SceneLighting.slang:900`。
- **修正案**: 4 量(SH / validity / skyVisibility / モーメント)すべてに同じ世代・重みで蓄積する。未観測は「無効フラグ」で Chebyshev を無効化し validity 側で弾く。f16 の `mean²` 精度と `variance` 下限 1e-4 の関係は蓄積で潰れる可能性があるので、M2 で数値確認を 1 項目にする(未確認)。

## 12. [改善] 代表ビューは新 API が要る

- `RenderScenePrepareContext` は型として view を持たない。「代表ビューを優先度に使う」には scene へ代表ビューを渡す口が必要で、4 分割・プレビュー・反射プローブキャプチャのどれを代表にするかを決める。ヘッダの TODO と一致。
- **根拠**: `RenderFrame.h:18`、`IRenderPipelineNode.h:109`、`GiProbeVolume.h:40-43`。

## 13. [改善] RT 非対応機での SKIP

- 既存 3 テストは RT 非対応で `GTEST_SKIP`、Verify は「PASS(skip N)」表示のみ。新規の動的 GI テストを同じ形にすると、RT の無い検証機では黙って緑。
- **根拠**: `WaterAmbientTest.cpp:190-193`、`Verify.ps1:171-176`。
- **修正案**: M3 に「RT 必須の判定(`ZEN_REQUIRE_GPU` 相当の RT 版)か、SKIP を結果表で失敗扱いにするか」を決める項目を足す。

## 14. [改善] M4 の選択基準に「不透明以外の消費経路」を加える

- 拡散 GI の消費は `EvaluateAmbientDiffuseBase` を遅延・forward 半透明・水が共有している。id Tech 8 型 Final Gather / GI-1.0 画面プローブ / ReSTIR GI は画面側の収集なので、forward の半透明・水はそのまま読めない(別経路かワールドプローブへのフォールバックが要る)。計画の表の判断材料に入っていない。
- **根拠**: `SceneLighting.slang:878-880`、`LitTranslucency.md:18`、`Ocean.md:211-214`。

## 15. [付随] 既存コードの規約違反

- `GiProbeVolume.cpp:165, 168, 228-240` に素の `int`。計画とは無関係だが、M2 でこのファイルを触るなら直す。

---

## 着手可能か

- **M0・M1 は着手可能**。ただし M0 の撮影手段は §3 の決定(RenderCheck か RendererTests か、`r.GI.Dynamic` cvar の既定)を先に文書化すること。
- **M2 は §1・§2・§4・§5 を計画に反映してから**。特に §1(カーネル再構成)と §4(ライフサイクル)は設計を変えるので、着手後に気づくと手戻りが大きい。
- M4 の候補比較基準は概ね妥当。§14 を足せばよい。

## 残る未確認事項

- プールバッファが生成時にゼロ初期化されるか(コードの「0 埋め」コメントは前提であり、`CREATE_NOT_ZEROED` のプールが使われるかは未確認。`DeviceD3D12.cpp:630-635` は一部プールで NOT_ZEROED を使う)。未初期化 = validity 0 の前提が崩れると消費側で未初期化プローブを有効として読む。
- f16 モーメントの精度と `variance` 下限の相互作用(§11)。
- `PointLightFeature::Flush` のタイミングが `RayTracingNode::PrepareScene` より常に前か(Acquire/Update/Release 時に即 Flush しているので同フレームの変更は反映されるはずだが、RenderSceneBinder 側の呼び順は未確認)。
- 複数撮影を 1 プロセスで行う RenderCheck の拡張可否(現状は撮影ごとに起動、`--screenshot-frame` は 1 つと読んだ)。

