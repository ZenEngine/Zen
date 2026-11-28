#include "PipelineCommon.h"
#include "../Shadow/CascadedShadowRenderer.h"
#include "../Shadow/LocalShadowRenderer.h"
#include "../RayTracing/GiProbeVolume.h"
#include "../Debug/DebugViewPass.h" // DebugViewMode
#include <ZnRenderCore/RenderView.h>
#include <ZnCore/Math/Vector4.h>
#include <algorithm>
#include <cstring>

namespace zen
{
	CVarInt GCVarHzbMip(u8"r.Hzb.Mip", 0, u8"Hi-Z 可視化で表示するミップレベル(0=最詳細)");
	CVarInt GCVarAutoExposure(u8"r.AutoExposure", 1, u8"自動露出: 0=Manual へ強制(ExposureParams.manualEV100 を使う) 1=設定に従う");
	CVarFloat GCVarExposureCompensation(u8"r.AutoExposure.Compensation", 0.0f,
		u8"露出補正(EV。+で明るく)。シーンごとの見た目チューニング用");
	CVarInt GCVarSkyLight(u8"r.SkyLight", 1, u8"スカイライト(空からのIBL): 0=Off 1=On");
	CVarInt GCVarSsaoQuality(u8"r.SSAO.Quality", 2, // 既定 Medium(2 スライス×2 ステップ)。High はフル解像度だと
		// 3K で 2.4ms・遅延ライティングの 1.8 倍を食っていた(2026-09-09 実測)。
		u8"SSAO: 0=Off 1=Low 2=Medium 3=High 4=Ultra");
	// 既定 0 = GTAO(従来の画を変えない)。1 は円形の遮蔽物に対する画面空間レイトレース(CORTAO の移植。CircularOccluderAoPass)。
	// 品質(r.SSAO.Quality)の意味は手法ごと: GTAO = スライス × ステップ、1 = 画素あたりの標本数 8 / 12 / 16 / 32。
	CVarInt GCVarSsaoMethod(u8"r.SSAO.Method", 0,
		u8"SSAO の手法: 0=GTAO(既定。地平線の角度) 1=円形遮蔽物のレイトレース(CORTAO。調整は r.SSAO.Occluder.*。雑音は TAA などのテンポラル蓄積が均す前提)");
	// 既定 Off: Sponza 1080p(SSAO High + 影 + DOF + MB)の交互測定で async 化は +0.1ms **悪化**(3.05 → 3.15ms。フェンス/別サブミット/
	// handoff バリアの固定費が、3ms 級のフレームでは重なりの利得を上回る)。AsyncComputeBenchmark で再測定して得が出る構成でだけ On にする。
	CVarInt GCVarSsaoAsync(u8"r.SSAO.Async", 0,
		u8"SSAO を compute キューで積む: 0=Off(既定。実測で得なし) 1=On(SSAO ノードは Shadow の前に置かれ、CSM/ローカルシャドウのラスタと重なる)");
	CVarInt GCVarSsr(u8"r.SSR", 1, u8"Screen-Space Reflections: 0=Off 1=On");
	CVarInt GCVarDecal(u8"r.Decal", 1, u8"G-Buffer デカール: 0=Off 1=On");
	CVarInt GCVarSss(u8"r.SSS", 1, u8"肌のサブサーフェス散乱: 0=Off 1=On");
	CVarInt GCVarSpecularAa(u8"r.SpecularAA", 1,
		u8"幾何スペキュラ AA(未解像の法線分散を粗さへ畳む)の全体スイッチ: 0=Off 1=On(掛けるのは出力ノードの Specular Anti-Aliasing を On にしたマテリアルと水面だけ)");
	CVarFloat GCVarSpecularAaStrength(u8"r.SpecularAA.Strength", 1.0f,
		u8"幾何スペキュラ AA の強度(1 = 論文どおり。上げるとちらつきは減るが遠景が鈍る)");
	CVarInt GCVarShadow(u8"r.Shadow", 1, u8"太陽のカスケードシャドウ: 0=Off 1=On");
	CVarInt GCVarShadowMeshlet(u8"r.Shadow.Meshlet", 1,
		u8"シャドウのメッシュレット GPU 駆動描画(r.VisBuffer 有効時のみ): 0=レガシー packet 1=meshlet");
	// 既定 2 = 2 影テクセル(2026-11-03。MeshletCookQuality.md §74・§75)。基準 =「影の LOD の差が、主ビューで許している LOD の差
	// (主ビューの T 0 対 既定)の 10% 以下」。直接光だけの画・葉を除く diff32 で c01 9% / c02 14% / c03 0%、c01 の GPU −0.45 ms。
	// 経緯: 2026-10-10 に 0 → 1(主ビューの 1 px と同じ基準)。0 は c01 で影の三角形が 4.6 倍・影 34.8 → 9.9 ms(MeshletShadowMasked.md §3.4)。
	// 2026-11-07: cook の段の誤差を max で積む(MeshletCookQuality.md §99)ようになり、同じ影の画質になる値は 2 → 1(§94.3。c02 は 1 でも少し粗い側)。
	CVarFloat GCVarShadowMeshletLodError(u8"r.Shadow.Meshlet.LodPixelError", 1.0f,
		u8"シャドウ meshlet の LOD 誤差閾値(シャドウテクセル)。1 = 1 影テクセル(既定。max で積む cook での 2026-11-06 までの 2 と同じ画質)。"
		u8"0 = 誤差0の切り口(誤差0の粗い祖先も許す)");
	// 既定 0 = 葉も r.Shadow.Meshlet.LodPixelError と同じ。c01 の GPU 時間は Masked(葉)の影の費用が主因(MeshletCookQuality.md §46)なので、
	// 葉だけ粗い切り口にして影の費用と画の差を測る(§48)。
	CVarFloat GCVarShadowMeshletLodErrorMasked(u8"r.Shadow.Meshlet.LodPixelError.Masked", 0.0f,
		u8"Masked(アルファテスト)のスロットを含むインスタンスだけのシャドウ meshlet の LOD 誤差閾値(シャドウテクセル)。"
		u8"0 = r.Shadow.Meshlet.LodPixelError と同じ(既定)。> 0 でそのインスタンスだけこの値");
	// 既定 1(2026-11-03 ユーザー承認)。Venice c01〜c03 で影の残るクラスタ −11〜−29%・GPU −0.34〜−0.79 ms・画は受光面の判定なしと同じ
	// (ShadowReceiverReprojectionGpuFit.md §9・MeshletCookQuality.md §78.4)。
	CVarInt GCVarShadowMeshletOcclusionReceiverSlices(u8"r.Shadow.Meshlet.Occlusion.ReceiverSlices", 1,
		u8"r.Shadow.Meshlet.Occlusion 2 の受光面を、その画素が引くカスケード(ビュー深度のスライス k と、境目の帯・逃がし先の k + 1)にだけ印す: "
		u8"0=入る全カスケードへ 1=スライスだけ(既定。内側のカスケードが受け持つ受光面に落ちる影のキャスターを外側で落とす。GPU フィット SDSM のときだけ) "
		u8"2=スライス k だけ(検査用の負例 = 境目の帯の影が欠ける。RenderCheck の PL_ShadowCascadeBand)");
	CVarInt GCVarShadowMeshletHierarchyOcclusion(u8"r.Shadow.Meshlet.HierarchyOcclusion", 0,
		u8"CSM カスケードの木のノードを受光面の HZB(r.Shadow.Meshlet.Occlusion 2)で判定する: 0=しない(既定。受光面はクラスタで判定) "
		u8"1=ノードで判定し隠れた枝を捨てる(描く集合は 0 と同じ)。Docs/Design/MeshletHierarchyCull.md §10");
	CVarInt GCVarShadowMeshletAsync(u8"r.Shadow.Meshlet.Async", 1,
		u8"シャドウ meshlet のカリング/受光面 HZB を async compute で並走: 0=Off 1=On(履歴二相 mode 1 は対象外)");
	CVarInt GCVarMeshletHierarchyCull(u8"r.Meshlet.HierarchyCull", 1,
		u8"メッシュレットの階層カリング(主ビュー・影): 0=予約した全スロットを判定(従来) "
		u8"1=木の段ごとの走査で判定する仕事を絞り、スロットの bit から詰める(既定。結果は 0 と同じ。Venice c01 で −0.4 ms) "
		u8"2=木の経路だが枝を捨てない(切り分け用)。Docs/Design/MeshletHierarchyCull.md §8");
	// 既定 2(2026-11-03 ユーザー承認)。Venice c01〜c03 で GPU −0.14〜−0.28 ms・描く集合は 0 と同じ・プールが足りないときもポップインは 0 と同じ分布
	// (MeshletHierarchyCull.md §9.4・MeshletCookQuality.md §77.2・§78.3)。
	CVarInt GCVarMeshletHierarchyCullOcclusion(u8"r.Meshlet.HierarchyCull.Occlusion", 2,
		u8"主ビューの木のノード(根 = インスタンス)の遮蔽(木の経路の二相だけ。描く集合は 0 と同じ): 0=しない(遮蔽はクラスタで判定) "
		u8"1=相 1 で前フレームの Hi-Z に隠れたノードを退避し、相 2 で判定し直す(ページ化メッシュは対象外) "
		u8"2=ページ化メッシュも対象(既定。隠れたままのページ化ノードは判定せずに辿り、常駐ページに使用の印を付け続ける) "
		u8"3=2 と同じだが印を付けない(計測用)。Docs/Design/MeshletHierarchyCull.md §9");
	CVarInt GCVarShadowMeshletUnorderedSlots(u8"r.Shadow.Meshlet.UnorderedSlots", 1,
		u8"CSM カスケードのカリングのスロット確保: 0=決定的なスキャン + 二分探索 1=順序なし(wave のアトミック + スロット表。"
		u8"深度だけなので結果は同じ。Docs/Design/MeshletUnorderedSlotAlloc.md)");
	CVarInt GCVarShadowMeshletSwRaster(u8"r.Shadow.Meshlet.SwRaster", 0,
		u8"CSM カスケードの不透明クラスタを compute の SW ラスタ(32bit アトミックの深度)で描く: 0=Off(HW メッシュシェーダ) "
		u8"1=On(小さいクラスタだけ SW・大きいクラスタと Masked は HW。Docs/Design/MeshletShadowMasked.md §3.7)");
	CVarInt GCVarShadowMeshletSwRasterWavePack(u8"r.Shadow.Meshlet.SwRaster.WavePack", 0,
		u8"影の SW ラスタ(r.Shadow.Meshlet.SwRaster 1): 0=32 レーンで 1 クラスタ(既定) 1=1 グループ 4 クラスタを wave 内で詰める"
		u8"(結果はバイト一致。Docs/Design/RenderPipeline.md §2-1-l)");
	CVarInt GCVarShadowMeshletSwRasterScanline(u8"r.Shadow.Meshlet.SwRaster.Scanline", 0,
		u8"影の SW ラスタ(r.Shadow.Meshlet.SwRaster 1): 0=三角形の矩形の全テクセルを辺関数で判定(既定) 1=wave の中に x 幅 5 テクセル以上の"
		u8"三角形があれば行ごとの x の区間だけを書く(結果はバイト一致。Docs/Design/RenderPipeline.md §2-1-l)");
	CVarFloat GCVarShadowMeshletSwPixelThreshold(u8"r.Shadow.Meshlet.SwPixelThreshold", 8.0f,
		u8"影の SW ラスタへ振り分けるクラスタの投影半径の上限(シャドウテクセル)。これ未満を SW、以上を HW");
	CVarFloat GCVarShadowMeshletMinContribution(u8"r.Shadow.Meshlet.MinContribution", 0.0f,
		u8"影(CSM カスケード)の寄与カリング: 投影した境界球の直径がこのシャドウテクセル数未満のインスタンス / クラスタを描かない。0 = 無効");
	// 既定 2(2026-10-13 に 0 から変えた): Venice c01 で影の三角形 3,097 万 → 1,168 万・ShadowCascade −5 ms。深度に無い受光面
	// (半透明・水面・粒・髪)は散布の前に格子へ印す(r.Shadow.Meshlet.Occlusion.ForwardReceivers)= 0 と 2 で影が同じになる
	// (RenderCheck shadow-occlusion-equivalence。Docs/Design/ShadowReceiverReprojectionGpuFit.md §7・§8)。
	CVarInt GCVarShadowMeshletOcclusion(u8"r.Shadow.Meshlet.Occlusion", 2,
		u8"CSM カスケードのメッシュレットオクルージョン: 0=Off 1=二相(前フレームシャドウ HZB。SPD 固定費あり。GPU フィット SDSM 時は無効) "
		u8"2=シーン深度再投影(既定。GDC2026 Anvil 型。単相・SPD はシャドウの 1/16 面積。GPU フィット SDSM でも動く。"
		u8"深度に無い受光面 = 半透明・水面・粒・髪は r.Shadow.Meshlet.Occlusion.ForwardReceivers で格子へ印す。体積霧は印さない)");
	CVarInt GCVarShadowMeshletOcclusionForwardReceivers(u8"r.Shadow.Meshlet.Occlusion.ForwardReceivers", 1,
		u8"r.Shadow.Meshlet.Occlusion 2 で深度に無い受光面を受光面の格子へ印す: 0=印さない(切り分け用。半透明・水面・粒・髪に"
		u8"落ちるはずの影が欠ける) 1=印す(既定。半透明・水面 = 主ビューで面をラスタ / 粒・髪 = 境界箱)");
	// 既定 5: 影の参照が受光点から横へ届く距離 = 法線オフセット 1.5(r.Shadow の normalBiasScale)+ PCF のタップ半径 2 + 比較の双線形 1 ≈ 4.5
	// 影テクセル。0 では Venice の c01 で 9 画素・c03 で 7 画素(最大 16/255)が Occlusion 0 と違った(ShadowReceiverReprojectionGpuFit.md §8)。
	CVarInt GCVarShadowMeshletOcclusionReceiverReach(u8"r.Shadow.Meshlet.Occlusion.ReceiverReachTexels", 5,
		u8"r.Shadow.Meshlet.Occlusion 2 の受光面を広げる距離(影テクセル)。影の参照(法線オフセット + PCF + 双線形)が受光点から横へ届く分。"
		u8"0 = 広げない(切り分け用。影の縁が 0 と違いうる)");
	CVarInt GCVarVisBuffer(u8"r.VisBuffer", 1, u8"メッシュレット GPU 駆動 + VisBuffer: 0=Off(レガシー G-Buffer。地形/海洋は Default マテリアル外見になる) 1=On(既定)");
	// 既定 1.0(2026-11-04 ユーザー決定): 画質の基準を UE の既定に合わせる。AA 無し・G-Buffer の最終法線(法線マップ込み)で、
	// それぞれ自分の細かい画(Zen = T 0.2 / UE = MaxPixelsPerEdge 0.25)からの離れ方(diff8 / diff32)が UE の既定(MaxPixelsPerEdge 1)と
	// 同じになる T は c01 1.1〜1.3 / c02 1.0〜1.2 / c03 1.0。どのカメラでも UE より崩れない値として 1.0(MeshletCookQuality.md §84.1・§85)。
	// 経緯: 2026-10-14 から 0.8(Zen の LOD0 と UE の最細を直接比べ、diff8 と diff32 の両方が UE の既定以下になる最も粗い点。§27・§28.8)。
	// 2026-11-07: cook の段の誤差を max で積む(MeshletCookQuality.md §99)ようになり、1.0 と同じ画質(diff8)になる値は c01 0.734 / c02 0.753 / c03 0.717 → 0.73(§94.3)。
	// 画質の基準(UE の既定と同じ崩れ方)は変えていない。誤差の値が小さく付くようになった分だけ T を下げる。
	CVarFloat GCVarVisBufferLodError(u8"r.VisBuffer.LodPixelError", 0.73f,
		u8"LOD 選択の許容スクリーン誤差(px)。0 以下で常に LOD0。既定 0.73 = max で積む cook(§99)で、自分の細かい画からの離れ方が UE の既定"
		u8"(MaxPixelsPerEdge 1)を超えない値(Venice c01〜c03。MeshletCookQuality.md §84.1・§85・§94.3)");
	CVarInt GCVarVisBufferOcclusion(u8"r.VisBuffer.Occlusion", 1,
		u8"VisBuffer GPU オクルージョンカリング(前フレーム Hi-Z): 0=Off 1=On");
	CVarInt GCVarVisBufferOcclusionTwoPhase(u8"r.VisBuffer.Occlusion.TwoPhase", 1,
		u8"VisBuffer 二相オクルージョン(Phase B): 0=単相(Phase A) 1=二相(既定)");
	// 既定 1 = 粗い mip でも判定する。32(旧既定)は 2026-07 の過剰カリング(粗い mip で可視物が消え続ける)の緩和策だった。
	// 2026-10-01 に Sponza 5 視点で 1 にしても二相・単相ともオクルージョン OFF と絵が変わらないこと、視点 a で遮蔽判定
	// 47 → 80 クラスタに増えることを確かめて下げた(テスト StaticCameraOcclusionConvergesToNoOcclusionAtFinestThreshold)。
	CVarInt GCVarVisBufferOcclusionMinTexels(u8"r.VisBuffer.Occlusion.MinHzbTexels", 1,
		u8"メインビューの occlusion をスキップする粗さ閾値(この mip で HZB がこの値未満なら可視扱い)。1=常に判定(既定) 大=保守的");
	// 既定 1(2026-11-03。旧既定 32 は受光面の再投影より前の前提のまま残っていた)。1 にすると受光面の HZB で落ちるクラスタが 10〜23% 増え、GPU −0.22〜−0.34 ms
	// (Venice c01〜c03・ABBA)。影は受光面の判定を切った画と差 ≤ 1/255(止まった画・カメラを動かした 49 フレーム × Venice / Sponza / distant-shadows。
	// MeshletCookQuality.md §76.1・§77.1)。
	CVarInt GCVarShadowMeshletOcclusionMinTexels(u8"r.Shadow.Meshlet.Occlusion.MinHzbTexels", 1,
		u8"シャドウ meshlet の occlusion をスキップする粗さ閾値(r.VisBuffer.Occlusion.MinHzbTexels のシャドウ版)。1=常に判定(既定) 大=保守的");
	CVarInt GCVarVisBufferClusterLod(u8"r.VisBuffer.ClusterLod", 1,
		u8"クラスタ LOD DAG cut: 0=LOD0を要求(未常駐は代用、旧cookは誤差0の切り口) 1=per-cluster cut(近細/遠粗)");
	CVarInt GCVarVisBufferSwRaster(u8"r.VisBuffer.SwRaster", 0,
		u8"VisBuffer ソフトウェアラスタ(Nanite 型・要 Int64Atomics): 0=Off(HW) 1=全 SW 2=ハイブリッド(小=SW/大=HW)");
	CVarInt GCVarVisBufferSwRasterWavePack(u8"r.VisBuffer.SwRaster.WavePack", 0,
		u8"ハイブリッド(r.VisBuffer.SwRaster 2)の SW ラスタ: 0=1 グループ 1 クラスタ(既定) 1=1 グループ 4 クラスタを wave 内で詰める"
		u8"(三角形の少ないクラスタでレーンを遊ばせない。結果はバイト一致。Docs/Design/RenderPipeline.md §2-1-l)");
	CVarInt GCVarVisBufferSwRasterScanline(u8"r.VisBuffer.SwRaster.Scanline", 0,
		u8"SW ラスタ(r.VisBuffer.SwRaster 1 / 2): 0=三角形の矩形の全画素を辺関数で判定(既定) 1=wave の中に x 幅 5 画素以上の三角形があれば"
		u8"行ごとの x の区間だけを書く(結果はバイト一致。Docs/Design/RenderPipeline.md §2-1-l)");
	CVarFloat GCVarVisBufferSwPixelThreshold(u8"r.VisBuffer.SwPixelThreshold", 8.0f,
		u8"ハイブリッド SW/HW 分類閾値(px)。投影半径がこれ未満のクラスタは SW ラスタ、以上は HW");
	CVarInt GCVarBloom(u8"r.Bloom", 1, u8"Bloom(しきい値なしピラミッド): 0=Off(strength 0 へ) 1=設定に従う");
	// 既定 Off: 同上の交互測定で +0.09ms 悪化(3.05 → 3.13ms)。ピラミッド(0.2ms 級)の重なり利得よりキュー跨ぎの固定費が大きい。
	CVarInt GCVarBloomAsync(u8"r.Bloom.Async", 0,
		u8"Bloom のピラミッドを compute キューで DOF/モーションブラーと重ねる: 0=Off(既定。実測で得なし。DOF 後に一括) 1=On(入力は DOF 前の HDR)");
	CVarInt GCVarLocalExposure(u8"r.LocalExposure", 1, u8"ローカル露出: 0=Off(strength 0 へ) 1=設定に従う 2=強制 On(strength 1。他の値は設定のまま)");
	CVarInt GCVarLocalExposureDebugView(u8"r.LocalExposure.DebugView", 0,
		u8"ローカル露出のデバッグ表示: 0=Off 1=補正量(灰=0・上限で頭打ちは赤) 2=base 3=detail(統計の無い画素は青)");
	CVarInt GCVarDof(u8"r.DOF", 1, u8"被写界深度: 0=Off(amount 0 へ) 1=設定に従う 2=強制 On(amount 1 + r.DOF.* の値)");
	CVarFloat GCVarDofFocusDistance(u8"r.DOF.FocusDistance", 5.0f, u8"強制 On 時の合焦距離(m)");
	CVarFloat GCVarDofFStop(u8"r.DOF.FStop", 2.8f, u8"強制 On 時の F 値");
	CVarFloat GCVarDofFocalLength(u8"r.DOF.FocalLength", 50.0f, u8"強制 On 時の焦点距離(mm)");
	CVarInt GCVarDofDebugView(u8"r.DOF.DebugView", 0, u8"DOF デバッグ: 0=通常 1=CoC(R=near G=far)");
	CVarInt GCVarDofTemporal(u8"r.DOF.Temporal", 1, u8"DOF far/near 層の時間蓄積: 0=Off 1=On");
	CVarInt GCVarDofScatter(u8"r.DOF.Scatter", 1, u8"DOF 輝点 scatter(残差スプライト): 0=Off 1=On");
	CVarInt GCVarMotionBlur(u8"r.MotionBlur", 1, u8"モーションブラー: 0=Off(amount 0 へ) 1=設定に従う 2=強制 On(amount 1 + r.MotionBlur.* の値)");
	CVarFloat GCVarMotionBlurShutter(u8"r.MotionBlur.Shutter", 0.5f, u8"強制 On 時のシャッター開放割合(0.5=180°)");
	CVarInt GCVarMotionBlurDebugView(u8"r.MotionBlur.DebugView", 0, u8"モーションブラーデバッグ: 0=通常 1=速度(RG=|v| B=タイル最大)");
	CVarInt GCVarOcean(u8"r.Ocean", 1, u8"FFT 海洋: 0=Off(cut を空にする) 1=On");
	CVarInt GCVarRiver(u8"r.River", 1, u8"川の水面(TerrainSplineComponent River の帯メッシュ。River.md): 0=描かない 1=On");
	CVarInt GCVarRiverFlowBake(u8"r.River.FlowBake", 1, u8"川の焼いた流れ(LBM-SWE + 格子泡。River.md §7)を使う: 0=解析の流れ(比較用) 1=On");
	CVarInt GCVarRiverProfileDisable(u8"r.River.ProfileDisable", 0,
		u8"計測用: 川の要素別無効化(ビット和。見た目は壊れる): 1=FBM 波 2=泡テクスチャ 4=頂点変位 8=焼いた流れの参照 16=コースティクス 32=断面の表(落水・白波)");
	CVarInt GCVarRiverDebugView(u8"r.River.DebugView", 0, u8"川のデバッグ表示: 0=通常 1=流れ(R=along G=across B=逆流) 2=泡の濃度 3=焼きの被覆 4=乱れ(FBM の穏やか↔急流) 5=水面の盛り上がり(赤=上 青=下) 6=変位パーティクルの高さ(赤=上 青=下 緑=泡) 7=断面の表(赤=落水 緑=白波)");
	CVarInt GCVarOceanResolution(u8"r.Ocean.Resolution", 0, u8"FFT 解像度の上書き(0=コンポーネント値 / 128 / 256 / 512)");
	CVarInt GCVarOceanDebugView(u8"r.Ocean.DebugView", 0, u8"海洋デバッグ表示: 0=通常 1=変位 2=foam");
	CVarInt GCVarOceanForward(u8"r.Ocean.Forward", 1,
		u8"海洋の半透明 forward(屈折/吸収/水中色。M2): 0=不透明 VisBuffer(旧経路) 1=半透明");
	CVarInt GCVarOceanQuality(u8"r.Ocean.Quality", 1, // 既定 Medium: AAA の海は N=256 が標準(512 は過剰)・遠景は間引く
		u8"海洋の品質段階: 0=Low(N≤128・遠景ノード 4 フレームに 1 回) 1=Medium(N≤256・2 フレームに 1 回) 2=High(毎フレーム)");
	CVarInt GCVarOceanHiZ(u8"r.Ocean.HiZ", 1, u8"水面 SSR の Hi-Z トレース: 0=線形フォールバック 1=不透明深度の Hi-Z で画面全域");
	CVarInt GCVarOceanReflection(u8"r.Ocean.Reflection", 1,
		u8"水面 SSR: 0=Off(IBL のみ。反射のコスト比較用) 1=r.Ocean.Quality に従う");
	CVarInt GCVarOceanAerialPerspective(u8"r.Ocean.AerialPerspective", 1, u8"水面に大気パースペクティブ LUT を掛ける: 0=Off 1=On");
	CVarInt GCVarOceanSkirt(u8"r.Ocean.Skirt", 1, u8"水平線スカート(96km 被覆の外側の平板): 0=Off 1=On");
	CVarInt GCVarOceanProfileDisable(u8"r.Ocean.ProfileDisable", 0,
		u8"計測用: 水面シェーディング要素のビット無効化(1=屈折 2=太陽の影 4=IBL/プローブ 8=ローカルライト 16=大気/霧 "
		u8"32=空SH 64=太陽鏡面 128=スペキュラAA / 256=泡レース 512=泡全体 1024=カスケード0のみ 2048=傾き分散表)。見た目は壊れる");
	CVarFloat GCVarOceanMeshPixelsPerQuad(u8"r.Ocean.MeshPixelsPerQuad", 16.0f, // 1080p/60° で 117 ノード・96 万三角形(12 だと s 1.22 ≈ 320 ノード・260 万)
		u8"水面メッシュの目標密度(1 quad の投影 px)。LOD の分割距離を解像度/FOV から決める。小さいほど細かく重い。0 = コンポーネントの lodDistanceScale のみ");
	CVarFloat GCVarShadowDistance(u8"r.Shadow.Distance", 60.0f, u8"シャドウの最大距離(m)。以遠はフェード(遠景影が有効なら遠景へつなぐ)");
	// 遠景影(Docs/Design/DistantShadows.md): 近景 CSM の外側を地形だけの正射影深度 1 枚で受ける。
	CVarInt GCVarShadowFar(u8"r.Shadow.Far", 1, u8"遠景影(地形カスケード): 0=Off 1=On");
	CVarFloat GCVarShadowFarDistance(u8"r.Shadow.FarDistance", 1500.0f, u8"遠景影の受光範囲(カメラ中心の半径 m。一辺 = 2 倍)。末尾 10% でフェード");
	CVarFloat GCVarShadowFarNormalBias(u8"r.Shadow.Far.NormalBias", 1.0f, u8"遠景影の法線オフセット = テクセルサイズ × これ");
	CVarFloat GCVarShadowFarReceiverHeight(u8"r.Shadow.Far.ReceiverHeight", 300.0f, u8"遠景影で地形より高い受光面(建物・橋)のための深度余白(m)");
	CVarFloat GCVarShadowFarCasterReach(u8"r.Shadow.Far.CasterReach", 8000.0f, u8"遠景影のキャスタ収集を太陽側へ延ばす上限(m)");
	CVarInt GCVarShadowVisualize(u8"r.Shadow.Visualize", 0,
		u8"カスケード可視化(色分けティント 0=赤 1=緑 2=青 3=黄): 0=Off 1=On");
	CVarInt GCVarShadowSdsm(u8"r.Shadow.SDSM", 1,
		u8"SDSM(深度リダクションでカスケードを可視深度へタイトフィット): 0=Off 1=On");
	CVarInt GCVarShadowSdsmGpu(u8"r.Shadow.SDSM.Gpu", 1,
		u8"真 SDSM(GPU カスケードフィット・遅延ゼロ): 0=CPU readback(3F 遅延+ガード) 1=GPU フィット");
	// 影のキャッシュ(Docs/Design/ShadowCache.md。段階 1 = 2026-10-13)。既定 0 = 今の SDSM(クリップマップは解像度が違う = 既存の
	// Golden に差が出るので、既定の切り替えは差分画像を添えてユーザーが決める)。
	CVarInt GCVarShadowCache(u8"r.Shadow.Cache", 0,
		u8"太陽の影: 0=カスケード(SDSM。既定) 1=世界固定のクリップマップ(毎フレーム全部描く) "
		u8"2=クリップマップ + 静的なキャスターのキャッシュ(汚れたタイルだけ描き直す。Docs/Design/ShadowCache.md)");
	CVarInt GCVarShadowCacheForceRebuild(u8"r.Shadow.Cache.ForceRebuild", 0,
		u8"r.Shadow.Cache 2 で毎フレーム全タイルを汚して描き直す(キャッシュあり / なしの同値の比較用): 0=Off 1=On");
	// 1 回だけの操作なので CVar ではなくコマンド(以前は「値を変えたら捨てる」CVar で、値そのものに意味が無かった)。
	std::atomic<uint32_t> GShadowCacheInvalidateCounter{ 0 };
	ConsoleCommand GCmdShadowCacheInvalidate{
		u8"r.Shadow.Cache.Invalidate",
		u8"影のキャッシュの全段を一度捨てる(次に描くフレームで作り直す)",
		[](Span<const StringView>)
		{
			GShadowCacheInvalidateCounter.fetch_add(1, std::memory_order::relaxed);
		}
	};
	CVarInt GCVarShadowCacheSettleFrames(u8"r.Shadow.Cache.SettleFrames", 60,
		u8"動いた物を静的な層へ戻すまでの、動かなかったフレーム数");
	CVarInt GCVarShadowCacheDebugSkipStaticRedraw(u8"r.Shadow.Cache.Debug.SkipStaticRedraw", 0,
		u8"検査の自己検証: 1 = 汚れたタイルを空にするだけで静的なキャスターを描かない(静的な影が消える = 同値の検査が働くことの確認)");
	// 影の Masked の切り抜きを mip tail(常に常駐する粗い mip)でクランプする(ShadowCache.md §14.2 の (b)。既定 0 = 今の挙動)。
	// 影がテクスチャのストリーミングに左右されなくなり、影のキャッシュ(r.Shadow.Cache 2)は mip の変化で Masked の静的なキャスターを
	// 描き直さない。主ビューは変わらない。マスクの PS は cook 産なので、効くのはこの変更の後に cook したマテリアルだけ。
	CVarInt GCVarShadowMaskedTailMips(u8"r.Shadow.Masked.TailMips", 0,
		u8"影の Masked の切り抜きを mip tail でクランプする(影がストリーミングに左右されない。キャッシュは mip の変化で描き直さない): 0=Off(既定) 1=On");
	CVarInt GCVarDebugInjectNaN(u8"r.Debug.InjectNaN", 0,
		u8"検査の自己検証: 1 = 遅延ライティングが画面中央の 1 画素に NaN を書く(RenderCheck gpu-validation の numericCheckInjected)");
	CVarInt GCVarDebugLightingSpheres(u8"r.DebugLightingSpheres", 0,
		u8"ライティング参照スフィア: 0=Off 1=鏡面 2=Diffuse+Specular 3=roughnessグラデ列");
	CVarInt GCVarAA(u8"r.AA", 1, u8"アンチエイリアシング: 0=Off 1=TAA 2=FXAA 3=External(外部テンポラルアップスケーラのノードが担う。r.XeSS 等)");
	CVarInt GCVarPathTracerBounces(u8"r.PathTracer.Bounces", 4,
		u8"パストレーサの最大バウンス数(1=直接光のみ)");
	CVarFloat GCVarPathTracerClamp(u8"r.PathTracer.Clamp", 0.0f,
		u8"パス放射輝度の上限(ファイアフライ抑制。0=クランプなし=完全無バイアス)");
	CVarInt GCVarHistoryDebug(u8"r.HistoryDebug", 0,
		u8"履歴バッファ検証: 0=Off 1=Accumulate(残像) 2=ReprojectedAccumulate(再投影蓄積)");
	CVarInt GCVarCloudForceScene(u8"r.VolumetricClouds.ForceScene", 0,
		u8"デバッグ: 1 でシーン側の雲無効設定(プレビュー等)と VolumetricCloudComponent 不在を無視して既定パラメータで雲と雲影を積む");
	CVarInt GCVarVolumetricFog(u8"r.VolumetricFog", 1, u8"Volumetric Fog(froxel): 0=Off 1=On");
	CVarInt GCVarFogDebugView(u8"r.Fog.DebugView", 0, u8"フォグのデバッグ表示: 0=通常 1=透過率 2=in-scatter 3=密度");
	CVarInt GCVarVolumetricClouds(u8"r.VolumetricClouds", 1,
		u8"ボリューメトリック雲: 0=Off 1=On 2=DimensionalProfile可視化 3=NoiseComposite可視化 4=Density可視化");
	CVarInt GCVarClusteredLighting(u8"r.Lighting.Clustered", 1,
		u8"Clustered Deferred のポイントライトカリング: 0=Off(全画素ブルート) 1=On(froxel リスト)");
	CVarInt GCVarSelectionOutline(u8"r.SelectionOutline", 1, u8"選択アウトライン表示: 0=Off 1=On");

	AaMode GetAaMode()
	{
		const int32_t v{ GCVarAA.Get() };
		return (v >= 0 && v <= 3) ? static_cast<AaMode>(v) : AaMode::Off;
	}

	AaMode EffectiveAaMode(const RenderViewSettings& settings)
	{
		return settings.IsShown(ShowFlags::AntiAliasing) ? GetAaMode() : AaMode::Off;
	}

	AaMode EffectiveAaMode(const RenderView& view)
	{
		return EffectiveAaMode(view.Settings());
	}

	uint32_t TemporalNoiseIndex(const RenderView& view)
	{
		return TemporalNoiseIndexFor(EffectiveAaMode(view), view.TemporalAccumulationActive(), view.FrameIndex());
	}

	bool TemporalAccumulationRuns(const RenderView& view)
	{
		const AaMode mode{ EffectiveAaMode(view) };
		return mode == AaMode::Taa || (mode == AaMode::External && view.TemporalAccumulationActive());
	}

	bool IsOrthographicView(const RenderView& view)
	{
		return view.IsOrthographic();
	}


	void ApplyFarShadowLightingParams(ShadowLightingParams& params, const FarShadowOutput& farShadow)
	{
		if (!farShadow.valid)
		{
			return;
		}
		params.farValid = true;
		params.farViewProj = farShadow.viewProj;
		params.farDistance = farShadow.distance;
		params.farNormalBiasWorld = farShadow.normalBiasWorld;
		params.farInvResolution = 1.0f / static_cast<float>((std::max)(farShadow.resolution, 1u));
	}

	ShadowLightingParams MakeShadowLightingParams(CascadedShadowRenderer& csm,
		LocalShadowRenderer& local, const uint32_t debugCascades)
	{
		ShadowLightingParams params{};
		params.normalBiasScale = csm.Settings().normalBiasScale;
		params.distance = csm.Settings().distance;
		params.invResolution = 1.0f / static_cast<float>(csm.Settings().resolution);
		params.debugCascades = debugCascades;
		params.spotInvResolution = 1.0f / static_cast<float>(local.Settings().spotResolution);
		params.spotNormalOffset = local.Settings().spotNormalOffset;
		params.spotNearZ = local.Settings().spotNearZ;
		params.pointBias = local.Settings().pointBias;
		return params;
	}


	void FillShadowLightingConstants(shadergen::gLightingConstantsCB& constants, const ShadowOutput& sunShadow,
		const LocalShadowOutput& localShadow, const ShadowLightingSrvs& srvs, const ShadowLightingParams& params)
	{
		// ---- CSM(count==0 は全フィールド 0 のまま=シェーダ側でシャドウ無効)。 ----
		// 真 SDSM: 有効時 shadowMatrices/TexelSizes/Splits は未充填(シェーダは shadowFitSrv 経由で
		// フィットバッファを読む)。0xFFFFFFFF = 無効(生成構造体はゼロ初期化 = 0 は有効 index)。
		constants.shadowFitSrv = srvs.fit;
		if (sunShadow.count > 0)
		{
			constants.shadowMatrices[0] = sunShadow.cascades[0].viewProj;
			constants.shadowMatrices[1] = sunShadow.cascades[1].viewProj;
			constants.shadowMatrices[2] = sunShadow.cascades[2].viewProj;
			constants.shadowMatrices[3] = sunShadow.cascades[3].viewProj;
			constants.shadowTexelSizes = Vector4f{
				sunShadow.cascades[0].texelWorldSize, sunShadow.cascades[1].texelWorldSize,
				sunShadow.cascades[2].texelWorldSize, sunShadow.cascades[3].texelWorldSize };
			constants.shadowMapIndices[0] = srvs.cascades[0];
			constants.shadowMapIndices[1] = srvs.cascades[1];
			constants.shadowMapIndices[2] = srvs.cascades[2];
			constants.shadowMapIndices[3] = srvs.cascades[3];
			constants.shadowSplits = Vector4f{
				sunShadow.splits[0], sunShadow.splits[1], sunShadow.splits[2], sunShadow.splits[3] };
			constants.shadowRangeNear = sunShadow.rangeNear;
			constants.shadowNearPlane = sunShadow.nearPlane;
			// 世界固定のクリップマップ(Docs/Design/ShadowCache.md §4.5): splits は段の選択の範囲(clip の上限)。
			constants.shadowClipmap = sunShadow.clipmap ? 1u : 0u;
			// 正射影ビュー(線形 reverse-Z)の距離復元。透視は 0 のまま(= near/depth)。
			constants.shadowOrthoFar = sunShadow.orthoFar;
			constants.shadowOrthoRange = sunShadow.orthoRange;
			constants.shadowCascadeCount = sunShadow.count;
			constants.shadowNormalBiasScale = params.normalBiasScale;
			constants.shadowDistance = params.distance;
			constants.shadowInvResolution = params.invResolution;
			constants.shadowDebugCascades = params.debugCascades; // r.Shadow.Visualize
		}
		// ---- 遠景影(地形カスケード)。無効 index を必ず書く(生成構造体のゼロ初期化 = 0 は有効 index)。 ----
		constants.farShadowMapIndices[0] = rhi::InvalidBindlessIndex;
		constants.farShadowMapIndices[1] = rhi::InvalidBindlessIndex;
		constants.farShadowMapIndices[2] = 0u;
		constants.farShadowMapIndices[3] = 0u;
		if (params.farValid && srvs.farShadow != rhi::InvalidBindlessIndex)
		{
			constants.farShadowMatrices[0] = params.farViewProj;
			constants.farShadowMatrices[1] = Matrix44f::Identity;
			constants.farShadowMapIndices[0] = srvs.farShadow;
			constants.farShadowMapIndices[2] = 1u;
			// { 受光箱の半径, フェード開始(末尾 10%), 法線オフセット(ワールド), 1/解像度 }
			constants.farShadowParams = Vector4f{ params.farDistance, params.farDistance * 0.9f, params.farNormalBiasWorld, params.farInvResolution };
		}
		// ---- ローカルライトシャドウ(スポット先頭 4 灯 / ポイント先頭 1 灯)。 ----
		for (uint32_t i{ 0 }; i < localShadow.spotCount; ++i)
		{
			switch (i)
			{
			case 0: constants.spotShadowMatrices[0] = localShadow.spotMatrices[0]; constants.spotShadowMapIndices[0] = srvs.spots[0]; break;
			case 1: constants.spotShadowMatrices[1] = localShadow.spotMatrices[1]; constants.spotShadowMapIndices[1] = srvs.spots[1]; break;
			case 2: constants.spotShadowMatrices[2] = localShadow.spotMatrices[2]; constants.spotShadowMapIndices[2] = srvs.spots[2]; break;
			default: constants.spotShadowMatrices[3] = localShadow.spotMatrices[3]; constants.spotShadowMapIndices[3] = srvs.spots[3]; break;
			}
		}
		constants.spotShadowCount = localShadow.spotCount;
		constants.spotShadowInvResolution = params.spotInvResolution;
		constants.spotShadowNormalOffset = params.spotNormalOffset;
		constants.spotShadowNearZ = params.spotNearZ;
		if (localShadow.pointEnabled)
		{
			constants.pointShadowEnabled = 1u;
			constants.pointShadowBias = params.pointBias;
			constants.pointShadowMapIndices[0][0] = srvs.points[0];
			constants.pointShadowMapIndices[0][1] = srvs.points[1];
			constants.pointShadowMapIndices[0][2] = srvs.points[2];
			constants.pointShadowMapIndices[0][3] = srvs.points[3];
			constants.pointShadowMapIndices[1][0] = srvs.points[4];
			constants.pointShadowMapIndices[1][1] = srvs.points[5];
		}
	}


	ProbeVolumeLightingParams MakeProbeVolumeLightingParams(const GiProbeVolume* const volume)
	{
		ProbeVolumeLightingParams params{};
		if (volume == nullptr || !volume->VolumeSampleReady())
		{
			return params; // シーン無し / 完了前は供給しない(ベイク中は空 SH のまま)
		}
		const GiProbeVolume& bake{ *volume };
		params.indexGridSrv = bake.IndexGridSrv();
		params.indexGridOffset = bake.IndexGridOffsetBytes();
		params.brickMetaSrv = bake.BrickMetaSrv();
		params.brickMetaOffset = bake.BrickMetaOffsetBytes();
		params.poolSrv = bake.PoolSrv();
		params.gridOrigin = bake.GridOrigin();
		params.cellSize = bake.CellSizeWs();
		params.normalBias = bake.NormalBiasWs();
		params.gridCount[0] = bake.CellCounts()[0];
		params.gridCount[1] = bake.CellCounts()[1];
		params.gridCount[2] = bake.CellCounts()[2];
		return params;
	}

	void FillProbeVolumeLightingConstants(shadergen::gLightingConstantsCB& constants, const ProbeVolumeLightingParams& params)
	{
		constants.probeIndexGridIndex = params.indexGridSrv;
		constants.probeIndexGridOffset = params.indexGridOffset;
		constants.probeBrickMetaIndex = params.brickMetaSrv;
		constants.probeBrickMetaOffset = params.brickMetaOffset;
		constants.probePoolIndex = params.poolSrv;
		constants.probeGridOriginWs = params.gridOrigin;
		constants.probeCellSizeWs = params.cellSize;
		constants.probeNormalBiasWs = params.normalBias;
		constants.probeGridCountX = params.gridCount[0];
		constants.probeGridCountY = params.gridCount[1];
		constants.probeGridCountZ = params.gridCount[2];
	}

	// ViewMode(per-view の表示モード=RenderViewSettings)→ バッファ可視化(DebugViewMode=
	// DebugViewPass のシェーダ選択子)の写像。表示の真実は per-view の ViewMode ただ一つ
	// (旧グローバル CVar r.DebugView は廃止し、可視化値も ViewMode へ統合済み)。
	// Lit と Wireframe(専用パス)は 0 = 通常経路。Unlit は DebugView の一モード(アルベド + 空背景)として実装。

	int32_t DebugViewValueFromViewMode(const ViewMode mode) noexcept
	{
		switch (mode)
		{
		case ViewMode::BaseColor:           return static_cast<int32_t>(DebugViewMode::Albedo);
		case ViewMode::WorldNormal:         return static_cast<int32_t>(DebugViewMode::Normal);
		case ViewMode::Roughness:           return static_cast<int32_t>(DebugViewMode::Roughness);
		case ViewMode::Metallic:            return static_cast<int32_t>(DebugViewMode::Metallic);
		case ViewMode::Depth:               return static_cast<int32_t>(DebugViewMode::Depth);
		case ViewMode::Ssao:                return static_cast<int32_t>(DebugViewMode::Ssao);
		case ViewMode::SceneColorHdr:       return static_cast<int32_t>(DebugViewMode::SceneColorHdr);
		case ViewMode::RtAlbedo:            return static_cast<int32_t>(DebugViewMode::RtAlbedo);
		case ViewMode::RtNormal:            return static_cast<int32_t>(DebugViewMode::RtNormal);
		case ViewMode::RtInstance:          return static_cast<int32_t>(DebugViewMode::RtInstance);
		case ViewMode::AmbientSh:           return static_cast<int32_t>(DebugViewMode::AmbientSh);
		case ViewMode::Hzb:                 return static_cast<int32_t>(DebugViewMode::Hzb);
		case ViewMode::Meshlet:             return static_cast<int32_t>(DebugViewMode::Meshlet);
		case ViewMode::PipelineAttribution: return static_cast<int32_t>(DebugViewMode::PipelineAttribution);
		case ViewMode::TriangleDensity:     return static_cast<int32_t>(DebugViewMode::TriangleDensity);
		case ViewMode::ClusterLod:          return static_cast<int32_t>(DebugViewMode::ClusterLod);
		case ViewMode::RasterClass:         return static_cast<int32_t>(DebugViewMode::RasterClass);
		case ViewMode::Overdraw:            return static_cast<int32_t>(DebugViewMode::Overdraw);
		case ViewMode::Unlit:               return static_cast<int32_t>(DebugViewMode::Unlit);
		case ViewMode::ShadingModel:        return static_cast<int32_t>(DebugViewMode::ShadingModel);
		case ViewMode::WorldPosition:       return static_cast<int32_t>(DebugViewMode::WorldPosition);
		case ViewMode::Velocity:            return static_cast<int32_t>(DebugViewMode::Velocity);
		case ViewMode::LightComplexity:     return static_cast<int32_t>(DebugViewMode::LightComplexity);
		case ViewMode::Luminance:           return static_cast<int32_t>(DebugViewMode::Luminance);
		case ViewMode::NumericCheck:        return static_cast<int32_t>(DebugViewMode::NumericCheck);
		case ViewMode::Ssr:                 return static_cast<int32_t>(DebugViewMode::Ssr);
		case ViewMode::VolumetricFog:       return static_cast<int32_t>(DebugViewMode::VolumetricFog);
		case ViewMode::SssDiffuse:          return static_cast<int32_t>(DebugViewMode::SssDiffuse);
		case ViewMode::MaterialId:          return static_cast<int32_t>(DebugViewMode::MaterialId);
		case ViewMode::ObjectId:            return static_cast<int32_t>(DebugViewMode::ObjectId);
		case ViewMode::TexelDensity:        return static_cast<int32_t>(DebugViewMode::TexelDensity);
		case ViewMode::ShaderComplexity:    return static_cast<int32_t>(DebugViewMode::ShaderComplexity);
		case ViewMode::TerrainWorldData:    return static_cast<int32_t>(DebugViewMode::TerrainWorldData);
		case ViewMode::TextureStreaming:    return static_cast<int32_t>(DebugViewMode::TextureStreaming);
		case ViewMode::Emissive:            return static_cast<int32_t>(DebugViewMode::Emissive);
		case ViewMode::MaterialAo:          return static_cast<int32_t>(DebugViewMode::MaterialAo);
		case ViewMode::SssProfile:          return static_cast<int32_t>(DebugViewMode::SssProfile);
		case ViewMode::SssThickness:        return static_cast<int32_t>(DebugViewMode::SssThickness);
		case ViewMode::MeshUvDensity:       return static_cast<int32_t>(DebugViewMode::MeshUvDensity);
		case ViewMode::PrimitiveDistance:   return static_cast<int32_t>(DebugViewMode::PrimitiveDistance);
		// ライティング内訳(30-33)は **通常描画のまま**ライティングパス側で差し替える経路なので、
		// バッファ可視化は 0(= DebugView 分岐へ入れない)。LightingRenderer が view の ViewMode を直接読む。
		default:                            return 0;
		}
	}

	// ライティング内訳(ViewMode 30-33)→ ライティング PS のデバッグモード。可視化パスを積まず
	// **通常描画のまま**アルベドを潰す / 直接光・間接光の一方を落とす(UE の Lighting Only 系と同じ枡)。
	DebugLightingMode DebugLightingModeFromViewMode(const ViewMode mode) noexcept
	{
		switch (mode)
		{
		case ViewMode::LightingOnly:   return DebugLightingMode::LightingOnly;
		case ViewMode::DetailLighting: return DebugLightingMode::DetailLighting;
		case ViewMode::DirectOnly:     return DebugLightingMode::DirectOnly;
		case ViewMode::IndirectOnly:   return DebugLightingMode::IndirectOnly;
		// 厚みの表示は DebugView が描くが、値はライティングが分離バッファへ書く(影の評価はライティングにしか無い)。
		case ViewMode::SssThickness:   return DebugLightingMode::SssThickness;
		default:                       return DebugLightingMode::Off;
		}
	}
}
