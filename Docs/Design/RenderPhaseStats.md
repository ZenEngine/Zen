# 描画の CPU 内訳(`stats.RenderPhases`)

`stats.FramePhases N` の **Render**(`UiApplication::Tick` から待ちを除いた CPU 実作業)の中身を、区間ごとに N フレームの
平均(最大)で 1 行のログへ出す(2026-10-13)。描画 CPU の削減(RT の消費者ゲート・ストリーミングの見積もり・収集の部分集合化 …)の
前後を同じ数え方で比べるための計測。Tracy の版が手元の CLI と合わないときでも Profile の実行でログから数字が取れる。

## 使い方

```
Zen-Entry ... --exec-at "60:stats.FramePhases 300" --exec-at "60:stats.RenderPhases 300"
```

出力(`LogRenderPhases`。`[FramePhases]` 行の直後):

```
[RenderPhases] 300f avg(max) ms: PrepareScene 1.234(2.000) CollectPrepareScene 0.100(0.200) RtGate 0.001(0.002) ... ViewBuild 5.000(6.000) CollectDrawSerial 0.300(0.400)x2.00 ... RtCollect 4.409(264.561)x0.02 ...
```

- `名前 平均(最大)`。1 フレームあたりの回数が 1 でない区間(view ごと・グラフごと・一部のフレームだけ来た区間 = x0.02 など・来なかった区間 = x0.00)は `xN`(小数 2 桁)を付ける。
  平均・最大はフレームの合計(同じフレームに 2 回来たら足した値)。
- CVar を入れたフレームの終わりから数える(フレームの途中から半端に数えない)。0 に戻すと捨てる。
- 計測していないときは区間が時刻を読まない(`RenderPhaseStats::IsEnabled` を見るだけ)。
- Tracy 有効時は同じ値をフレームごとに plot する(`Render <区間> ms`)。各区間には同名の Tracy ゾーンも置いてある。

## 区間(`RenderPhaseZone`。`ZnRenderCore/RenderPhaseStats.h`)

入れ子になる。上の区間の時間は下の区間を含む。

| 区間 | 場所 | 含むもの |
|---|---|---|
| PrepareScene | `RenderPipeline::PrepareScene` | scene ごとにエンジンフレーム 1 回。下の CollectPrepareScene / Rt* / GiPrepareFrame を含む |
| CollectPrepareScene | `CollectNode::PrepareScene` | マテリアル・MPC・肌のプロファイルの Flush、スキニングのパス |
| RtGate | `RayTracingNode::PrepareScene` | RT の消費者ゲートの判定と GI の要求の処理(`RayTracingScene::Update` の前まで。`RayTracing.md` §1.1) |
| RtBlasSweep | `RenderMeshSystem::BeginBlasUpdate`(`RayTracingScene::Update` / `SkipFrame`) | BLAS の回収・scratch の返却 |
| RtRetainCheck | `RayTracingScene::TryRetain`(据え置きの判定。`Docs/Design/RayTracing.md` §1.2) | 通し番号の比較・使う BLAS の照合と印(固有メッシュ数)・根の公開と詰め直しの見張り・面の焼きの要求の繰り返し(固有マテリアル数)。据え置いたフレームは RtCollect / RtTable / RtPass が 0 回 |
| RtCollect | `RayTracingScene::Update` の収集 | インスタンス全件(`RtSurfaceBakeCache::Request` をサブメッシュごとに 2 回含む。Request だけを分けるとインスタンスごとに時刻を読む = 計測が重くなるので分けない) |
| RtSurfaceBake | `RtSurfaceBakeCache::Record` | 面の焼きのパスを積む |
| RtTable | 同 | TLAS の確保・シェーディング表のトランジェントへの写し・フレーム配列への写し |
| RtPass | 同 | `RayTracingSceneBuild` パスを積む |
| RtBuildTlasRecord | `RayTracingSceneBuild` の記録 | `BuildTlas`(インスタンスの記述子への変換)。GraphRecord の中。記録を並列にしたときはワーカー上(合計 ≠ 壁時計) |
| GiPrepareFrame | `GiProbeVolume::PrepareFrame` | 索引格子・ブリックのメタのトランジェントへの写し |
| ViewBuild | `RenderPipeline::Render` の PrepareScene の後 | view ごとの PrepareView / BuildGraph の全ノード。CollectDraw* を含む |
| CollectDrawSerial | `MeshFeature::CollectDrawPackets` | 直列部(走査の対象の配列の作成 + チャンクの連結)。回数は配列の側だけで数える。対象は view がメッシュレット経路なら従来経路の packet が要る集合だけ(RenderBinding.md §2-4) |
| CollectDrawParallel | 同 | チャンクの収集(TaskGroup の fork〜join の壁時計。逐次になったときも同じ区間) |
| StreamAccumulate | `TextureStreamer::AccumulateView` | viewport ごとのストリーミングの見積もり(`ViewportRenderer` が `pipeline.Render` の前に呼ぶ = ViewBuild の外)。既定はチャンク並列(fork-join の壁時計。VideoMemoryBudget.md §8.7) |
| StreamBeginFrame | `TextureStreamer::BeginFrame` | **Render 位相ではなく FramePhases の BeginFrame 位相**(`RenderSystem::BeginRenderFrame` の中) |
| UploadsFlush | `UiRenderer::DrawWindow_RenderThread` | Compile の前のアップロードの Flush(窓ごと) |
| GraphCompile | `RenderGraph::Compile` | グラフごと(窓ごと + 撮影・焼きの別グラフ) |
| GraphRecord | `RenderGraph::Execute` のフェーズ 0〜2 | ビューの実体化・区間分け・コマンド記録(並列記録の fork-join を含む) |
| GraphSubmit | `RenderGraph::Execute` のフェーズ 3 以降 | キュー間の待ち・Submit・エピローグ・トランジェントの返却・提出後の callback |
| MeshEndFrame | `MeshFeature::EndFrame` | prevTransform 追従(`RenderSystem::EndRenderFrame`)。前回から `SetTransform` で動いたインスタンスだけ(2026-10-13〜) |

- Render 位相のうち、どの区間にも入らないもの: OS メッセージ・ImGui の構築・ViewportRenderer の view 準備(定数のアップロード等)・
  合成パス・Present 以外の待ちでない処理。`[FramePhases]` の Render から上位の区間(PrepareScene + ViewBuild + StreamAccumulate +
  UploadsFlush + GraphCompile + GraphRecord + GraphSubmit + MeshEndFrame)を引いた残りがそれ。
- 区間はどのスレッドから足してもよい(原子的に足す)。view を並列に組む構成や並列記録では、合計が壁時計を超えうる。

## 実装

- `RenderPhaseStats::Add` は区間ごとの今フレームの合計(ns)と回数を原子的に足す。`RenderPhaseStats::EndFrame`(`EngineLoop::Tick` の
  `[FramePhases]` の直後、ゲームスレッドで 1 回)が取り出して集計し、N フレームごとにログへ出す。
- スコープは `ZEN_RENDER_PHASE_ZONE(zone, "Tracy 名")`(Tracy のゾーンと同じ所に置く)。既に `ZEN_PROFILE_ZONE_NAMED` のあるスコープは
  `RenderPhaseScope` を直接置く(Tracy のゾーンはスコープに 1 つ)。途中で閉じるときは `RenderPhaseScope::Stop`。
- テストの実行(EngineLoop を回さない)では `EndFrame` が呼ばれないので計測は常に無効。

## 実測の例(2026-10-13・Profile・Sponza `PL_Sponza`・1 窓・RT の読み手なし・120 フレーム)

Render 1.97 ms のうち: GraphRecord 0.83 / ViewBuild 0.40 / GraphSubmit 0.31 / GraphCompile 0.19 / UploadsFlush 0.06 /
CollectDrawParallel 0.05 / StreamAccumulate 0.03 / PrepareScene 0.002(RT はゲートで閉じている)。`r.RayTracing.ConsumerGate 0` にすると
PrepareScene が 0.045 ms(うち RtCollect 0.034)になり、記録時の RtBuildTlasRecord 0.027 ms(GraphRecord の中)が増える(378 インスタンス)。
単発の実行の値(交互の A/B ではない)なので、比較には使わず区間の大きさの目安にとどめる。

## 実測: Venice c01(2026-10-13・Profile・1920x1080・`r.Streaming.PoolSizeMB 512`・ABBA 4 往復の中央値)

| 区間 | 見積もり 従来(`r.Streaming.EstimateMode 0`) | 見積もり 既定(1) |
|---|---|---|
| Render 位相 | 8.98 | 4.94 |
| StreamAccumulate | 4.70 | 0.60 |
| ViewBuild(⊃ CollectDrawParallel 2.97 / CollectDrawSerial 0.21) | 3.39 | 3.43 |
| GraphRecord / GraphSubmit / GraphCompile | 0.39 / 0.28 / 0.11 | 0.41 / 0.28 / 0.11 |
| MeshEndFrame | 0.000 | 0.000 |

MeshEndFrame は両方とも「動いた分だけ」の版(0.5 µs 未満)。全件を写す従来の版を一時的に入れて同じ条件で 2 回測ると 0.32 ms だった。
GPU の壁時計は 16.1 ms で変わらない(c01 は GPU 律速になり、減った CPU は RenderWait へ移る)。

RT の消費者ゲートまで含めた 3 構成(旧 = ゲート 0 + 見積もり 0 / ゲート 0 だけ / 既定。同じ条件の ABBA 4 往復)の表は
`VeniceGpuGapPlan.md` §9: Render 位相 16.66 → 11.95 → 4.92 ms、フレーム 17.13 → 16.74 → 16.09 ms(旧は CPU 律速・既定は GPU 律速)。
