# レイトレースのシーン表現(BLAS / TLAS)

インライン RayQuery(DXR Tier 1.1)だけを使う。RT パイプライン・シェーダテーブルは持たない。
使うパス: PathTracer / ProbeBake(GI プローブの焼き・動的更新)/ RT 反射(`r.Reflections.Mode 3`)/ DebugView の RT 検証ビュー。
これらの読み手がいないフレームは TLAS を作らない(§1.1 消費者ゲート)。読み手がいても変化が無ければ前の TLAS を使う(§1.2 据え置き)。

## 1. 持ち主と寿命

| もの | 持ち主 | 寿命 |
|---|---|---|
| 静的メッシュの BLAS | `RenderMeshSystem`(全シーン共有。`BlasEntry`) | メッシュ GPU 実体と一体。参照が途絶えたら tick 猶予後に破棄 |
| スキンメッシュの BLAS | `SkinningFeature`(スキンインスタンスごと。`SkinnedInstance::rayTracingBlas`) | スキンインスタンスと一体。LOD 切替で作り直し |
| TLAS + ヒットシェーディングテーブル | `RayTracingScene`(シーンごと) | TLAS は読み手がいて変化のあったフレームに作り直し(本体の確保は保持。§1.2)、テーブルは Upload の常駐バッファ(作り直したフレームだけ書く。`r.RayTracing.Retain 0` ではフレームトランジェント) |

`RayTracingScene::Update(graph, meshes, skinning)` が読み手のいるフレームに(`RayTracingNode::PrepareScene`、RT 対応 GPU のみ)
インスタンスを集め、1 つのパス `RayTracingSceneBuild` に BLAS のビルド / refit / 詰め直しと TLAS のビルドを積む。
スキニングのパス(`CollectNode::PrepareScene`)はこれより前に積まれる(RenderGraph は宣言順に実行する)。

### 1.1 消費者ゲート(需要が無いフレームは TLAS を作らない。2026-10-13)

TLAS とシェーディング表とマテリアルの面の焼き(`Docs/Design/RtSurfaceBake.md`)は、そのフレームに読み手がいるときだけ作る。
読み手がいなければ `RayTracingScene::SkipFrame()` = 収集・`RayTracingSceneBuild`・`RtSurfaceBake` のパスを積まず、`IsReady()` は偽
(各読み手は既存の縮退へ落ちる)。Venice c01 のように読み手が 0 のレベルでは、4.4 万インスタンスの収集・4.8 MB の表の写し・
TLAS のフルビルド(GPU)・BLAS 584 個ぶんの VRAM が丸ごと要らなくなる。

- 判定は `RayTracingNode::PrepareScene`(scene につきフレーム 1 回。view より前)。需要 `RayTracingScene::Demand` は次のどれか:
  | 読み手 | 判定 | 開くフレーム |
  |---|---|---|
  | RT 反射 | `r.Reflections.Mode 3`(`ReflectionsNode::RequestedModeTracesRays`。Hybrid を実装したらそこへ足す) | CVar を入れたフレームから |
  | パストレーサ | `viewport.pathtracer != 0`(プレビュー等の `applyGlobalPathTracer = false` の view しか描かないシーンでも作る = 従来と同じ) | 同上 |
  | GI プローブ | 静的ベイクの進行中(`HasPendingVolumeWork`)・このフレームのベイク要求・動的更新中・動的の開始待ち(`r.GI.Dynamic` かつ空) | 要求のフレームから |
  | DebugView の RT 表示(8〜10) | `DebugViewNode::BuildGraph` が `NoteViewDemand()` を立てる → 次のフレームの判定が `ConsumeViewDemand()` で読む(latch) | 切り替えた**次の**フレームから(最初のフレームは「RT シーン未構築」の暗い赤) |
  | (戻し用) | `r.RayTracing.ConsumerGate 0` = 従来どおり毎フレーム作る | — |
- GI の要求の処理(クリア・ベイク要求の取り込み・動的の入り切り)は `Update` より前に置く(どれも TLAS を読まない)。動的の開始
  (`StartDynamic`)だけは同じフレームの `IsReady()` を見るので `Update` の後。静的を捨てて動的へ切り替えたフレームは従来どおり
  次のフレームから始める。
- 需要の無いフレームも**回収は止めない**: `SkipFrame` は `RenderMeshSystem::BeginBlasUpdate` を `Update` と同じく 1 回呼ぶ
  (tick が同じだけ進む = 他のシーンの BLAS の猶予を変えない。scratch の返却・詰め直し前の BLAS の破棄も進む)。このシーンは印を
  付けないので、需要の無いフレームが `kBlasRetireTicks` 続くと、このシーンだけが使っていた BLAS は回収される。面の焼きのキャッシュも
  `RtSurfaceBakeCache::AdvanceWithoutRequests`(要求 0 件の `Record` と同じ数え)で長く要求されないものを解放する。TLAS 本体は保持する。
- 再開のフレーム: `IsReady()` が真になるのは `Update` が走った同じフレーム(CVar の読み手は縮退のフレームが無い)。BLAS が回収済みなら
  そのフレームにまとめて作ってビルドする(ロード直後と同じ規模の山。詰め直しは数フレーム後)。実測(2026-10-13・Sponza・BLAS 377 個):
  開けたフレームの `RtCollect`(BLAS の生成を含む)= Profile 280 ms / Debug 107〜265 ms、数フレーム後の詰め直しのフレーム = Profile 56 ms。
  定常(開いている間)は Profile で `RtCollect` 0.03 ms + `RtBuildTlasRecord` 0.03 ms(378 インスタンス)。従来はこの山をロード時に
  払っていた。DebugView の RT 表示や RT 反射を 8 フレーム以上空けて入れ直すたびにこの山が出る(閉じている間の VRAM を返す代わり)。
- 面の焼きの追いつき: 開けた直後は面がまだ焼けていない(1 フレーム `r.RtSurfaceBake.MaxPerFrame` 個ずつ焼く)。閉じている間に
  ブロックが書き換わった焼き済みの面も、上限を超えた分は古い焼きのまま残る(`Stats::staleSurfaceCount` = Record の後も焼いた版が古い
  マテリアル数。上限内なら同じフレームに焼き直し、表は同じテクスチャを指すのでそのフレームから新しい値)。毎フレーム撃ち直す読み手
  (反射・DebugView・動的 GI)は数フレームで追いつくが、**結果が残る読み手**は、未焼き・焼き直し待ちの面が表にある間
  (`RayTracingScene::SurfacesPending`)は結果を確定しない:
  - 静的な GI ベイク: `AddVolumePass` を積まない(`RayTracingScene::SurfaceBakeSettled`)。
  - パストレーサ: その間のフレームを蓄積に残さない(`PathTracerInputs::provisionalScene`。暫定のフレームは 1 サンプル目として描き、
    暫定が明けた最初のフレームで蓄積を 0 からやり直す)。残すと、開けた最初のフレームの発光 0 の面が平均に入り、焼けた後も
    1/N で残る(RendererTests `RayTracingConsumerGate.PathTracerDiscardsProvisionalFrames`。外すと最大差 243)。
  焼けないマテリアルで止まり続けないよう、`kMaxSurfaceBakeWaitFrames`(240)フレームで諦めて進める(警告 1 回)。上限を超えて
  蓄積を始めた後に残りが焼き上がったときは、パストレーサは `RayTracingScene::SurfaceSettleSerial`(未焼き・焼き直し待ちの数が減った
  フレームで進む)の変化で蓄積をやり直す(`PathTracerRestartsWhenSurfacesLandAfterWaitLimit`。外すと最大差 211)。静的ベイクは上限の後は
  そのまま進む(焼き上がりを待ってやり直すことはしない。次の `gi.bakevolume` で撃ち直す)。
  待たない場合の害は小さい: ベイクはスイープ(既定 3)ごとに全プローブを撃ち直すので、解析の値で焼いたプローブが残るのは 1 スイープ目の
  公開の間と、バウンス(前のスイープを間接光源に使う)へ持ち越す分だけ(`RtSurfaceBakeGi` の部屋で天井の明るさ 0.2% 差。2026-10-13)。
  待つ費用はベイクの開始が焼く材質数 ÷ `MaxPerFrame` フレーム遅れるだけなので、ゲート前(ロード直後から焼き上がっていた)と同じ結果を選ぶ。
- ログ: 開閉・需要が変わったフレームだけ `[RT] 消費者ゲート: 開(需要: …)` / `閉(読み手なし)`。レベルのシーン(GI のベイクを受ける)
  は Info、プレビュー・サムネイルは Debug。
- 計測: `stats.RenderPhases N` の `RtGate` / `RtBlasSweep` / `RtCollect` / `RtSurfaceBake` / `RtTable` / `RtPass` / `RtBuildTlasRecord`
  (`Docs/Design/RenderPhaseStats.md`)。
- 実測(2026-10-13・Profile・Venice c01・ゲート 0 / 1 の ABBA 4 往復の中央値。`VeniceGpuGapPlan.md` §9): 描画の CPU(Render 位相)
  11.95 → 4.92 ms(PrepareScene 6.76 → 0.003・うち RtCollect 6.32 / RtTable 0.31・記録時の RtBuildTlasRecord 0.28 が消える)、
  GPU 壁時計 16.67 → 16.05 ms(`RayTracingSceneBuild` 0.61 ms が消える)。c01 は GPU 律速になり、フレームは 16.74 → 16.09 ms。
- 撮影の検証: RenderChecks の `gpu-validation` は既定構成では TLAS を作らなくなったので、`rayTracingBuild` の撮影
  (`r.RayTracing.ConsumerGate=0`)で従来の TLAS / 面の焼きの経路を GPU-based validation に通し続ける。
- 次の段: 読み手がいて静的なシーンは据え置く(§1.2)。

### 1.2 据え置き(変化が無ければ収集もビルドもしない。2026-10-13)

読み手のいるフレームでも、前の `Update` から RT シーンの中身が変わりうる変化が無ければ、収集(全インスタンスの走査)も
`RayTracingSceneBuild` のパスも積まず、前の TLAS とシェーディング表をそのまま使う(`Stats::retained`)。変化があれば従来どおり
全インスタンスで作り直す(差分の適用・TLAS の refit・GPU バッファ入力の BuildTlas はしない = 段 3。§7)。`r.RayTracing.Retain`
(既定 1。0 = 需要のあるフレームは毎回作り直す = 従来の形。A/B と戻し用)。

- 判定(`RayTracingScene::TryRetain`。`BeginBlasUpdate` の後・収集の前)。次のどれかなら作り直す:
  | 変化 | 見るもの |
  |---|---|
  | インスタンスの追加・解除・移動・mesh / マテリアル結線の差し替え・スキンの入り切り・頂点差し替えの入り切り | `MeshFeature::RayTracingChangeSerial()`(各 API が進める。ピッキング ID・種・選択・ソート深度・前フレームの差し替え VB では進まない。頂点差し替えのインスタンス = 地形・海は TLAS に載らないので、その移動・解除でも進まない) |
  | hot reload(`RenderMeshSystem::Invalidate`。BLAS を即時破棄し、実体は `DrainRetired` で消える) | `RenderMeshSystem::InvalidateSerial()` |
  | TLAS が指す BLAS の回収・作り直し(`ResetBlas`)・詰め直し・頂点バッファの差し替え | 使う BLAS の一覧(固有メッシュごとに {mesh, handle})を `RenderMeshSystem::TouchBlas` で照合(エントリが無い・ハンドルが違う・頂点バッファ / 通し番号が違う = 偽) |
  | 詰め直しの用意ができた BLAS(ビルドを GPU が終えた) | 未圧縮の BLAS の一覧の `Device::GetBlasCompactedSize != 0`(作り直しのフレームの収集が詰め直す) |
  | 根ブロックの公開(ページ化メッシュ) | 公開待ちで載せなかったメッシュの一覧の `MeshStreamer::IsRootPublished` |
  | 面の焼きの結果(焼き上がり・焼き先の作り直し・結線の差し替え・`r.RtSurfaceBake` の切り替え) | 作り直したフレームの要求と結果(`RtSurfaceBakeCache::CaptureRequests`。`Record` の前)を `ReplayRequests` で同じ順に出し直して比べる |
  | ゲートが閉じた(`SkipFrame`) | 据え置きの状態を捨てる(閉じている間は BLAS に印を付けず、焼きも要求しない) |
- 据え置かないシーン: TLAS に載せようとしたスキン(毎フレーム refit)があるとき・BLAS を作れなかったメッシュ(毎フレーム作り直しを
  試す)があるとき・インスタンス 0。
- **BLAS の寿命(S2)**: 据え置いている間も、TLAS が使う BLAS(固有メッシュの数 = Venice で数百)に毎フレーム印を付ける
  (`TouchBlas` が `lastUsedTick` を進める)。全インスタンスに触らずに、使用中の BLAS が tick 猶予で回収されない。照合に失敗した
  (= 誰かが破棄した)ら同じフレームで作り直すので、据え置いた TLAS が破棄済みの BLAS を指す経路は無い。
  一覧のメッシュのポインタを辿るのは `InvalidateSerial` と `RayTracingChangeSerial` が変わっていない間だけ(その間は実体が生きている)。
- **シェーディング表**: 作り直したフレームだけ Upload の常駐バッファ(`TGpuUploadArray<ShadeEntry>`。GPU が読み終えたスロットへ書く)へ
  書き、据え置くフレームは `Touch()`(同じスロットをこのフレームも読ませる = 回収の判定を延ばす)だけ。`r.RayTracing.Retain 0` では
  従来どおりフレームトランジェント。
- 面の焼き(`Record`)は据え置くフレームも積む(Time の周期・ブロックの書き換えの焼き直しは表を変えない = 同じテクスチャへ書く)。
  焼きの追いつき待ち(`SurfacesPending` / `SurfaceBakeSettled` / `SurfaceSettleSerial`)は、未焼きの数 = 作り直したフレームの値、
  焼き直し待ちの数 = そのフレームの `Record` の値で同じように数える。
- 変化の判定は「中身が変わりうる」で保守的に倒す(例: 頂点差し替えのインスタンスの `AcquireMesh` は差し替えを付ける前なので進む =
  地形の LOD の入れ替えのフレームは作り直す)。漏れると古い表・古い ForceOpaque・破棄済みの BLAS を読むので、迷ったら進める側に寄せる。
- 計測: `stats.RenderPhases` の `RtRetainCheck`(判定 + 印付け + 焼きの要求の繰り返し)。据え置いたフレームの RT は
  `RtBlasSweep` + `RtRetainCheck` + `RtSurfaceBake` だけになる。
- 実測(2026-10-13・Profile・Venice c01・`r.Reflections.Mode 3`・`r.Streaming.PoolSizeMB 512`・Retain 0 / 1 の ABBA 4 往復の中央値):
  描画の CPU(Render 位相)12.22 → 5.14 ms(PrepareScene 6.6〜7.3 → 0.12〜0.15 ms。うち RtRetainCheck 0.03 ms = 固有メッシュ 584 の照合)、
  GPU 壁時計 13.46 → 12.86 ms(`RayTracingSceneBuild` 0.58 ms が消える)。定常では 1 フレームも作り直さない。
- 検証: RendererTests `RayTracingRetainTest`(GPU-based validation 付き。移動・マテリアル・解除・追加・面の焼き上がり・Invalidate・
  詰め直し・ゲートの再開・根の公開の各フレームで作り直し、定常で据え置き、毎フレームの RtAlbedo / RtInstance の全画素が
  `r.RayTracing.Retain 0` の実行と一致。据え置きが `kBlasRetireTicks` を超えて続いても BLAS が回収されない。`TouchKeepsSlotFromReuse` /
  `RetainedSceneKeepsTableSlotAlive` = 据え置き中の表のスロットを読み終わる前に上書きしない)、
  `RayTracingRetainPipeline.ReflectionsMatchFullRebuild`(実パイプラインの RT 反射で、壁を動かしたフレームから映り込みが動き、
  画が毎回作り直す実行と一致)。

## 2. アルファテスト(Masked マテリアル)

- BLAS のジオメトリはすべて**非不透明**で作る。BLAS はメッシュ単位で共有するが、マスクかどうかはインスタンスのマテリアルで決まるため。
- アルファテストするサブメッシュ(Masked で、マスクとしきい値の所在が分かっている = §2.1)を**含まない**インスタンスには TLAS の
  `ForceOpaque` を付ける(ハードウェアで確定 = 候補を返さない)。
- それ以外のインスタンスの三角形は候補としてシェーダへ返る。シェーディングテーブルの `materialFlags` bit1(`kShadeFlagAlphaTested`)が
  立ったエントリだけ、§2.1 の所在から読んだマスクの値 >= しきい値で採否を決め、それ以外の候補はそのまま確定する。
- トレースは正典モジュール `ZnShaders/Scene/RayTracing.slang` の `RtTraceClosest` / `RtTraceOcclusion` で行う(候補ループを各パスに書かない)。
  ヒットのベースカラーは `RtEvaluateBaseColor`。レイからのテクスチャ読みは `RtSampleTexture`(常駐下限 mip でクランプ。
  ストリーミング中の未マップ mip は 0 になるため)。

### 2.1 RT サーフェス記述(2026-10-03 実装)

生成 PS はレイから実行できないので、**cook がベースカラー式とマスク式の「形」を解析し、パラメータブロック内の所在を product に記録する。
RT シェーダはその所在から実行時にパラメータブロックを読む**(値をコピーしない = インスタンスの override・Dynamic Material Instance・
ストリーミングの既定テクスチャの差し替えがそのまま効く)。決まった形だけを受け、形に合わなければ cook で警告して RT では安全側
(色 = 灰、マスク = 不透明)に倒す(黙って別のテクスチャを使わない)。旧実装の「テクスチャ表の先頭 = アルベド近似」と
「しきい値の CPU コピー(unorm16)」は廃止した。旧実装では glTF AlphaBlendModeTest の大理石が RT で橙色になっていた
(テクスチャ表の先頭がベースカラーでなかったため)。置き換え後は RtAlbedo で大理石の色になり、カットオフ 0.25 / 既定 / 0.75 の
マスクもラスタと一致することを確認した(2026-10-03、一時シナリオで目視)。

1. **受ける形**(`ZenEditor.Material/Compiler/RtSurfaceAnalysis.cs`。`SlangMaterialCompiler` が lower した BaseColor / OpacityMask を渡す):
   値 = **テクスチャ(高々 1 つ)× 動的係数(高々 1 つ)× 頂点カラー(高々 1 つ)× 定数倍率(いくつでも畳む)** の積だけを受ける
   (頂点カラーは 2026-11-01 から。glTF の取り込み `GltfMaterialGraph` が COLOR_0 を持つメッシュの BaseColor と Alpha に掛ける形。
   それまで Venice の葉・旗など 12 マテリアルが解析に通らず、焼いた面が無いときは RT で不透明に当たっていた。MeshletCookQuality.md §60)。
   - 乗算(`BinaryExpr Multiply`)は入れ子も含めて項へ平坦化し、項を分類する: テクスチャ項 = `Tex(uv).c`(マスク: 1 成分の `SwizzleExpr`)/
     `Tex(uv).rgb`(ベースカラー)で、UV は `TexCoordExpr` 素通し(UV0 か UV1)。動的係数項 = `ParamExpr`(スカラ、ベクトルの
     1 成分 / `.rgb` スウィズル、ベースカラーではベクトルパラメータそのもの)。頂点カラー項 = `VertexColorExpr`(マスクは `.a`、
     ベースカラーは `.rgb` だけ。実行時が掛ける成分。`.r` などのマスクは受けない)。定数項 = `ConstantExpr` / `float3|float4(定数…)`。
     スカラ項のベクトルへのブロードキャスト(`ConvertExpr`)は素通し。
   - テクスチャ項 2 つ以上・動的係数 2 つ以上・頂点カラー 2 つ以上・それ以外の項(UV の変換、lerp、加算、カスタム式 …)・テクスチャ表の
     255 番目以降は「受けない」(cook の警告: `MaterialBake.RtSourceWarnings`)。
2. **product**: `MaterialProduct::rtSources`(`ProductSpan<MaterialProductRtSource>`、`kMaterialRtSourceCount` = 3 件。
   [0] ベースカラー / [1] マスク / [2] しきい値)。レイアウト変更 = 全マテリアル自動再 cook。各要素は
   `status`(0 = 受けない / 1 = 受けた)、`textureIndex`(テクスチャ表の index。0xFF = 無し)・`textureChannel`(マスクの成分。
   ベースカラーは rgb 固定)・`uvSet`、`factorParameterId`(パラメータ表の Guid)・`factorComponent`(ベクトル内の先頭成分 0..3)・
   `factorComponentCount`(0 = 係数無し / 1 = スカラ。ベースカラーでは rgb へブロードキャスト / 3 = rgb)、`constantScale`(float3。マスクは x)、
   `vertexColor`(1 = ヒット点の頂点カラーを掛ける。マスク = a / ベースカラー = rgb。しきい値は 0 が必須)。
   しきい値は Masked のときだけ status 1 で、well-known パラメータ OpacityMaskClipValue を係数として指す(コピーを持たない)。
3. **ランタイム**: `ResMaterial::LoadProduct` が「テクスチャ参照欄のブロック内オフセット」「係数のブロック内オフセット(+4 × 成分)」へ解決し
   (`MaterialRtSource`。表に無いパラメータ・成分の範囲外・件数違いは破損としてロード失敗)、動的インスタンスは親の所在をそのまま持つ。
   `MaterialBindingCache` が `MeshMaterialBinding::rtBaseColor / rtOpacity / rtClipValue` へ写す。所在ごとの形も検証する
   (しきい値 = テクスチャ無し・スカラ係数 1 成分が必須、マスク = 係数 0/1 成分)。
   - 今回より前の cooked(product の版・root サイズが違う)は `ProductView::Open` で弾かれ、マテリアルのロード自体が失敗する
     (product の版の変更 = 自動再 cook の対象)。RT の縮退には進まない。
   - 現形式で `rtSources` が空、または status 0 の所在は無効 = RT では灰(ベースカラー)・不透明(マスク)。
4. **シェーディングテーブル**(`RayTracingScene::ShadeEntry` 80B = `RtShadeEntry`。+64 以降は焼いた面の SRV = RtSurfaceBake.md §3.6): `materialParamOffset` 基準の所在
   (`clipValueRef` / `opacityTextureRef` / `opacityFactorRef` / `opacityConstant` / `baseColorTextureRef` / `baseColorFactorRef` /
   `baseColorConstant`)と `materialFlags`(既定レイアウト・アルファテスト・ベースカラー有効・係数 rgb・UV1・マスクの成分・
   頂点カラー(bit13 = マスクに a / bit14 = ベースカラーに rgb))。頂点カラーはヒット三角形の 3 頂点の追加属性を重心補間して読む
   (`LoadRtTriangleColor0`。追加属性の無いメッシュは 1)。焼いた面は頂点カラー = 1 で焼く(RtSurfaceBake.md §3.5)ので、bit13 のマスクは
   焼いた A.a ではなく所在の式で判定し、bit14 は焼いたベースカラーにも掛ける(乗算の項なので 焼いた値 × 頂点カラー = 式の値)。
   既定マテリアル(`GpuMaterial`)は同じ記述へ合成する(係数 = +0 の rgb、テクスチャ = +24)。
   PathTracer / ProbeBake / DebugView のテーブル読みはすべて `LoadRtShadeEntry` 経由。
5. **シェーダ**: 値 = テクスチャ項 ×(係数があればブロックの係数)× 定数。テクスチャ項は、ブロックの参照欄を読み、
   **まず `0xFFFFFFFF`(テクスチャ無し)なら 1** とし、それ以外だけ下位 24bit(上位 8bit は動的サンプラ)を SRV として `RtSampleTexture`。
   サンプラはパスの静的 LinearWrap(マテリアルのアドレス・フィルタ override は見ない = 近似)。UV1 は所在が求めるときだけ読む。
   ブロックは共有マテリアルパラメータバッファ(`RtShadeTable::materialParamsSrv`)。各パスは setup で `DeclareMaterialBufferRead` して
   その戻り値を渡す(PathTracer / ProbeBake(`AddVolumePass` の `materials`)/ DebugView の RT モード)。無効なら灰・不透明。

## 3. スキンメッシュ(refit)

- `SkinningFeature::AcquireRayTracingBlas` が、初めて求められたときに更新可能(`BlasDesc::allowUpdate`)な BLAS を作る。
  初回は `BuildBlas`、以後は毎フレーム `UpdateBlas`(refit)。トポロジ・頂点数は不変なので作り直さない(LOD 切替だけ作り直す)。
- スキン済み頂点は ping-pong(2 本を毎フレーム入れ替え)なので、ビルド / refit に今フレームの頂点(cur)を `BlasVertexSource` で渡す。
- スキン済み頂点の量子化窓(bias / step)はフレームごとに変わる。BLAS は snorm の生値のまま持ち、cur の窓の逆量子化を TLAS の
  インスタンス変換へ合成する(静的メッシュと同じ形)。
- `MeshInstance::skinning`(`SetSkinnedFrameState` で供給)が無効なスキン済み頂点は TLAS に載せない(凍った姿勢の嘘の影・GI を出さない)。
- refit を続けると BVH の質は落ちる。定期的な作り直しは未実装(必要になったら LOD 切替と同じ経路で作り直す)。

## 4. コンパクション(静的メッシュ)

- 静的メッシュの BLAS は `BlasDesc::allowCompaction` で作る。ビルドが圧縮後のサイズを readback へ書き、
  `Device::GetBlasCompactedSize` が非 0 になった(= GPU がビルドを終えた)フレームで `Device::CreateCompactedBlas` で必要量の BLAS を作り、
  同じパスで `CopyBlasCompacted` してから TLAS はそちらを指す。
- 詰め直す前の BLAS は、コピーを記録したフレームが終わってから `RenderMeshSystem::BeginBlasUpdate` が破棄する(scratch の解放と同じ作法)。
- スキンメッシュの BLAS は詰め直さない(更新する BLAS は詰め直すと更新できなくなるため。`allowUpdate` と `allowCompaction` は併用不可)。

## 5. RHI の契約(`ZnRhi/RhiTypes.h`)

- `TlasInstance::flags`(`TlasInstanceFlags`): `ForceOpaque` / `ForceNonOpaque` / `TriangleCullDisable` / `TriangleFrontCounterClockwise`。
- `BlasDesc::allowUpdate` + `CommandContext::UpdateBlas(handle, vertexSources)`。
- `BlasDesc::allowCompaction` + `Device::GetBlasCompactedSize` / `Device::CreateCompactedBlas` / `CommandContext::CopyBlasCompacted`。
- 同期: 頂点の書き込み(コピー / スキニングの UAV)→ ビルドは `→ AccelStructBuild`、ビルド / refit / コピー同士は
  `AccelStructBuild → AccelStructBuild`(加速構造のコピーも同じ段)、TLAS → 参照は `AccelStructBuild → AccelStructRead`。

## 6. 検証

- RhiTests: `GoldenRayTracingTest`(インスタンスのフラグ・refit・コンパクションを含む。`Docs/Design/RhiGoldenTests.md`)。
- RendererTests: `RayTracingRenderTest`(RT 検証ビューで、マスクのアルファテスト・スキンの refit・コンパクションを実 GPU で確かめる)、
  `RayTracingSceneTest`(BLAS キャッシュの寿命)、`RayTracingConsumerGate`(§1.1: 読み手ごとの開閉・DebugView の latch・需要の無い
  フレームで `RayTracingSceneBuild` / `RtSurfaceBake` のパスが積まれないこと・BLAS の回収が進むこと・閉じた後に開けた RT 反射 /
  パストレーサの画がゲート無効と一致すること・静的ベイクが未焼き / 焼き直し待ちの面を待つこと・パストレーサが暫定のフレームを
  蓄積に残さないこと・待ちの上限の後に焼き上がったら蓄積をやり直すこと)、`RayTracingRetainTest` / `RayTracingRetainPipeline`(§1.2 の
  据え置き)、`RtSurfaceBakeGi`(静的ベイクが面の焼きの追いつきを待つこと)。アルファテストは §2.1 の所在の形で: しきい値・係数・定数倍率、参照の上位 8bit(動的サンプラ)、
  テクスチャ欄 = 無効値(係数だけ)、所在の無い Masked = 不透明、結線を変えずにブロックを書き換えると次のフレームから効く。
  ベースカラーは RtAlbedo の画素で: テクスチャ × rgb / スカラ係数 × 定数、所在無し = 灰、既定マテリアルの合成、UV0 / UV1 の選択。
- C#: `RtSurfaceAnalysisTests`(受ける形 / 受けない形、テクスチャ表の先頭がベースカラーでない場合の index、glTF インポータの MASK の形)、
  `MaterialProductGoldenTests`(言語境界の blob。C++ 側は `MaterialProductBlobTest`)。
- EngineTests: `DynamicMaterialInstanceTest.RtSourcesResolveToBlockOffsets` / `RtSourceWithUnknownParameterFailsLoad` / `RtClipValueWithoutFactorFailsLoad`(所在の解決と破損検出)。
- RenderIntegrationTests: `DynamicMaterialTextureWait`(焼き直した欄を RT のベースカラーの所在が指す)。

## 7. 未対応・既知の差

- §2.1 の形に合わないベースカラー / マスク(乗算以外の頂点カラー・UV の変換・lerp・加算・テクスチャ 2 枚 …)は、マテリアルのヒット面の焼き
  (`Docs/Design/RtSurfaceBake.md`。2026-10-09)が焼き上がるまでの間だけ灰・不透明。焼いた後はマテリアルの式を UV 空間で評価した値。
- RT はマテリアルのサンプラ override(アドレス・フィルタ)を見ない(静的 LinearWrap)。
- 半透明(Translucent/Additive)のサブメッシュはレイが素通りする(`materialFlags` bit12 `kShadeFlagTranslucent`。候補として返して
  確定しない。含むインスタンスは ForceOpaque を外す)。ラスタで影を落とさず G-Buffer に載らないのと揃える(2026-10-09。それまでは
  不透明の灰色の板として当たり、窓のガラスが GI の光を遮っていた = UeSceneComparison_Findings F-022)。屈折・色付きの透過は未対応。
- 両面マテリアル(`MeshMaterialBinding::twoSided`)はヒット表の `materialFlags` bit7(`kShadeFlagTwoSided`)に載る。
  「ジオメトリの内側」の判定は `RtHitIsInsideGeometry`(片面の裏面だけ)で、GI プローブのベイク・更新はこれで validity の減点・
  距離の短縮・位置補正の押し出しを決める(2026-10-08。巻き順だけで判定していた頃は、カーテンの裏のプローブが真っ黒な「壁の中」になり
  受光面に黒い楕円が出た)。パストレーサ・DebugView は未対応(裏面の扱いは従来のまま)。

- 地形ノード・海のクリップマップ(頂点差し替えのインスタンス)は TLAS から除外(per-node BLAS は未実装)。
- 変化のあったフレームは全インスタンスで作り直す(§1.2)。変わったインスタンスだけを直す差分の適用(handle → TLAS の行の常駐表・
  BLAS の参照カウント・GPU バッファ入力の BuildTlas・TLAS の refit)は未実装(動くものの多いシーン・スキンのあるシーンで効く。
  DGI の D8 と同じ土台)。
- プロシージャル AABB の BLAS、加速構造の GPU アドレス、外部スクラッチは持たない。
