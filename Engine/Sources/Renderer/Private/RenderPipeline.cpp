#include <ZnRenderer/RenderPipeline.h>
#include <ZnRenderer/PsoCache.h>
#include "Post/AutoExposurePass.h"
#include "Debug/DebugDrawPass.h"
#include "Debug/DebugViewPass.h"
#include "Debug/WireframePass.h"
#include "Common/HzbPass.h"
#include "Post/FxaaPass.h"
#include "Editor/EditorIconPass.h"
#include "Editor/GizmoPass.h"
#include "Editor/GridPass.h"
#include "Editor/ViewAxesPass.h"
#include "Editor/MeshStatsPass.h"
#include "GBuffer/GBufferPass.h"
#include "GBuffer/DecalPass.h"
#include "Shadow/CascadedShadowRenderer.h"
#include "Shadow/LocalShadowRenderer.h"
#include "Shadow/MeshletShadowPass.h"
#include "Translucency/TranslucentPass.h"
#include <ZnRenderer/RendererDrawListTags.h>
#include "Post/TaaPass.h"
#include "Post/BloomPass.h"
#include "Post/VelocityPass.h"
#include "Debug/HistoryDebugPass.h"
#include "Lighting/ClusteredLightCulling.h"
#include "VisBuffer/MeshletCullPass.h"
#include "VisBuffer/MeshletScene.h"
#include "VisBuffer/VisBufferPass.h"
#include "VisBuffer/VisBufferSwRasterPass.h"
#include "VisBuffer/VisBufferResolvePass.h"
#include "Editor/PickingPass.h"
#include "Editor/SelectionOutlinePass.h"
#include "Lighting/SSAOPass.h"
#include "Lighting/SsrPass.h"
#include "Post/TonemapPass.h"
#include "Sky/VolumetricCloudsPass.h"
#include "Sky/EnvironmentBackgroundPass.h"
#include <ZnRenderer/RenderViewState.h>
#include <ZnRenderer/RenderScene.h>
#include <ZnRenderer/ShaderLibrary.h>
#include <ZnRenderer/MaterialSystem.h>
#include <ZnCore/Logging/Log.h>
#include <ZnRenderer/PointLightFeature.h>
#include <ZnRenderer/SpotLightFeature.h>
#include <ZnRenderer/DirectionalLightFeature.h>
#include <ZnRenderer/SkyAtmosphereFeature.h>
#include <ZnRenderer/SkyLightFeature.h>
#include <ZnRenderer/ReflectionProbeFeature.h>
#include <ZnRenderer/RayTracingScene.h>
#include <ZnRenderer/GpuSkyAtmosphere.h>
#include "RayTracing/ProbeBakePass.h"
#include "RayTracing/PathTracerPass.h"
#include <ZnRenderCore/RenderViewSettings.h>
#include <ZnCore/Misc/StringId.h>
#include <ZnRenderCore/DrawList.h>
#include <ZnRenderer/GpuLight.h>
#include <ZnRenderCore/RenderGraph/HistoryTexture.h>
#include <ZnRenderer/MeshFeature.h>
#include <ZnRenderCore/IRenderFeature.h>
#include <ZnRenderCore/PassConstants.h>
#include <ZnRenderCore/RenderView.h>
#include <ZnRenderCore/DrawPacket.h>
#include <ZnRenderCore/RenderGraph/RenderGraph.h>
#include <ZnRhi/Rhi.h>
#include <ZnCore/Console/Console.h>
#include <ZnCore/Containers/Span.h>
#include <ZnCore/Strings/String.h> // AsChar(gi.bakevolume の引数パース)
#include <ZnCore/Math/MathUtility.h>
#include <algorithm>
#include <cmath>
#include <charconv>
#include <system_error>
#include <vector>
#include <ZnCore/Math/Matrix44.h>
#include <ZnCore/Math/Quaternion.h>
#include <ZnCore/Math/Vector2.h>
#include <ZnCore/Math/Vector3.h>
#include <ZnCore/Math/Vector4.h>
// ZenShaderCompiler 生成のパス定数ミラー(レイアウトは各 .g.h の static_assert が保証)。
#include <Passes/DeferredLighting.PsDeferredLighting.g.h>
#include <Passes/DebugLightingSpheres.PsDebugLightingSpheres.g.h>
#include <ZnShaders/SkyAtmosphere/SkyTransmittanceLut.CsSkyTransmittanceLut.g.h>
#include <ZnShaders/SkyAtmosphere/SkyMultiScatteringLut.CsSkyMultiScatteringLut.g.h>
#include <ZnShaders/SkyAtmosphere/SkyViewLut.CsSkyViewLut.g.h>
#include <ZnShaders/SkyAtmosphere/SkyAerialPerspectiveLut.CsSkyAerialPerspectiveLut.g.h>
#include <ZnShaders/SkyAtmosphere/SkyRayMarching.PsSkyRayMarching.g.h>
#include <array>
#include <cmath>
#include <cstdint>
#include <cstring>

namespace zen
{
	ZEN_DEFINE_LOG_CATEGORY_STATIC(LogVisBuffer, Info, All);
	namespace shadergen = generated::targets::windows_dx12;

	// ViewMode(per-view の表示モード=RenderViewSettings)→ バッファ可視化(DebugViewMode=
	// DebugViewPass のシェーダ選択子)の写像。表示の真実は per-view の ViewMode ただ一つ
	// (旧グローバル CVar r.DebugView は廃止し、可視化値も ViewMode へ統合済み)。
	// Lit と Wireframe(専用パス)は 0 = 通常経路。Unlit は DebugView の一モード(アルベド + 空背景)として実装。
	[[nodiscard]] constexpr int32_t DebugViewValueFromViewMode(const ViewMode mode) noexcept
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
		default:                            return 0;
		}
	}

		// Hi-Z 可視化(ViewMode::Hzb = viewport.viewmode 14)で表示するミップレベル。生成レベル数でクランプされる。
		static CVarInt GCVarHzbMip(u8"r.Hzb.Mip", 0, u8"Hi-Z 可視化で表示するミップレベル(0=最詳細)");

	// 自動露出(ヒストグラム + EV100 + 時間適応)。0 でマニュアル露出(Tonemap Settings の exposure)。
	static CVarInt GCVarAutoExposure(u8"r.AutoExposure", 1, u8"自動露出: 0=Manual 1=Histogram");
	static CVarFloat GCVarExposureCompensation(u8"r.AutoExposure.Compensation", 0.0f,
		u8"露出補正(EV。+で明るく)。シーンごとの見た目チューニング用");

	// スカイライト(Procedural IBL)。0 で環境光を定数フォールバックへ(A/B 比較・切り分け用)。
	static CVarInt GCVarSkyLight(u8"r.SkyLight", 1, u8"スカイライト(空からのIBL): 0=Off 1=On");

	// SSAO(XeGTAO)。0 で完全 Off(パス群を積まず、ライティングは AO=1.0 で描く=遮蔽なし)。1-4 で画質。
	// 既定 3(High)= 従来の内部 qualityLevel 2 と同じ。
	static CVarInt GCVarSsaoQuality(u8"r.SSAO.Quality", 3, u8"SSAO: 0=Off 1=Low 2=Medium 3=High 4=Ultra");

	// Stochastic SSR(反射の最上層。外れたらローカルプローブ→スカイへフォールバック)。
	// チューニング(r.SSR.Stochastic/.Thickness/.MaxRoughness/.MaxSteps)は SsrPass.cpp 側。
	static CVarInt GCVarSsr(u8"r.SSR", 1, u8"Screen-Space Reflections: 0=Off 1=On");

	static CVarInt GCVarDecal(u8"r.Decal", 1, u8"G-Buffer デカール: 0=Off 1=On");

	// CSM(太陽=先頭 DirectionalLight のシャドウ)。0 で旧挙動(シャドウ無し)。
	static CVarInt GCVarShadow(u8"r.Shadow", 1, u8"太陽のカスケードシャドウ: 0=Off 1=On");
	static CVarInt GCVarShadowMeshlet(u8"r.Shadow.Meshlet", 1,
		u8"シャドウのメッシュレット GPU 駆動描画(r.VisBuffer 有効時のみ): 0=レガシー packet 1=meshlet");
	// 既定 OFF: HZB 生成(4 カスケード × 2048² ソース SPD)が固定 ~0.7ms で、シーンが軽い(数万クラスタ)
	// うちはカリング利得が固定費を下回る(MeshletPerfBenchmark 実測)。クラスタ数が増えたら実測して ON へ。
	// 既定 0 = シャドウは LOD0 固定。SDSM でカスケードの texelWorldSize が急変した瞬間に粗 DAG LOD へ
	// 落ち、薄布(カーテン)の簡約/prune の穴から光が漏れる事象の切り分け/保守化(>0 で誤差[シャドウ
	// テクセル]閾値の cut を有効化。信頼できる誤差メトリクス+実測が揃ったら既定を上げる)。
	static CVarFloat GCVarShadowMeshletLodError(u8"r.Shadow.Meshlet.LodPixelError", 0.0f,
		u8"シャドウ meshlet の LOD 誤差閾値(シャドウテクセル)。0 = LOD0 固定(最も安全)");
	static CVarInt GCVarShadowMeshletAsync(u8"r.Shadow.Meshlet.Async", 1,
		u8"シャドウ meshlet のカリング/受光面 HZB を async compute で並走: 0=Off 1=On(履歴二相 mode 1 は対象外)");
	static CVarInt GCVarShadowMeshletOcclusion(u8"r.Shadow.Meshlet.Occlusion", 0,
		u8"CSM カスケードのメッシュレットオクルージョン: 0=Off 1=二相(前フレームシャドウ HZB。SPD 固定費あり) "
		u8"2=シーン深度再投影(GDC2026 Anvil 型。単相・SPD はシャドウの 1/16 面積。注意: 深度に無い受光面="
		u8"フォワード半透明への影は落とせない・GPU フィット SDSM 時は無効)");

	// VisBuffer(メッシュレット GPU 駆動)。1 でメッシュレット対応メッシュを
	// GPU カリング → VisBuffer ラスタ → マテリアルリゾルブ経路で描く(非対応はレガシーのまま合成)。
	static CVarInt GCVarVisBuffer(u8"r.VisBuffer", 0, u8"メッシュレット GPU 駆動 + VisBuffer: 0=Off 1=On");
	static CVarFloat GCVarVisBufferLodError(u8"r.VisBuffer.LodPixelError", 1.0f,
		u8"LOD 選択の許容スクリーン誤差(px)。0 以下で常に LOD0");
	static CVarInt GCVarVisBufferOcclusion(u8"r.VisBuffer.Occlusion", 1,
		u8"VisBuffer GPU オクルージョンカリング(前フレーム Hi-Z): 0=Off 1=On");
	static CVarInt GCVarVisBufferOcclusionDebug(u8"r.VisBuffer.OcclusionDebug", 0,
		u8"debug: カリングせず occlusion 判定を記録し Meshlet 可視化(viewport.viewmode 15)で赤塗り(見えているのに消える物の可視化): 0=Off 1=On");
	// 二相オクルージョン(Phase B)= **既定 ON**(本番運用)。単相は移動中の disocclusion が1フレーム
	// 遅延する原理的限界がある(相2の再判定で同フレーム内に復活させるのが二相)。0 は切り分け用。
	// 不変条件「オクルージョンカリングは絵を変えない」(二相 == occlusion off のバイト一致)は
	// RendererTests の TwoPhase* テストが実 GPU で担保する。
	static CVarInt GCVarVisBufferOcclusionTwoPhase(u8"r.VisBuffer.Occlusion.TwoPhase", 1,
		u8"VisBuffer 二相オクルージョン(Phase B): 0=単相(Phase A) 1=二相(既定)");
	// この mip で HZB がこのテクセル数未満なら occlusion スキップ(粗すぎ = 単一フレーム Hi-Z フィードバックで
	// 可視物が居着いて消える保守化)。大=保守的(occlusion 弱・artifact 無)/小=積極的(強・artifact 危険)。
	static CVarInt GCVarVisBufferOcclusionMinTexels(u8"r.VisBuffer.Occlusion.MinHzbTexels", 32,
		u8"occlusion をスキップする粗さ閾値(この mip で HZB がこの値未満なら可視扱い)。大=保守的");
	// クラスタ LOD DAG cut(Nanite 型・連続 LOD)。0 = LOD0 固定(切り分け用。v3 でも従来の全細描画)。
	static CVarInt GCVarVisBufferClusterLod(u8"r.VisBuffer.ClusterLod", 1,
		u8"クラスタ LOD DAG cut: 0=LOD0固定(全細) 1=per-cluster cut(近細/遠粗)");
	// Nanite 型ソフトウェアラスタ(要 64bit アトミック)。Stage 1 = 全メッシュレット SW(HW バイパス)。
	// 非対応 GPU では自動的に HW のまま(no-op)。絵は HW と一致する契約(payload/深度不変)。
	static CVarInt GCVarVisBufferSwRaster(u8"r.VisBuffer.SwRaster", 0,
		u8"VisBuffer ソフトウェアラスタ(Nanite 型・要 Int64Atomics): 0=Off(HW) 1=全 SW 2=ハイブリッド(小=SW/大=HW)");
	// ハイブリッド(SwRaster=2)の分類閾値。投影半径がこの px 未満のクラスタを SW、以上を HW が描く。
	static CVarFloat GCVarVisBufferSwPixelThreshold(u8"r.VisBuffer.SwPixelThreshold", 8.0f,
		u8"ハイブリッド SW/HW 分類閾値(px)。投影半径がこれ未満のクラスタは SW ラスタ、以上は HW");
	static CVarInt GCVarBloom(u8"r.Bloom", 1, u8"Bloom(しきい値なしピラミッド): 0=Off 1=On");
	static CVarFloat GCVarShadowDistance(u8"r.Shadow.Distance", 60.0f, u8"シャドウの最大距離(m)。以遠はフェード");
	static CVarInt GCVarShadowVisualize(u8"r.Shadow.Visualize", 0,
		u8"カスケード可視化(色分けティント 0=赤 1=緑 2=青 3=黄): 0=Off 1=On");
	static CVarInt GCVarShadowSdsm(u8"r.Shadow.SDSM", 1,
		u8"SDSM(深度リダクションでカスケードを可視深度へタイトフィット): 0=Off 1=On");
	// 真 SDSM(遅延ゼロ): 今フレームのシーン深度をその場でリダクション → フィット CS がカスケード行列を
	// GPU バッファへ書き、カリング/ラスタ/ライティングはバッファを読む(CPU readback 3 フレーム遅延が
	// 構造的に消える = カーテン通過等のレンジ急変でも同フレーム追従)。r.Shadow.SDSM=1 のときだけ有効。
	static CVarInt GCVarShadowSdsmGpu(u8"r.Shadow.SDSM.Gpu", 1,
		u8"真 SDSM(GPU カスケードフィット・遅延ゼロ): 0=CPU readback(3F 遅延+ガード) 1=GPU フィット");

	// ライティング参照スフィア(IBL 応答の可視化)。カメラ前に球を並べ、プローブ(未キャプチャ時はスカイ)の
	// IBL を Diffuse / Specular で見せる。0=Off / 1=鏡面のみ / 2=Diffuse+Specular / 3=roughness グラデ列。
	static CVarInt GCVarDebugLightingSpheres(u8"r.DebugLightingSpheres", 0,
		u8"ライティング参照スフィア: 0=Off 1=鏡面 2=Diffuse+Specular 3=roughnessグラデ列");

	// FXAA(FXAA3 CONSOLE + G3D パッチ、Filament 移植)。トーンマップ後の LDR へ掛ける。
	// アンチエイリアシングのモード(単一ノブ。旧 r.TAA / r.Fxaa は本 CVar に統合)。
	enum class AaMode : int32_t
	{
		Off = 0,
		Taa = 1,
		Fxaa = 2,
	};
	static CVarInt GCVarAA(u8"r.AA", 1, u8"アンチエイリアシング: 0=Off 1=TAA 2=FXAA");
	static AaMode GetAaMode() { const int32_t v{ GCVarAA.Get() }; return (v >= 0 && v <= 2) ? static_cast<AaMode>(v) : AaMode::Off; }

	// リファレンス・パストレーサ(DXR インライン RayQuery・プログレッシブ蓄積)。有効時はシーンカラーを
	// パストレース結果へ差し替え、スカイ/雲/TAA をスキップする(空はミスシェーディング・AA/GI は蓄積が担う)。
	// カメラ静止で収束する参照画像=ラスタパイプラインの検証基準。
	static CVarInt GCVarPathTracer(u8"r.PathTracer", 0,
		u8"リファレンス・パストレーサ: 0=Off 1=On(DXR 必須。NEE+MIS・プログレッシブ蓄積)");
	static CVarInt GCVarPathTracerBounces(u8"r.PathTracer.Bounces", 4,
		u8"パストレーサの最大バウンス数(1=直接光のみ)");
	static CVarFloat GCVarPathTracerClamp(u8"r.PathTracer.Clamp", 0.0f,
		u8"パス放射輝度の上限(ファイアフライ抑制。0=クランプなし=完全無バイアス)");

	// ---- RenderGraph Blackboard の正準キー(発行者=このパイプライン)。 ----
	// 「論理リソースの現在のハンドル」を共有する。物理リソースを差し替えたパスは必ず Set し直す規約
	// (SceneColor はライティング → スカイ → 雲 → TAA と物理実体が移る)。
	static const StringId kBbSceneColor{ u8"SceneColor" }; // HDR シーンカラー(RGBA16F)
	static const StringId kBbSceneDepth{ u8"SceneDepth" }; // シーン深度(D32・reverse-Z。G-Buffer 後から有効)
	static const StringId kBbSkyTransmittanceLut{ u8"SkyTransmittanceLut" }; // 大気透過率 LUT(スカイパス後から有効。雲が太陽色の減衰に使う)

	// 履歴バッファ基盤(HistoryTexture + prevViewProj)の検証パス。Off ならパスも履歴確保も発生しない。
	static CVarInt GCVarHistoryDebug(u8"r.HistoryDebug", 0,
		u8"履歴バッファ検証: 0=Off 1=Accumulate(残像) 2=ReprojectedAccumulate(再投影蓄積)");

	// ボリューメトリック雲(Nubis 系 Vertical Profile・段階1 = フル解像度レイマーチ)。
	static CVarInt GCVarVolumetricClouds(u8"r.VolumetricClouds", 1,
		u8"ボリューメトリック雲: 0=Off 1=On 2=DimensionalProfile可視化 3=NoiseComposite可視化 4=Density可視化");

	// Clustered Deferred(froxel ライトカリング)。0 でポイントライトを全画素ブルート(A/B・切り分け用)。
	// 反射プローブのキューブキャプチャは常にブルート(少数ライト・低解像度)。
	static CVarInt GCVarClusteredLighting(u8"r.Lighting.Clustered", 1,
		u8"Clustered Deferred のポイントライトカリング: 0=Off(全画素ブルート) 1=On(froxel リスト)");

	// 選択アウトライン(エディタの選択中メッシュの縁取り)。
	static CVarInt GCVarSelectionOutline(u8"r.SelectionOutline", 1, u8"選択アウトライン表示: 0=Off 1=On");

	// ---- DXR プローブボリュームベイク(gi.bakevolume / gi.clearprobe)。コマンドは要求フラグだけ立て、
	//      実処理は Render がフレーム内で消費する。 ----
	static bool GProbeClearRequested{ false };
	static bool GVolumeBakeRequested{ false };
	static float GVolumeBakeSpacing{ 1.0f };
	static ConsoleCommand GCmdProbeVolumeBake{
		u8"gi.bakevolume",
		u8"適応プローブボリューム(ブリック方式)をレイトレースベイクし、空間変化する拡散 GI を適用する。"
		u8"ジオメトリ近傍ほど高密度。 gi.bakevolume [最小間隔m=1.0]",
		[](Span<const StringView> args)
		{
			float spacing{ 1.0f };
			if (!args.empty())
			{
				float parsed{ 0.0f };
				const char* first{ AsChar(args[0].data()) };
				const auto result{ std::from_chars(first, first + args[0].size(), parsed) };
				if (result.ec == std::errc{} && parsed > 0.05f)
				{
					spacing = parsed;
				}
			}
			GVolumeBakeSpacing = spacing;
			GVolumeBakeRequested = true;
		}
	};
	static ConsoleCommand GCmdProbeClear{
		u8"gi.clearprobe",
		u8"ベイク済みプローブボリュームを破棄して空 SH アンビエントへ戻す",
		[](Span<const StringView>) { GProbeClearRequested = true; }
	};

	// プローブ格子のデバッグ球(各プローブ位置に焼かれた SH で陰影づけした小球を描く)。
	static CVarInt GCVarGiShowProbes(u8"r.GI.ShowProbes", 0,
		u8"プローブボリュームのデバッグ球: 0=Off 1=On(gi.bakevolume 後。ベイク中も進捗が見える)");

	RenderPipeline::RenderPipeline(rhi::Device& device, ShaderLibrary& shaders, PsoCache& psoCache,
		const RenderPipelineDesc& pipelineDesc)
		: _device{ device }
		, _applyGlobalPathTracer{ pipelineDesc.applyGlobalPathTracer }
		, _environmentBackground{ pipelineDesc.environmentBackground }
	{
		// フルスクリーンのライティング PSO。深度テスト無し・単一カラー(HDR シーンカラーと同形式)。
		// ライトバッファはここでは持たない(PointLightFeature / DirectionalLightFeature が所有)。
		rhi::GraphicsPipelineDesc desc{};
		desc.vertexShader = shaders.GetBytecode("Passes.DeferredLighting", "VsDeferredLighting");
		desc.pixelShader = shaders.GetBytecode("Passes.DeferredLighting", "PsDeferredLighting");
		desc.topology = rhi::PrimitiveTopology::TriangleList;
		desc.raster.cullMode = rhi::CullMode::None;
		desc.depthStencil.depthTestEnable = false;
		desc.depthStencil.depthWriteEnable = false;
		desc.numColorTargets = 1;
		desc.colorFormats[0] = rhi::TextureFormat::R16G16B16A16_Float;
		desc.depthFormat = rhi::TextureFormat::Undefined;
		desc.debugName = u8"DeferredLightingPipeline";
		_pipeline = psoCache.GetOrCreate(desc);

		// SSAO(XeGTAO)。G-Buffer 深度+法線から AO term を計算し、ライティングの環境光へ乗算する。
		_decalPass = std::make_unique<DecalPass>(device, shaders, psoCache);
		_ssaoPass = std::make_unique<SSAOPass>(device, shaders, psoCache);
		// SSR は構成オプション(生成時にパス自体を持たない方式)。プレビュー等テンポラルが不向きな
		// viewport は enableSsr=false で丸ごと外す。
		if (pipelineDesc.enableSsr)
		{
			_ssrPass = std::make_unique<SsrPass>(device, shaders, psoCache);
		}

		// Clustered Deferred のライトカリング(froxel 構築 + ポイントライトカリングの CS 2 パス)。
		_clusteredLightCulling = std::make_unique<ClusteredLightCulling>(device, shaders, psoCache);

		// GPU オブジェクトピッキング(ID バッファ + readback。要求のあるフレームだけ実行)。エディタ専用。
		if (pipelineDesc.editorOverlays)
		{
			_pickingPass = std::make_unique<PickingPass>(device, shaders, psoCache);
		}

		// VisBuffer(メッシュレット GPU 駆動)経路: カリング + ラスタ + マテリアルリゾルブ
		// (GPU シーン = MeshletScene はシーン寿命なので RenderScene が所有する)。
		_meshletCullPass = std::make_unique<MeshletCullPass>(device, shaders, psoCache);
		_visBufferPass = std::make_unique<VisBufferPass>(device, shaders, psoCache);
		// SW ラスタは Int64Atomics 対応 GPU のみ実体化(未対応なら nullptr = HW 経路のみ)。
		if (device.SupportsInt64Atomics())
		{
			_visBufferSwRasterPass = std::make_unique<VisBufferSwRasterPass>(device, shaders, psoCache);
		}
		_visBufferResolvePass = std::make_unique<VisBufferResolvePass>(device, shaders, psoCache);
		// DXR プローブボリュームベイク(gi.bakevolume)。空間変化する拡散 GI を焼いてアンビエントへ供給する。
		_probeBakePass = std::make_unique<ProbeBakePass>(device, shaders, psoCache);
		_pathTracerPass = std::make_unique<PathTracerPass>(device, shaders, psoCache); // DXR 非対応なら内部で無効化

		// 選択アウトライン(選択メッシュのマスク + エッジ検出合成。r.SelectionOutline)。エディタ専用。
		if (pipelineDesc.editorOverlays)
		{
			_selectionOutlinePass = std::make_unique<SelectionOutlinePass>(device, shaders, psoCache);
		}

		// 自動露出(ヒストグラム + EV100)。トーンマップの露出を GPU 常駐値で毎フレーム更新する。
		_autoExposurePass = std::make_unique<AutoExposurePass>(device, shaders, psoCache);

		// トーンマップ(GT + sRGB OETF)。HDR シーンカラーを最終段で LDR へ変換する。
		_tonemapPass = std::make_unique<TonemapPass>(device, shaders, psoCache);

		// FXAA(Filament 移植)。トーンマップ後の LDR(α = luma)へ掛ける。
		_fxaaPass = std::make_unique<FxaaPass>(device, shaders, psoCache);

		// ライティング参照スフィア(r.DebugLightingSpheres)。HDR シーンカラーへ上書き合成(HUD=常に手前)。
		{
			rhi::GraphicsPipelineDesc sphereDesc{};
			sphereDesc.vertexShader = shaders.GetBytecode("Passes.DebugLightingSpheres", "VsDebugLightingSpheres");
			sphereDesc.pixelShader = shaders.GetBytecode("Passes.DebugLightingSpheres", "PsDebugLightingSpheres");
			sphereDesc.topology = rhi::PrimitiveTopology::TriangleList;
			sphereDesc.raster.cullMode = rhi::CullMode::None;
			sphereDesc.depthStencil.depthTestEnable = false;
			sphereDesc.depthStencil.depthWriteEnable = false;
			sphereDesc.numColorTargets = 1;
			sphereDesc.colorFormats[0] = rhi::TextureFormat::R16G16B16A16_Float;
			sphereDesc.depthFormat = rhi::TextureFormat::Undefined;
			sphereDesc.debugName = u8"DebugLightingSpheresPipeline";
			_debugLightingSpheresPipeline = psoCache.GetOrCreate(sphereDesc);
		}

		// バッファ可視化(view の ViewMode)。有効時はトーンマップの代わりに選択バッファを表示する。
		_debugViewPass = std::make_unique<DebugViewPass>(device, shaders, psoCache);
		// ワイヤフレーム表示(view の ViewMode::Wireframe)。有効時は全パイプラインを置き換える。
		_wireframePass = std::make_unique<WireframePass>(device, shaders, psoCache);
		_hzbPass = std::make_unique<HzbPass>(device, shaders, psoCache);

		// CSM(r.Shadow)。太陽のカスケード深度パス群を生成し、ライティングが ShadowOutput を読む。
		_shadowRenderer = std::make_unique<CascadedShadowRenderer>(device, shaders, psoCache);
		_localShadowRenderer = std::make_unique<LocalShadowRenderer>(device, shaders, psoCache);
		_meshletShadowPass = std::make_unique<MeshletShadowPass>(device, shaders, psoCache);

		// 半透明 forward(スカイ/雲の後・TAA 前)。PSO は packet が運ぶ = パスは実行のみ。
		_translucentPass = std::make_unique<TranslucentPass>();

		// TAA(r.TAA)。velocity(動的メッシュ)+ resolve(履歴蓄積)。
		_velocityPass = std::make_unique<VelocityPass>(device, shaders, psoCache);
		_taaPass = std::make_unique<TaaPass>(device, shaders, psoCache);
		_bloomPass = std::make_unique<BloomPass>(device, shaders, psoCache);

		// エディタ床グリッド。フルスクリーンで Y=0 平面へ合成する。エディタ専用(表示は view 設定 showGrid)。
		if (pipelineDesc.editorOverlays)
		{
			_gridPass = std::make_unique<GridPass>(device, shaders, psoCache);
		}

		// エディタ開発アイコン(ライト/プローブ等のビルボード)。エディタ専用(表示は view 設定 showEditorIcons)。
		if (pipelineDesc.editorOverlays)
		{
			_editorIconPass = std::make_unique<EditorIconPass>(device);
		}

		// 右上のワールド座標軸ナビ。エディタ専用(表示は view 設定 showViewAxes)。
		if (pipelineDesc.editorOverlays)
		{
			_viewAxesPass = std::make_unique<ViewAxesPass>(device, shaders, psoCache);
		}

		// メッシュ統計オーバーレイ(アセットプレビュー窓の TRI/VTX/UV 印字)。エディタ専用
		// (表示と値は view 設定 showMeshStats + meshStats*)。
		if (pipelineDesc.editorOverlays)
		{
			_meshStatsPass = std::make_unique<MeshStatsPass>(device, shaders, psoCache);
		}

		// デバッグ描画フラッシュ。DebugDrawQueue のライン群を LineList で LDR へ乗せる。
		_debugDrawPass = std::make_unique<DebugDrawPass>(device, shaders, psoCache);

		// トランスフォームギズモ(TransformGizmo のハンドル描画 + インタラクション駆動)。エディタ専用。
		// ギズモはグローバル(メインビューポートの選択)なので、編集しない viewport(プレビュー)は積まない。
		if (pipelineDesc.editorOverlays && pipelineDesc.showGizmo)
		{
			_gizmoPass = std::make_unique<GizmoPass>(device, shaders, psoCache);
		}

		// 履歴バッファ検証(r.HistoryDebug)。テンポラル基盤(HistoryTexture/prevViewProj)の動作確認用。
		_historyDebugPass = std::make_unique<HistoryDebugPass>(device, shaders, psoCache);

		// ボリューメトリック雲(r.VolumetricClouds)。ノイズは初回フレームに一度だけ焼く。
		_volumetricCloudsPass = std::make_unique<VolumetricCloudsPass>(device, shaders, psoCache);

		// HDR 環境マップ背景(シーンの SkyLight に equirect ソースが設定されているときだけ積まれる)。
		_environmentBackgroundPass = std::make_unique<EnvironmentBackgroundPass>(device, shaders, psoCache);
	}

	RenderPipeline::~RenderPipeline()
	{
	}

	void RenderPipeline::AddOcclusionProbeReadback(RenderGraph& graph, const MeshletCullOutputs& cullOutputs,
		RenderViewState& state)
	{
		if (!cullOutputs.occlusionProbe.IsValid())
		{
			return;
		}
		constexpr uint32_t kSlots{ 4 };
		constexpr uint32_t kBytes{ 256 };
		RenderViewState::OcclusionProbeState& probeState{ state.occlusionProbe };
		if (!probeState.readback.IsValid())
		{
			probeState.readback = _device.CreateBuffer({ .sizeInBytes = kSlots * kBytes,
				.usage = rhi::BufferUsage::CopyDst, .memory = rhi::MemoryAccess::Readback,
				.debugName = u8"OcclusionProbeReadback" });
		}
		const uint32_t writeSlot{ static_cast<uint32_t>(probeState.frame % kSlots) };
		const RGBufferHandle readbackHandle{ graph.ImportBuffer(u8"OcclusionProbeReadback", probeState.readback,
			rhi::BufferDesc{ .sizeInBytes = kSlots * kBytes, .usage = rhi::BufferUsage::CopyDst, .memory = rhi::MemoryAccess::Readback },
			rhi::PipelineAccess::CopyDst, rhi::PipelineAccess::CopyDst) };
		struct ProbeCopyData { RGBufferReadAccess probe{}; };
		const rhi::BufferHandle target{ probeState.readback };
		graph.AddComputePass<ProbeCopyData>(u8"OcclusionProbeCopy",
			[&](ComputePassBuilder& builder, ProbeCopyData& data)
			{
				data.probe = builder.Read(cullOutputs.occlusionProbe, rhi::PipelineAccess::CopySrc);
				(void)builder.Write(readbackHandle, rhi::PipelineAccess::CopyDst);
			},
			[target, writeSlot](const RenderGraphRegistry& registry, const ProbeCopyData& data, rhi::CommandContext& ctx)
			{
				ctx.CopyBuffer(target, writeSlot * kBytes, registry.GetBuffer(data.probe), 0, kBytes);
			});

		if (probeState.frame >= kSlots)
		{
			const uint32_t readSlot{ static_cast<uint32_t>((probeState.frame + 1) % kSlots) };
			const auto* u{ reinterpret_cast<const uint32_t*>(
				static_cast<const uint8_t*>(_device.GetMappedAddress(probeState.readback)) + readSlot * kBytes) };
			const auto asF{ [](uint32_t b) { float f; std::memcpy(&f, &b, 4); return f; } };
			const uint32_t occluded{ u[0] };
			const uint32_t tested{ u[1] };
			const float minFar{ u[6] == 0xFFFFFFFFu ? -1.0f : asF(u[6]) };
			const float maxFar{ asF(u[7]) };
			const float minNear{ u[8] == 0xFFFFFFFFu ? -1.0f : asF(u[8]) };
			const float maxNear{ asF(u[9]) };
			ZEN_LOG(LogVisBuffer, Info,
				u8"[OcclusionProbe] occluded={Occ}/tested={Tested} skip(near={R1} corner={R3} offscreen={R4} coarse={R5}) far=[{FarMin}..{FarMax}] near=[{NearMin}..{NearMax}]",
				occluded, tested, u[2], u[3], u[4], u[22], minFar, maxFar, minNear, maxNear);
			const uint32_t* mh{ u + 10 }; // mip histogram [0..11]
			ZEN_LOG(LogVisBuffer, Info,
				u8"[OcclusionProbe] mipHisto 0:{M0} 1:{M1} 2:{M2} 3:{M3} 4:{M4} 5:{M5} 6:{M6} 7:{M7} 8:{M8} 9:{M9} 10:{M10} 11:{M11}",
				mh[0], mh[1], mh[2], mh[3], mh[4], mh[5], mh[6], mh[7], mh[8], mh[9], mh[10], mh[11]);
			const uint32_t samples{ (std::min)(u[5], 4u) };
			for (uint32_t i = 0; i < samples; ++i)
			{
				const uint32_t* r{ u + 24 + i * 8 }; // record: reason,mip,near,far,uvMinX,uvMinY,uvMaxX,uvMaxY
				ZEN_LOG(LogVisBuffer, Info,
					u8"[OcclusionProbe] sample{Idx}: reason={Reason} mip={Mip} near={Near} far={Far} uv=[{UMinX},{UMinY}..{UMaxX},{UMaxY}]",
					i, r[0], r[1], asF(r[2]), asF(r[3]), asF(r[4]), asF(r[5]), asF(r[6]), asF(r[7]));
			}
		}
		++probeState.frame;
	}

	void RenderPipeline::RequestPick(uint32_t x, uint32_t y)
	{
		if (_pickingPass != nullptr) // editorOverlays 無効のパイプラインは no-op
		{
			_pickingPass->RequestPick(x, y);
		}
	}

	bool RenderPipeline::TryConsumePick(uint64_t currentFrameIndex, uint32_t& outPickingId)
	{
		return _pickingPass != nullptr && _pickingPass->TryConsumeResult(currentFrameIndex, outPickingId);
	}

	bool RenderPipeline::IsTaaEnabled() const
	{
		// パストレーサ有効時は TAA(とそのジッタ注入)を止める: 蓄積リセットの判定が
		// unjittered viewProj のビット比較で、ジッタが入ると毎フレームリセットされてしまう。
		// PT を適用しない viewport(プレビュー/サムネイル)は TAA も通常判定のまま。
		if (_applyGlobalPathTracer && GCVarPathTracer.Get() != 0
			&& _pathTracerPass != nullptr && _pathTracerPass->IsSupported())
		{
			return false;
		}
		return GetAaMode() == AaMode::Taa;
	}

	bool RenderPipeline::IsTaaEnabled(const ViewMode viewMode) const
	{
		// 最終画像が TAA resolve を通らないモードにはジッタを入れない。Wireframe は全パイプライン
		// 置換、バッファ可視化(DebugView 系)は G-Buffer 等の生値を直接表示するため、平均化されない
		// ±0.5px のジッタが細線/エッジの毎フレーム振動(じらつき)としてそのまま見える。
		if (viewMode == ViewMode::Wireframe || DebugViewValueFromViewMode(viewMode) != 0)
		{
			return false;
		}
		return IsTaaEnabled();
	}
	/**
	* Render() のステージ間で受け渡すフレームローカル状態(寿命 = Render() 1 回)。
	* 各ステージは自分の成果だけを書き、以降のステージが読む。パス私有型(GBufferOutput 等)を
	* 含むため定義は .cpp に置く(ヘッダは前方宣言のみ)。
	*/
	struct RenderPipeline::FrameContext final
	{
		RenderGraph& graph;
		const RenderScene* const scene; // null = 空シーン(クリアのみ)
		RenderView& view;
		RenderViewState& state; // view(ViewportId)対応のテンポラル状態(RenderSystem 所有)
		MeshletScene* const meshletScene; // シーン寿命(RenderScene 所有)。null = scene 無し
		const uint32_t width;
		const uint32_t height;
		const RGTextureHandle viewportColor; // HDR シーンカラー(ライティングの出力先)

		// CollectDrawLists の成果
		bool visBufferEnabled{ false };
		MeshletShadowContext meshletShadowContext{};
		const MeshletShadowContext* meshletShadow{ nullptr }; // 有効時 = &meshletShadowContext
		Span<const DrawPacket> gbufferPackets{};
		Span<const DrawPacket> shadowPackets{};
		Span<const DrawPacket> shadowDistancePackets{}; // Masked のみ(ポイントライト距離マップ用)
		Span<const DrawPacket> velocityPackets{};
		Span<const DrawPacket> pickingPackets{};
		Span<const DrawPacket> selectionPackets{};
		Span<const DrawPacket> wireframePackets{}; // ViewMode::Wireframe のみ(他モードは空)
		Span<const DrawPacket> editorIconPackets{}; // エディタ開発アイコン(奥→手前ソート済み)
		Span<const DrawPacket> translucentPackets{}; // 半透明 forward(遠→手前ソート済み)

		// AddShadowPasses の成果
		ShadowOutput sunShadow{};
		LocalShadowOutput localShadow{};

		// AddGBufferPasses の成果
		GBufferOutput gbuffer{};
		bool gbufferFromVisBuffer{ false };
		RGTextureHandle visBufferTexture{};  // Meshlet 可視化(ViewMode::Meshlet)用。VisBuffer 経路でだけ有効
		RGBufferHandle overdrawBuffer{};     // Overdraw 可視化(ViewMode::Overdraw)用。そのモードのときだけ計上
		MeshletCullOutputs meshletCull{};    // 同上(S2H で counters/args/可視リストの実値を画面へ出す)
		MeshletVelocityDraw meshletVelocityDraw{}; // メッシュレット経路の velocity(capacity 0 = 無効)
		RGTextureHandle phase1HzbTexture{};  // 二相化の相1 Hi-Z(hzb1)。Hi-Z 可視化(ViewMode::Hzb)の検証用
		uint32_t phase1HzbMips{ 0 };

		// AddSsaoPasses の成果
		RGTextureHandle ssaoTerm{}; // 無効 = SSAO Off

		// AddSsrPasses の成果
		RGTextureHandle ssrTerm{};  // 無効 = SSR Off/履歴未確定
		bool ssrActive{ false };    // AddPasses を呼んだ(フレーム末の色履歴 capture が対で必須)

		// ResolveLightingInputs の成果(ライティング/PT/スカイ/雲/デバッグ球で共有)
		const PointLightFeature* pointLights{ nullptr };
		const SpotLightFeature* spotLights{ nullptr };
		const DirectionalLightFeature* directionalLights{ nullptr };
		const SkyLightFeature* skyLight{ nullptr };
		bool skyLightReady{ false };
		bool probeReady{ false };                                // ready なローカルプローブが 1 個以上ある
		uint32_t skyOnlyShSrv{ rhi::InvalidBindlessIndex };      // プローブ非依存の純スカイ SH
		uint32_t skyIrradianceShSrv{ rhi::InvalidBindlessIndex };
		uint32_t prefilteredEnvSrv{ rhi::InvalidBindlessIndex };
		uint32_t envBrdfLutSrv{ rhi::InvalidBindlessIndex };
		uint32_t reflectionProbeBufferSrv{ rhi::InvalidBindlessIndex }; // GpuReflectionProbe 配列(ready のみ)
		uint32_t reflectionProbeCount{ 0 };

		// AddLightingPass 以降の SceneColor/SceneDepth の現在値(Blackboard の正準キーと同期)
		RGTextureHandle sceneColor{};
		RGTextureHandle sceneDepth{};
		bool pathTracerActive{ false }; // r.PathTracer が実際に走ったフレーム
	};

	void RenderPipeline::CollectDrawLists(FrameContext& ctx)
	{
		RenderGraph& graph{ ctx.graph };
		const RenderScene* const scene{ ctx.scene };
		RenderView& view{ ctx.view };
		MeshletScene* const meshletScene{ ctx.meshletScene };

		// マテリアルパラメータバッファ(DEFAULT ヒープ常駐)の追記分コピーを最初に積む
		// (以降の G-Buffer/リゾルブ/PT が record 時に SRV を pull して読む)。追記ゼロなら no-op。
		if (scene != nullptr)
		{
			scene->GetMaterialSystem().Flush(graph);
		}

		// ---- ワイヤフレーム表示(view の ViewMode): 専用リストだけ収集して置き換え描画する
		//      (Render() が collect 直後に早期 return = 以降のパイプラインは一切積まれない)。 ----
		const bool wireframeMode{ view.Settings().viewMode == ViewMode::Wireframe };

		// ---- VisBuffer(メッシュレット GPU 駆動)経路の有効判定。有効な view ではメッシュレット対応
		//      インスタンスが GBuffer リストから抜ける(GPU 駆動側が描く)ため、collect 前に確定させる。
		const bool visBufferEnabled{ GCVarVisBuffer.Get() != 0 && scene != nullptr && !wireframeMode };
		view.SetMeshletGBufferSkip(visBufferEnabled);

		// コンピュートスキニング(全読みパスより前)。VisBuffer の有無に依存しない — レガシー経路
		// (GBuffer/シャドウ/ワイヤフレーム)もスキン済み VB(SetSkinnedFrameState の SRV)を読む。
		// フレームで最初のグラフだけが実 dispatch し、後続 view/プローブの graph は完成済み SRV を
		// 読むだけ(SkinningFeature の契約)。
		if (scene != nullptr)
		{
			scene->GetSkinningFeature().AddPasses(graph, view.FrameIndex());
		}
		// メッシュレット GPU シーンは collect/シャドウより先に更新する(シャドウの meshlet カリングが
		// InstancesSrv 等を record 時に読むため)。visBufferEnabled のフレームだけ(それ以外はレガシー全描き)。
		if (visBufferEnabled)
		{
			meshletScene->Update(scene->GetMeshFeature());
			// 永続 GPU シーンの差分コピーを最初に積む(以降のカリング/ラスタ/リゾルブが VRAM 常駐の
			// 最新レコードを読む)。差分ゼロならパスは積まれない(2 ビュー目以降は自然に no-op)。
			meshletScene->FlushUploads(graph);
		}
		// メッシュレットシャドウ(r.Shadow.Meshlet): 対応インスタンスの影は GPU 駆動(ライト空間カリング +
		// MS 深度ラスタ)が描く。有効時は MeshFeature の ShadowDepth 提出を同一判定でスキップさせる
		// (collect 前に確定が必要)。出典: REAC 2025 Capcom p51-66(シャドウのメッシュレット化)。
		const bool meshletShadowEnabled{ visBufferEnabled && GCVarShadowMeshlet.Get() != 0
			&& meshletScene->InstanceCount() > 0 && meshletScene->VisibleMeshletCapacity() > 0 };
		view.SetMeshletShadowSkip(meshletShadowEnabled);
		MeshletShadowContext& meshletShadowContext{ ctx.meshletShadowContext };
		const MeshletShadowContext*& meshletShadow{ ctx.meshletShadow };
		if (meshletShadowEnabled)
		{
			meshletShadowContext.cullPass = _meshletCullPass.get();
			meshletShadowContext.shadowPass = _meshletShadowPass.get();
			meshletShadowContext.scene = meshletScene;
			meshletShadowContext.lodPixelThreshold = GCVarShadowMeshletLodError.Get();
			meshletShadowContext.clusterLodEnabled = GCVarVisBufferClusterLod.Get() != 0;
			meshletShadowContext.occlusionEnabled = GCVarShadowMeshletOcclusion.Get() == 1;
			meshletShadowContext.occlusionReproject = GCVarShadowMeshletOcclusion.Get() == 2;
			meshletShadowContext.asyncCompute = GCVarShadowMeshletAsync.Get() != 0;
			meshletShadowContext.occlusionMinHzbTexels =
				static_cast<uint32_t>((std::max)(1, GCVarVisBufferOcclusionMinTexels.Get()));
			meshletShadow = &meshletShadowContext;
		}

		// ---- draw list mask: このフレームで必要なリストだけ収集させる(feature は 1 回走査)。 ----
		DrawListMask drawListMask{};
		if (wireframeMode)
		{
			// ワイヤフレームは専用リスト+選択マスクのみ(GBuffer/シャドウ等は収集しない=コストゼロ)。
			// 選択アウトラインは置き換え表示にも乗せる(AddReplacementOverlayPasses)。ゲートは通常経路と同一。
			drawListMask.Set(DrawListTags::Wireframe);
			if (_selectionOutlinePass != nullptr && scene != nullptr && GCVarSelectionOutline.Get() != 0
				&& (scene->GetMeshFeature().HasSelection() || scene->GetEditorIconFeature().HasSelection()))
			{
				drawListMask.Set(DrawListTags::SelectionMask);
			}
			// クリック選択も通常どおり効かせる(ワイヤ表示は ID ラインラスタ=線そのものに当てる)。
			if (_pickingPass != nullptr && _pickingPass->HasPendingPick())
			{
				drawListMask.Set(DrawListTags::Picking);
			}
			view.SetDrawListMask(drawListMask);
			if (scene != nullptr)
			{
				for (IRenderFeature* feature : scene->Features())
				{
					feature->CollectDrawPackets(view);
				}
			}
			const auto copyWireList = [&graph, &view](DrawListTag tag) -> Span<const DrawPacket>
			{
				const Span<const DrawPacket> src{ view.GetDrawList(tag) };
				const Span<DrawPacket> dst{ graph.AllocateFrameArray<DrawPacket>(src.size()) };
				if (!src.empty())
				{
					std::memcpy(dst.data(), src.data(), src.size() * sizeof(DrawPacket));
				}
				return Span<const DrawPacket>{ dst.data(), dst.size() };
			};
			// 透視型(深度テストなし)は描画順=重なり順。選択(sortKey=1)を後段へ=オレンジ線を最前面に。
			view.SortDrawList(DrawListTags::Wireframe);
			ctx.wireframePackets = copyWireList(DrawListTags::Wireframe);
			ctx.selectionPackets = copyWireList(DrawListTags::SelectionMask);
			ctx.pickingPackets = copyWireList(DrawListTags::Picking);
			ctx.visBufferEnabled = false;
			return;
		}
		drawListMask.Set(DrawListTags::GBuffer);
		drawListMask.Set(DrawListTags::Translucent); // 半透明が無ければ空リスト = コストなし
		if (scene != nullptr && GCVarShadow.Get() != 0)
		{
			drawListMask.Set(DrawListTags::ShadowDepth);
			// Masked マテリアル用のポイントライト距離マップ提出(Masked が無ければ空リスト=コストなし)。
			drawListMask.Set(DrawListTags::ShadowDistance);
		}
		if (GetAaMode() == AaMode::Taa)
		{
			drawListMask.Set(DrawListTags::Velocity); // パストレーサ有効時は未消費(収集コストのみ)
		}
		if (_pickingPass != nullptr && _pickingPass->HasPendingPick())
		{
			drawListMask.Set(DrawListTags::Picking);
		}
		if (_selectionOutlinePass != nullptr && scene != nullptr && GCVarSelectionOutline.Get() != 0
			&& (scene->GetMeshFeature().HasSelection() || scene->GetEditorIconFeature().HasSelection()))
		{
			drawListMask.Set(DrawListTags::SelectionMask);
		}
		// エディタ開発アイコン(表示の真実は per-view の showEditorIcons。feature 側も同設定でゲートする
		// = OFF の view ではアイコンが Picking/SelectionMask にも載らない)。
		if (_editorIconPass != nullptr && scene != nullptr && view.Settings().showEditorIcons)
		{
			drawListMask.Set(DrawListTags::EditorIcon);
		}
		view.SetDrawListMask(drawListMask);

		// 各 feature が view のタグ別 draw list へ DrawPacket を提出(O3DE RPI 流の collect。GPU upload は伴わない)。
		if (scene != nullptr)
		{
			for (IRenderFeature* feature : scene->Features())
			{
				feature->CollectDrawPackets(view);
			}
		}
		view.SortDrawList(DrawListTags::GBuffer); // 深度/ID 系リストは順序不問(ソート不要)
		view.SortDrawList(DrawListTags::EditorIcon); // 奥→手前(sortKey = 反転 view 深度。アルファ合成順)
		view.SortDrawList(DrawListTags::Translucent); // 遠→手前+安定 ID(MakeTranslucentSortKey)

		// 各リストを graph 所有のフレームメモリへコピー(外部寿命に依存しない=暗黙 lifetime を排除)。
		const auto copyList = [&graph, &view](DrawListTag tag) -> Span<const DrawPacket>
		{
			const Span<const DrawPacket> src{ view.GetDrawList(tag) };
			const Span<DrawPacket> dst{ graph.AllocateFrameArray<DrawPacket>(src.size()) };
			if (!src.empty())
			{
				std::memcpy(dst.data(), src.data(), src.size() * sizeof(DrawPacket));
			}
			return Span<const DrawPacket>{ dst.data(), dst.size() };
		};
		ctx.gbufferPackets = copyList(DrawListTags::GBuffer);
		ctx.shadowPackets = copyList(DrawListTags::ShadowDepth);
		ctx.shadowDistancePackets = copyList(DrawListTags::ShadowDistance);
		ctx.velocityPackets = copyList(DrawListTags::Velocity);
		ctx.pickingPackets = copyList(DrawListTags::Picking);
		ctx.selectionPackets = copyList(DrawListTags::SelectionMask);
		ctx.editorIconPackets = copyList(DrawListTags::EditorIcon);
		ctx.translucentPackets = copyList(DrawListTags::Translucent);

		// 成果(以降のステージが読む)。
		ctx.visBufferEnabled = visBufferEnabled;
	}

	void RenderPipeline::AddShadowPasses(FrameContext& ctx)
	{
		RenderGraph& graph{ ctx.graph };
		const RenderScene* const scene{ ctx.scene };
		RenderView& view{ ctx.view };
		const Span<const DrawPacket> shadowPackets{ ctx.shadowPackets };
		const MeshletShadowContext* const meshletShadow{ ctx.meshletShadow };

		// ---- 受光面再投影オクルージョン(r.Shadow.Meshlet.Occlusion 2)の入力: 今フレームのシーン深度
		//      (AddShadowPasses は G-Buffer の後 = 確定済み)と、深度描画と同じジッタ入り行列の逆。 ----
		if (ctx.meshletShadow != nullptr && ctx.meshletShadowContext.occlusionReproject)
		{
			ctx.meshletShadowContext.sceneDepth = ctx.gbuffer.depth;
			ctx.meshletShadowContext.sceneWidth = ctx.width;
			ctx.meshletShadowContext.sceneHeight = ctx.height;
			ctx.meshletShadowContext.invMainViewProj = view.ViewProj().InverseFast();
		}

		// ---- CSM: 太陽(先頭 DirectionalLight)のカスケード深度パス群。r.Shadow=0/ライト無しは count=0
		//      (ライティング側で shadow=1 に落ちる=旧挙動)。packet は ShadowDepth リスト(洗い済み)。 ----
		ShadowOutput& sunShadow{ ctx.sunShadow };
		if (scene != nullptr && GCVarShadow.Get() != 0)
		{
			GpuDirectionalLight sun{};
			const DirectionalLightFeature& dirFeature{ scene->GetDirectionalLightFeature() };
			if (dirFeature.TryGetFirstLight(sun) && dirFeature.FirstLightCastsShadows())
			{
				_shadowRenderer->Settings().distance = GCVarShadowDistance.Get();
				_shadowRenderer->Settings().sdsm = GCVarShadowSdsm.Get() != 0;
				// 真 SDSM(r.Shadow.SDSM.Gpu): 今フレームのシーン深度を渡すと GPU フィット(遅延ゼロ)。
				// AddShadowPasses は G-Buffer の後に呼ばれる(Render のステージ順)前提。
				const RGTextureHandle gpuFitDepth{
					(GCVarShadowSdsm.Get() != 0 && GCVarShadowSdsmGpu.Get() != 0)
						? ctx.gbuffer.depth : RGTextureHandle{} };
				sunShadow = _shadowRenderer->AddPasses(graph, view,
					Vector3f{ sun.direction[0], sun.direction[1], sun.direction[2] },
					shadowPackets, meshletShadow, gpuFitDepth);
			}
		}

		// ---- ローカルライトシャドウ: スポット=先頭 4 灯 / ポイント=先頭 1 灯(r.Shadow に連動)。 ----
		LocalShadowOutput& localShadow{ ctx.localShadow };
		if (scene != nullptr && GCVarShadow.Get() != 0)
		{
			localShadow = _localShadowRenderer->AddPasses(graph,
				&scene->GetSpotLightFeature(), &scene->GetPointLightFeature(),
				shadowPackets, meshletShadow, ctx.shadowDistancePackets);
		}
	}

	void RenderPipeline::AddGBufferPasses(FrameContext& ctx)
	{
		RenderGraph& graph{ ctx.graph };
		const RenderScene* const scene{ ctx.scene };
		RenderView& view{ ctx.view };
		const uint32_t width{ ctx.width };
		const uint32_t height{ ctx.height };
		MeshletScene* const meshletScene{ ctx.meshletScene };
		const bool visBufferEnabled{ ctx.visBufferEnabled };
		const Span<const DrawPacket> gbufferPackets{ ctx.gbufferPackets };

		// ---- G-Buffer 生成: VisBuffer 経路(カリング → ラスタ → リゾルブ → レガシー残を Load 合成)か、
		//      従来の直描き。どちらも出力契約は GBufferOutput(下流は無変更)。 ----
		GBufferOutput& gbuffer{ ctx.gbuffer };
		bool& gbufferFromVisBuffer{ ctx.gbufferFromVisBuffer };
		RGTextureHandle& visBufferTexture{ ctx.visBufferTexture };  // Meshlet 可視化(ViewMode::Meshlet)用。VisBuffer 経路でだけ有効になる
		MeshletCullOutputs& meshletCull{ ctx.meshletCull };    // 同上(S2H で counters/args/可視リストの実値を画面へ出す)
		MeshletVelocityDraw& meshletVelocityDraw{ ctx.meshletVelocityDraw }; // メッシュレット経路の velocity(MS 再ラスタ)。capacity 0 = 無効
		RGTextureHandle& phase1HzbTexture{ ctx.phase1HzbTexture };  // 二相化の相1 Hi-Z(hzb1)。Hi-Z 可視化(ViewMode::Hzb)でこれを表示して中身を検証する
		uint32_t& phase1HzbMips{ ctx.phase1HzbMips };
		if (visBufferEnabled)
		{
			// meshletScene->Update は collect 前(シャドウの meshlet カリング対応)に済んでいる。
			// capacity 0(インスタンスは登録済みだが meshlet 予約が未着=ロード過渡)だと
			// MeshletCullPass::AddPasses が空アウトプット(全ハンドル無効)を返し、無効ハンドルで
			// rasterize してしまう。その間はレガシー直描き(下の !gbufferFromVisBuffer)へ落とす。
			if (meshletScene->InstanceCount() > 0 && meshletScene->VisibleMeshletCapacity() > 0)
			{
				// カリング/LOD 選択は **unjittered** 行列で行う(TAA のサブピクセルジッタを可視判定に
				// 入れない=境界メッシュレットの出入り・LOD 段のフレーム毎フリップを防ぐ)。
				// ラスタ/リゾルブは従来通りジッタ入り view.ViewProj()(描画・深度復元との整合)。
				Matrix44f unjitteredClip{ view.ViewToClip() };
				{
					float m[16];
					std::memcpy(m, &unjitteredClip, sizeof(m));
					// 注入側(ViewportRenderer)の逆操作。注入列は投影で異なる:
					// 透視(m[11]=-1)= 列 2 減算 / 正射影(m[11]=0)= 列 3(平行移動)加算。
					if (m[11] != 0.0f)
					{
						m[8] += view.JitterX();
						m[9] += view.JitterY();
					}
					else
					{
						m[12] -= view.JitterX();
						m[13] -= view.JitterY();
					}
					std::memcpy(&unjitteredClip, m, sizeof(m));
				}
				const Matrix44f unjitteredViewProj{ unjitteredClip * view.WorldToView() };

				MeshletCullViewParams cullView{};
				BuildMeshletFrustumPlanes(unjitteredViewProj, cullView.frustumPlanes);
				cullView.cameraPos = CameraPositionFromWorldToView(view.WorldToView());
				// 投影誤差換算: 誤差[world] × (0.5·画面高·projScaleY) / 距離 = 誤差[px]。
				// 正射影(m[11]=0)は距離不変で 0.5·画面高/halfHeight = px/world がそのまま係数(orthoLod)。
				float viewToClip[16];
				std::memcpy(viewToClip, &unjitteredClip, sizeof(viewToClip));
				cullView.lodScale = 0.5f * static_cast<float>(height) * viewToClip[5]; // m11(カラムメジャー)
				cullView.orthoLod = viewToClip[11] == 0.0f;
				cullView.viewForward = CameraForwardFromWorldToView(view.WorldToView());
				cullView.lodPixelThreshold = GCVarVisBufferLodError.Get();
				cullView.occlusionMinHzbTexels = static_cast<uint32_t>((std::max)(1, GCVarVisBufferOcclusionMinTexels.Get()));
				cullView.clusterLodEnabled = GCVarVisBufferClusterLod.Get() != 0;

				// GPU オクルージョン用の Hi-Z 履歴(前フレーム Hi-Z を今フレームのカリングで引く)。cur は
				// ラスタ後に必ず書くので、書く前提が立つ(capacity>0)フレームだけ Import する。
				RGTextureHandle hzbCur{};
				uint16_t hzbLevels{ 0 };
				if (meshletScene->VisibleMeshletCapacity() > 0 && GCVarVisBufferOcclusion.Get() != 0)
				{
					HistoryTexture& hzbHistory{ ctx.state.visBufferHzbHistory }; // view 状態(ViewportId 対応)が所有
					const uint32_t hzbW{ HzbPass::HalfDimension(width) };
					const uint32_t hzbH{ HzbPass::HalfDimension(height) };
					hzbLevels = HzbPass::ComputeLevelCount(width, height);
					rhi::TextureDesc hzbDesc{};
					hzbDesc.width = hzbW;
					hzbDesc.height = hzbH;
					hzbDesc.format = rhi::TextureFormat::R32_Float;
					hzbDesc.numMipLevels = static_cast<uint8_t>(hzbLevels);
					hzbDesc.usage = rhi::TextureUsage::UnorderedAccess | rhi::TextureUsage::ShaderResource;
					const HistoryTextureHandles hzbHist{ hzbHistory.Import(graph, hzbDesc, view.FrameIndex()) };
					hzbCur = hzbHist.cur;
					cullView.prevViewProj = view.PrevViewProj();
					if (hzbHist.valid) // 初回/リサイズ/カメラカットは prev 未確定 → テストしない
					{
						cullView.hzb = hzbHist.prev;
						cullView.hzbWidth = hzbW;
						cullView.hzbHeight = hzbH;
						cullView.hzbMipCount = hzbLevels;
						cullView.occlusionEnabled = true;
						cullView.occlusionDebug = GCVarVisBufferOcclusionDebug.Get() != 0; // 赤塗り可視化(カリングしない)
					}
				}

				// **二相オクルージョン(Phase B)**: occlusion 有効かつ debug でなく、かつ明示的に有効化時のみ。
				//   相1: 前フレーム Hi-Z でカリング → ラスタ(depth1 のみ使う)。安定オクルーダが全部入る。
				//   相2: depth1 から今フレーム Hi-Z を作り、それで再カリング → ラスタ(最終)。
				// 既定は単相(Phase A)。Phase B は過剰カリングの既知問題があるため CVar の裏に退避。
				// HW(メッシュシェーダ)か SW(Nanite 型 64bit アトミック)でラスタする。SW は
				// r.VisBuffer.SwRaster かつ対応 GPU のときだけ(未対応は _visBufferSwRasterPass が nullptr)。
				//   0=HW / 1=全 SW / 2=ハイブリッド(小クラスタ=SW・大クラスタ=HW を投影半径閾値で分類しマージ)。
				const int swRasterMode{ _visBufferSwRasterPass != nullptr ? GCVarVisBufferSwRaster.Get() : 0 };
				const bool swRasterAll{ swRasterMode == 1 };
				const bool hybrid{ swRasterMode == 2 };
				// ハイブリッド分類はカリング(CsMeshletCull)が slotClass へ1回だけ書き、両ラスタは読むだけ
				// (HW/SW で式を再計算すると FMA 契約差で閾値ちょうどのクラスタが食い違う=穴/二重描画)。
				cullView.swPixelThreshold = hybrid ? GCVarVisBufferSwPixelThreshold.Get() : 0.0f;
				const uint32_t materialBufferSrv{ scene->GetMaterialSystem().BufferSrvIndex() };
				// Overdraw 可視化のときだけ HW ラスタ PS が画素毎カウンタを計上する(他モードはコストゼロ)。
				const bool countOverdraw{ view.Settings().viewMode == ViewMode::Overdraw };
				const auto rasterize = [&](const MeshletCullOutputs& cull, const Matrix44f& rasterViewProj) -> VisBufferOutput
				{
					if (swRasterAll)
					{
						VisBufferOutput sw{ _visBufferSwRasterPass->AddPass(
							graph, width, height, *meshletScene, cull, rasterViewProj) };
						// SW は masked スロットを描かない契約 → HW のマスクラスタ(バケット毎 dispatch)を追記。
						_visBufferPass->AddMaskedPass(graph, *meshletScene, cull, sw, rasterViewProj, materialBufferSrv,
							view.TimeSeconds());
						return sw;
					}
					// HW ラスタ。hybrid 時はカリングが分類した SW スロット(cull.slotClass)を SW に譲る
					// (masked バケットは AddPass 内で opaque の後にバケット毎 dispatch される)。
					VisBufferOutput hw{ _visBufferPass->AddPass(graph, width, height, *meshletScene, cull,
						rasterViewProj, hybrid, materialBufferSrv, view.TimeSeconds(), countOverdraw) };
					if (hybrid)
					{
						// SW スロットを SW でラスタし、HW ターゲットへ深度テスト Greater でマージ追記(各クラスタ 1 回描き)。
						_visBufferSwRasterPass->AddMergePass(graph, width, height, *meshletScene, cull,
							rasterViewProj, hw);
					}
					return hw;
				};
				// **二相 render-once(Phase B)**: 各クラスタ 1 回描き。相1=最終ターゲットへ・相2=落選分だけ追記。
				// append/merge は経路が複雑なので二相は純 HW(mode 0)のときだけ(SW/hybrid は単相へ落とす)。
				const bool twoPhase{ cullView.occlusionEnabled && !cullView.occlusionDebug && swRasterMode == 0
					&& GCVarVisBufferOcclusionTwoPhase.Get() != 0 };

				MeshletCullOutputs cullOutputs{};
				VisBufferOutput visBuffer{};
				bool historyHzbWritten{ false };  // 二相 = 履歴 cur へ Hi-Z を書き済み
				bool legacyComposited{ false };   // インターリーブ順 = リゾルブ+レガシー合成済み
				// **インターリーブ順(MPH p51 の Main→Std→GenHZB→Fix)**: 相1リゾルブ→レガシー描画→
				// (相1+レガシー深度)から Hi-Z →相2、の順にする。レガシー(スキンメッシュ/masked 除外分)が
				// 相2のオクルーダに入る = キャラの後ろの復活クラスタを無駄に描かない。相2は payload を
				// クリアしてから追記し、専用の追記リゾルブが相2勝ち画素だけ再評価する(= レガシー画素を
				// 踏まない。MPH の PatchVIS ステンシルの代わりにクリア+2回目リゾルブで実現)。
				// Meshlet/PipelineAttribution 可視化はフル payload が要る(相2クリアで消える)ので従来順へ落とす。
				const bool interleaved{ twoPhase
					&& view.Settings().viewMode != ViewMode::Meshlet
					&& view.Settings().viewMode != ViewMode::PipelineAttribution };
				if (twoPhase)
				{
					// 相1: 前フレーム Hi-Z カリング + occluded を deferred へ退避 → **最終ターゲットへ描く(保持)**。
					MeshletCullViewParams phase1View{ cullView };
					phase1View.twoPhaseDeferred = true;
					cullOutputs = _meshletCullPass->AddPasses(graph, *meshletScene, phase1View);
					visBuffer = rasterize(cullOutputs, view.ViewProj()); // 相1 raster(Clear_Store・保持)
					if (interleaved && cullOutputs.capacity > 0)
					{
						// 相1リゾルブ(G-Buffer MRT 生成)→ レガシー追記合成(深度テストで手前勝ち)。
						gbuffer = _visBufferResolvePass->AddPass(graph, width, height,
							*meshletScene, cullOutputs, visBuffer, view.ViewProj(), cullView.cameraPos,
							materialBufferSrv, view.TimeSeconds());
						AddGBufferDrawPass(graph, gbuffer, gbufferPackets);
						legacyComposited = true;
					}
					// 今フレーム Hi-Z(hzb1)を**履歴 cur へ直接**書く(SPD は毎フレームこの 1 本に統合)。
					// インターリーブ順ではレガシー深度も入っている = 相2のカリングと次フレーム相1の
					// オクルーダにレガシーが効く。残る保守性は「相2 復活分が次フレーム prev に入らない」のみ。
					_hzbPass->AddPassInto(graph, visBuffer.depth, width, height, hzbCur, hzbLevels);
					historyHzbWritten = true;
					phase1HzbTexture = hzbCur;
					phase1HzbMips = hzbLevels;
					// 相2: deferred を hzb1 で再判定 → 復活分を相1の密リスト末尾へ**追記詰め**([n1, n1+n2))。
					MeshletCullViewParams hzb1View{ cullView };
					hzb1View.hzb = hzbCur;
					hzb1View.hzbWidth = HzbPass::HalfDimension(width);
					hzb1View.hzbHeight = HzbPass::HalfDimension(height);
					hzb1View.hzbMipCount = hzbLevels;
					hzb1View.prevViewProj = unjitteredViewProj; // hzb1 は今フレーム = 現在の unjittered 行列
					const MeshletDeferredCullOutputs deferredOut{
						_meshletCullPass->AddDeferredCullPass(graph, *meshletScene, cullOutputs, hzb1View) };
					// 相2 raster: 復活分だけを同ターゲットへ **追記** = 各クラスタ 1 回描き。
					// 密リスト(cullOutputs.visibleList)の追記領域を slotBase=counters[byte8] で描く。
					if (deferredOut.meshDispatchArgs.IsValid())
					{
						// インターリーブ順では相2 を専用 payload へ描き、本体へは非 0 画素だけ合流する
						// (本体 VisBuffer = 相1+相2 の最終状態。ピッキング / デバッグビュー / velocity が読む契約)。
						const RGTextureHandle phase2Payload{ _visBufferPass->AddAppendPass(graph, *meshletScene,
							cullOutputs.visibleList, deferredOut.meshDispatchArgs, cullOutputs.counters,
							cullOutputs.capacity, visBuffer, view.ViewProj(), materialBufferSrv, view.TimeSeconds(),
							/*separatePayload=*/legacyComposited) };
						meshletVelocityDraw.deferredArgs = deferredOut.meshDispatchArgs; // velocity も復活分を描く
						if (legacyComposited)
						{
							// 相2の追記リゾルブ: 相2 専用 payload(相2 が勝った画素だけ非 0)を読み、その画素だけ
							// G-Buffer を上書き(Load_Store)。相1 の stale payload でレガシー画素を踏まない。
							VisBufferOutput phase2Only{ visBuffer };
							phase2Only.visBuffer = phase2Payload;
							_visBufferResolvePass->AddAppendPass(graph, width, height,
								*meshletScene, cullOutputs, phase2Only, view.ViewProj(), cullView.cameraPos,
								materialBufferSrv, view.TimeSeconds(), gbuffer);
						}
					}
				}
				else
				{
					cullOutputs = _meshletCullPass->AddPasses(graph, *meshletScene, cullView);
					visBuffer = rasterize(cullOutputs, view.ViewProj());
				}

				if (cullOutputs.capacity > 0)
				{
					visBufferTexture = visBuffer.visBuffer;
					ctx.overdrawBuffer = visBuffer.overdraw;
					meshletCull = cullOutputs;
					// velocity(TAA)用: 可視リストを MS 再ラスタして動的インスタンスのモーションを書く。
					// レガシー velocity は depth EQUAL 前提でメッシュレット深度(DAG cut+MS 変換)と不一致のため
					// (picking と同じ崩れ方)、meshlet 分はこちらが描く。SW/hybrid ラスタ時は SW 画素の深度が
					// MS 再ラスタと一致せず部分的に欠ける(既定 OFF のオプトインモードの既知制限)。
					meshletVelocityDraw.scene = meshletScene;
					meshletVelocityDraw.visibleList = cullOutputs.visibleList;
					meshletVelocityDraw.meshDispatchArgs = cullOutputs.meshDispatchArgs;
					meshletVelocityDraw.counters = cullOutputs.counters;
					meshletVelocityDraw.capacity = cullOutputs.capacity;
					if (!legacyComposited)
					{
						gbuffer = _visBufferResolvePass->AddPass(graph, width, height,
							*meshletScene, cullOutputs, visBuffer, view.ViewProj(), cullView.cameraPos,
							scene->GetMaterialSystem().BufferSrvIndex(), view.TimeSeconds());
						// レガシー(非メッシュレット)残を同じターゲットへ通常 depth test で追記合成。
						AddGBufferDrawPass(graph, gbuffer, gbufferPackets);
					}
					// 今フレームの最終深度(メッシュレット + レガシー)から Hi-Z を生成し履歴 cur へ書く。
					// 次フレームの相1 がこれを prev として引く。オクルーダにレガシーも含める。
					if (hzbCur.IsValid() && !historyHzbWritten)
					{
						_hzbPass->AddPassInto(graph, gbuffer.depth, width, height, hzbCur, hzbLevels);
					}
					// occlusion 判定の集計ダンプ(occlusionDebug 時のみ。over-cull の原因特定用)。
					if (GCVarVisBufferOcclusionDebug.Get() != 0)
					{
						AddOcclusionProbeReadback(graph, cullOutputs, ctx.state);
					}
					gbufferFromVisBuffer = true;
				}
			}
		}
		if (!gbufferFromVisBuffer)
		{
			gbuffer = AddGBufferPass(graph, width, height, gbufferPackets);
		}
	}

	void RenderPipeline::AddEnvironmentMaintenancePasses(FrameContext& ctx)
	{
		RenderGraph& graph{ ctx.graph };
		const RenderScene* const scene{ ctx.scene };
		RenderView& view{ ctx.view };
		const GBufferOutput& gbuffer{ ctx.gbuffer };

		// ---- SDSM: 今フレームの深度を min/max リダクションして readback リングへ(結果は
		//      MaxFramesInFlight 遅延で次回以降のカスケードフィットに使う)。真 SDSM(GPU フィット)が
		//      走ったフレームは不要(同フレームでリダクション済み。minMax の二重 import も避ける)。 ----
		if (scene != nullptr && GCVarShadow.Get() != 0 && !ctx.sunShadow.gpuFit)
		{
			_shadowRenderer->AddDepthReducePasses(graph, gbuffer.depth, view); // リソースは ViewId ごと(複数ビュー安全)
		}

		// ---- スカイライト: 環境 BRDF LUT を永続テクスチャへ初回のみ焼く(以後のフレームは no-op)。 ----
		if (scene != nullptr)
		{
			scene->GetSkyLightFeature().AddPasses(graph);

			// ---- ReflectionProbe: ready ラッチ + GPU リスト更新 + キャプチャ FIFO(1 フレーム 1 個)。 ----
			// キャプチャ要求は ReflectionProbeComponent の配置/移動で binder が積む。
			ReflectionProbeFeature& reflectionProbeFeature{ scene->GetReflectionProbeFeature() };
			reflectionProbeFeature.UpdateReady();
			ReflectionProbeHandle captureHandle{};
			Vector3f capturePosition{};
			if (reflectionProbeFeature.TryBeginPendingCapture(captureHandle, capturePosition))
			{
				AddReflectionProbeCapturePasses(graph, scene, captureHandle, capturePosition);
			}
		}
	}

	void RenderPipeline::AddDecalPasses(FrameContext& ctx)
	{
		// G-Buffer 生成直後(まだ誰も読んでいない区間)にデカールを合成する。SSAO は G-Buffer 法線を
		// 読むため、法線を書き換える本パスは必ず SSAO より前。可視デカール 0 個は内部で no-op。
		if (ctx.scene == nullptr || _decalPass == nullptr || GCVarDecal.Get() == 0)
		{
			return;
		}
		_decalPass->AddPass(ctx.graph, ctx.gbuffer, ctx.view, ctx.scene->GetDecalFeature());
	}

	void RenderPipeline::AddSsaoPasses(FrameContext& ctx)
	{
		RenderGraph& graph{ ctx.graph };
		RenderView& view{ ctx.view };
		const GBufferOutput& gbuffer{ ctx.gbuffer };

		// ---- SSAO(XeGTAO): 深度+法線から AO term(R8_Uint、255 = 遮蔽なし)を計算する。 ----
		// r.SSAO.Quality 0 で完全 Off = パス群を積まず ssaoTerm を無効のままにする。ライティングは
		// ssaoIndex 無効を「遮蔽なし(AO=1.0)」として扱うので追加分岐なしで正しく描ける。
		// TAA 有効時はノイズ位相を回してフレーム間で異なるサンプルを取らせる(TAA 蓄積で平滑化)。
		RGTextureHandle& ssaoTerm{ ctx.ssaoTerm }; // 無効 = SSAO Off
		if (const int ssaoQuality{ GCVarSsaoQuality.Get() }; ssaoQuality > 0)
		{
			_ssaoPass->Settings().qualityLevel = std::clamp(ssaoQuality - 1, 0, 3);
			_ssaoPass->Settings().temporalNoiseIndex =
				(GetAaMode() == AaMode::Taa) ? static_cast<uint32_t>(view.FrameIndex() % 64) : 0u;
			ssaoTerm = _ssaoPass->AddPasses(graph, view, gbuffer.depth, gbuffer.normal);
		}
	}

	void RenderPipeline::AddSsrPasses(FrameContext& ctx)
	{
		// SSR は前フレームの最終 HDR を色ソースにする(SsrPass 内の履歴)。ミス時はライティング側で
		// ローカルプローブ→スカイへフォールバックするので、有効化しても絵が破綻しない層構造。
		// _ssrPass == nullptr は enableSsr=false のパイプライン(プレビュー等)。
		if (_ssrPass == nullptr || ctx.scene == nullptr || GCVarSsr.Get() == 0)
		{
			return;
		}
		const SsrInputs inputs{ ctx.gbuffer.depth, ctx.gbuffer.normal, ctx.gbuffer.rm };
		ctx.ssrActive = true; // 履歴 import 済み = フレーム末の AddSceneColorCapture が対で必須
		ctx.ssrTerm = _ssrPass->AddPasses(ctx.graph, ctx.view, inputs, ctx.width, ctx.height,
			ctx.state.ssrColorHistory, ctx.state.ssrHistory);
	}

	void RenderPipeline::AddPickingPasses(FrameContext& ctx)
	{
		if (_pickingPass == nullptr)
		{
			return; // editorOverlays 無効のパイプライン
		}
		RenderGraph& graph{ ctx.graph };
		RenderView& view{ ctx.view };
		MeshletScene* const meshletScene{ ctx.meshletScene };
		const GBufferOutput& gbuffer{ ctx.gbuffer };
		const Span<const DrawPacket> pickingPackets{ ctx.pickingPackets };
		const bool gbufferFromVisBuffer{ ctx.gbufferFromVisBuffer };
		const RGTextureHandle visBufferTexture{ ctx.visBufferTexture };
		const MeshletCullOutputs& meshletCull{ ctx.meshletCull };

		// ---- GPU ピッキング(オンデマンド): 要求があれば ID パス + 抽出 + readback を積む。 ----
		// シーン深度に depth EQUAL で描くため G-Buffer の後(可視フラグメントだけ ID が残る)。
		// VisBuffer 経路ではメッシュレット経路のインスタンスを ID ラスタに提出しない(深度 EQUAL が
		// DAG 簡約/MS 変換式差で成立しない)ため、payload → pickingId 直引きの入力を渡す。
		_pickingPass->AddPasses(graph, pickingPackets, gbuffer.depth, view,
			gbufferFromVisBuffer ? visBufferTexture : RGTextureHandle{},
			gbufferFromVisBuffer ? meshletCull.visibleList : RGBufferHandle{},
			gbufferFromVisBuffer && meshletScene != nullptr ? meshletScene->InstancesSrv() : 0u);
	}

	void RenderPipeline::ResolveLightingInputs(FrameContext& ctx)
	{
		const RenderScene* const scene{ ctx.scene };

		// ---- ライティングパス: G-Buffer + 深度を読み、ライトを累積して viewportColor へ書く。 ----
		// ライトは scene が所有する種別ごとの feature(保持型)の GPU バッファを pull する(scene 無しは件数 0)。
		const PointLightFeature* pointLights{ scene != nullptr ? &scene->GetPointLightFeature() : nullptr };
		const SpotLightFeature* spotLights{ scene != nullptr ? &scene->GetSpotLightFeature() : nullptr };
		const DirectionalLightFeature* directionalLights{ scene != nullptr ? &scene->GetDirectionalLightFeature() : nullptr };
		// スカイライト(IBL)。キャプチャ翌フレームから有効(未キャプチャ/準備前は invalid = シェーダ側で定数環境光へ)。
		const SkyLightFeature* skyLight{ scene != nullptr ? &scene->GetSkyLightFeature() : nullptr };
		const bool skyLightReady{ skyLight != nullptr && GCVarSkyLight.Get() != 0 && skyLight->IsReadyForSampling() };
		// ローカル反射プローブ(複数・Sphere/Box 影響形状)。スカイを**基底レイヤー**に、ライティング側が
		// サイズ降順のペインターズ合成(ネスト対応)で上書きする(旧: 単一プローブでスカイ置換、は廃止)。
		// EnvBRDF LUT はシーン非依存なので SkyLight のものを共用。
		const ReflectionProbeFeature* reflectionProbe{ scene != nullptr ? &scene->GetReflectionProbeFeature() : nullptr };
		const bool probeReady{ reflectionProbe != nullptr && reflectionProbe->AnyReady() };
		const uint32_t skyOnlyShSrv{ skyLightReady ? skyLight->IrradianceShSrv() : rhi::InvalidBindlessIndex };
		const uint32_t skyIrradianceShSrv{ skyOnlyShSrv };
		const uint32_t prefilteredEnvSrv{ skyLightReady ? skyLight->PrefilteredCubemapSrv() : rhi::InvalidBindlessIndex };
		const uint32_t envBrdfLutSrv{ (probeReady || skyLightReady) && skyLight != nullptr
			? skyLight->EnvBrdfLutSrv() : rhi::InvalidBindlessIndex };

		// 成果(ライティング/PT/スカイ/雲/デバッグ球が読む)。
		ctx.pointLights = pointLights;
		ctx.spotLights = spotLights;
		ctx.directionalLights = directionalLights;
		ctx.skyLight = skyLight;
		ctx.skyLightReady = skyLightReady;
		ctx.probeReady = probeReady;
		ctx.skyOnlyShSrv = skyOnlyShSrv;
		ctx.skyIrradianceShSrv = skyIrradianceShSrv;
		ctx.prefilteredEnvSrv = prefilteredEnvSrv;
		ctx.envBrdfLutSrv = envBrdfLutSrv;
		ctx.reflectionProbeBufferSrv = probeReady ? reflectionProbe->ProbeBufferSrv() : rhi::InvalidBindlessIndex;
		ctx.reflectionProbeCount = probeReady ? reflectionProbe->ProbeCount() : 0;
	}

	void RenderPipeline::UpdateRayTracingAndProbeVolume(FrameContext& ctx)
	{
		RenderGraph& graph{ ctx.graph };
		const RenderScene* const scene{ ctx.scene };
		const DirectionalLightFeature* const directionalLights{ ctx.directionalLights };
		const SkyLightFeature* const skyLight{ ctx.skyLight };
		const bool skyLightReady{ ctx.skyLightReady };
		const uint32_t skyOnlyShSrv{ ctx.skyOnlyShSrv };

		// ---- レイトレースシーン(BLAS/TLAS)+ 適応プローブボリュームベイク(gi.bakevolume)。 ----
		// TLAS は毎フレーム再ビルド(標準形)。焼けた SH プールを拡散アンビエントへ供給する
		// (レイが可視性を運ぶので屋内で空の寄与が正しく消える。鏡面(prefilteredEnv)は従来のまま)。
		if (scene != nullptr && _device.SupportsRayTracing())
		{
			scene->GetRayTracingScene().Update(graph, scene->GetMeshFeature());

			if (GProbeClearRequested)
			{
				GProbeClearRequested = false;
				_probeBakePass->Clear();
			}
			if (GVolumeBakeRequested)
			{
				GVolumeBakeRequested = false;
				// ジオメトリ分布 = 各インスタンスのワールド AABB(メッシュのローカル AABB を transform で
				// 変換した 8 頂点の AABB)。AABB が重なるセルが高密度ブリック(L0)になる。
				std::vector<ProbeBakePass::GeometryBounds> geometryBounds;
				geometryBounds.reserve(scene->GetMeshFeature().Instances().size());
				for (const MeshInstance& instance : scene->GetMeshFeature().Instances())
				{
					if (instance.mesh == nullptr || !instance.mesh->IsValid())
					{
						continue;
					}
					const Vector3f localMin{ instance.mesh->BoundsMin() };
					const Vector3f localMax{ instance.mesh->BoundsMax() };
					float im[16];
					std::memcpy(im, &instance.transform, sizeof(im)); // 列優先 m[c*4+r]
					ProbeBakePass::GeometryBounds world{};
					bool first{ true };
					for (uint32_t corner{ 0 }; corner < 8; ++corner)
					{
						const float lx{ (corner & 1u) != 0 ? localMax.GetX() : localMin.GetX() };
						const float ly{ (corner & 2u) != 0 ? localMax.GetY() : localMin.GetY() };
						const float lz{ (corner & 4u) != 0 ? localMax.GetZ() : localMin.GetZ() };
						const float wx{ im[0] * lx + im[4] * ly + im[8] * lz + im[12] };
						const float wy{ im[1] * lx + im[5] * ly + im[9] * lz + im[13] };
						const float wz{ im[2] * lx + im[6] * ly + im[10] * lz + im[14] };
						if (first)
						{
							world.min = Vector3f{ wx, wy, wz };
							world.max = world.min;
							first = false;
						}
						else
						{
							world.min = Vector3f{ (std::min)(world.min.GetX(), wx),
								(std::min)(world.min.GetY(), wy), (std::min)(world.min.GetZ(), wz) };
							world.max = Vector3f{ (std::max)(world.max.GetX(), wx),
								(std::max)(world.max.GetY(), wy), (std::max)(world.max.GetZ(), wz) };
						}
					}
					geometryBounds.push_back(world);
				}
				_probeBakePass->RequestVolumeBake(
					Span<const ProbeBakePass::GeometryBounds>{ geometryBounds.data(), geometryBounds.size() },
					GVolumeBakeSpacing);
			}
			// 毎フレーム: インデックス格子/ブリックメタをトランジェントへ(ライティング/ベイク/デバッグ球が参照)。
			_probeBakePass->PrepareFrame();
			if (_probeBakePass->HasPendingVolumeWork())
			{
				// 太陽 = 先頭 DirectionalLight(無ければゼロ=空のみ)。
				Vector3f sunDirection{ 0.0f, 0.0f, 0.0f };
				Vector3f sunIlluminance{ 0.0f, 0.0f, 0.0f };
				GpuDirectionalLight sun{};
				if (directionalLights != nullptr && directionalLights->TryGetFirstLight(sun))
				{
					sunDirection = Vector3f{ -sun.direction[0], -sun.direction[1], -sun.direction[2] };
					sunIlluminance = Vector3f{
						sun.color[0] * sun.intensity, sun.color[1] * sun.intensity, sun.color[2] * sun.intensity };
				}
				// ミス時の空 = SkyLight のソースキューブ(プリフィルタ前の生の放射輝度)。フォールバック SH には
				// 現在のアンビエント(空 or 前回ボリューム)を渡す=繰り返しベイクで多バウンスへ収束。
				const uint32_t skyCubeSrv{ skyLightReady ? skyLight->SourceCubemapSrv() : rhi::InvalidBindlessIndex };
				const uint32_t fallbackShSrv{ skyOnlyShSrv };
				_probeBakePass->AddVolumePass(graph, scene->GetRayTracingScene(), skyCubeSrv, fallbackShSrv,
					sunDirection, sunIlluminance);
			}
		}
	}

	void RenderPipeline::AddLightingPass(FrameContext& ctx)
	{
		RenderGraph& graph{ ctx.graph };
		const RenderScene* const scene{ ctx.scene };
		RenderView& view{ ctx.view };
		const RGTextureHandle viewportColor{ ctx.viewportColor };
		const GBufferOutput& gbuffer{ ctx.gbuffer };
		const RGTextureHandle ssaoTerm{ ctx.ssaoTerm };
		const ShadowOutput& sunShadow{ ctx.sunShadow };
		const LocalShadowOutput& localShadow{ ctx.localShadow };
		const PointLightFeature* const pointLights{ ctx.pointLights };
		const SpotLightFeature* const spotLights{ ctx.spotLights };
		const DirectionalLightFeature* const directionalLights{ ctx.directionalLights };
		const uint32_t skyIrradianceShSrv{ ctx.skyIrradianceShSrv };
		const uint32_t prefilteredEnvSrv{ ctx.prefilteredEnvSrv };
		const uint32_t envBrdfLutSrv{ ctx.envBrdfLutSrv };
		const uint32_t reflectionProbeBufferSrv{ ctx.reflectionProbeBufferSrv };
		const uint32_t reflectionProbeCount{ ctx.reflectionProbeCount };
		const RGTextureHandle ssrTerm{ ctx.ssrTerm };
		const rhi::PipelineHandle lightingPipeline{ _pipeline };
		const rhi::GpuVirtualAddress viewConstantsVa{ view.ViewConstants() };

		// ---- Clustered Deferred: froxel を構築しポイントライトをカリング(r.Lighting.Clustered)。
		//      scene 有り & ポイントライト有り & CVar ON のみ。無効時はライティングがブルートへフォールバック。 ----
		ClusteredLightGrid clusterGrid{};
		if (scene != nullptr && GCVarClusteredLighting.Get() != 0)
		{
			clusterGrid = _clusteredLightCulling->AddPasses(graph, view, *scene);
		}

		// ---- 適応プローブボリューム GI(gi.bakevolume): 完了時のみライティングへ供給(ベイク中は空 SH のまま)。 ----
		const bool probeVolumeReady{ _probeBakePass->VolumeSampleReady() };
		const uint32_t probeIndexGridSrv{ probeVolumeReady ? _probeBakePass->IndexGridSrv() : rhi::InvalidBindlessIndex };
		const uint32_t probeIndexGridOffset{ probeVolumeReady ? _probeBakePass->IndexGridOffsetBytes() : 0u };
		const uint32_t probeBrickMetaSrv{ probeVolumeReady ? _probeBakePass->BrickMetaSrv() : rhi::InvalidBindlessIndex };
		const uint32_t probeBrickMetaOffset{ probeVolumeReady ? _probeBakePass->BrickMetaOffsetBytes() : 0u };
		const uint32_t probePoolSrv{ probeVolumeReady ? _probeBakePass->PoolSrv() : rhi::InvalidBindlessIndex };
		const Vector3f probeGridOrigin{ probeVolumeReady ? _probeBakePass->GridOrigin() : Vector3f{ 0.0f, 0.0f, 0.0f } };
		const float probeCellSize{ probeVolumeReady ? _probeBakePass->CellSizeWs() : 1.0f };
		const float probeNormalBias{ probeVolumeReady ? _probeBakePass->NormalBiasWs() : 0.0f };
		const uint32_t probeGridCountX{ probeVolumeReady ? _probeBakePass->CellCounts()[0] : 0u };
		const uint32_t probeGridCountY{ probeVolumeReady ? _probeBakePass->CellCounts()[1] : 0u };
		const uint32_t probeGridCountZ{ probeVolumeReady ? _probeBakePass->CellCounts()[2] : 0u };

		struct LightingPassData
		{
			RGTextureSRV baseColor{};
			RGTextureSRV normal{};
			RGTextureSRV rm{};
			RGTextureSRV depth{};
			RGTextureSRV ssao{};
			RGTextureSRV shadowMaps[ShadowOutput::kCascadeCount]{};
			RGBufferReadAccess shadowFit{}; // 真 SDSM: カスケード行列/texel/分割のフィットバッファ(PS 読み)
			RGBufferReadAccess clusterProbeCount{};   // 反射プローブのクラスタ割り当て(probesValid 時のみ)
			RGBufferReadAccess clusterProbeIndices{};
			RGTextureSRV ssr{};                       // SSR term(rgb=放射輝度, a=信頼度。無効 = Off)
			RGTextureSRV spotShadowMaps[LocalShadowOutput::kMaxShadowedSpots]{};
			RGTextureSRV pointShadowMaps[LocalShadowOutput::kPointFaces]{};
			RGTextureHandle output{};
			RGBufferReadAccess clusterLightCount{};   // Clustered: per-cluster ライト件数(valid 時のみ Read)
			RGBufferReadAccess clusterLightIndices{}; // Clustered: per-cluster ライトインデックス
		};
		const float shadowNormalBiasScale{ _shadowRenderer->Settings().normalBiasScale };
		const float shadowDistance{ _shadowRenderer->Settings().distance };
		const float shadowInvResolution{ 1.0f / static_cast<float>(_shadowRenderer->Settings().resolution) };
		const uint32_t shadowDebugCascades{ GCVarShadowVisualize.Get() != 0 ? 1u : 0u };
		const float spotShadowInvResolution{ 1.0f / static_cast<float>(_localShadowRenderer->Settings().spotResolution) };
		const float spotShadowNormalOffset{ _localShadowRenderer->Settings().spotNormalOffset };
		const float pointShadowBias{ _localShadowRenderer->Settings().pointBias };
		const LightingPassData& lighting{ graph.AddRasterPass<LightingPassData>(
			u8"Passes.DeferredLighting",
			[&](RasterPassBuilder& builder, LightingPassData& passData)
			{
				passData.baseColor = builder.Read(graph.CreateSRV(gbuffer.baseColor));
				passData.normal = builder.Read(graph.CreateSRV(gbuffer.normal));
				passData.rm = builder.Read(graph.CreateSRV(gbuffer.rm));
				passData.depth = builder.Read(graph.CreateSRV(gbuffer.depth));
				if (ssaoTerm.IsValid()) // SSAO Off 時は無効=読まない(下で ssaoIndex を無効に)
				{
					passData.ssao = builder.Read(graph.CreateSRV(ssaoTerm));
				}
				for (uint32_t i{ 0 }; i < sunShadow.count; ++i)
				{
					passData.shadowMaps[i] = builder.Read(graph.CreateSRV(sunShadow.maps[i]));
				}
				if (sunShadow.fitBuffer.IsValid()) // 真 SDSM: 行列/texel/分割はフィットバッファが真実
				{
					passData.shadowFit = builder.Read(sunShadow.fitBuffer, rhi::PipelineAccess::SrvPixel);
				}
				for (uint32_t i{ 0 }; i < localShadow.spotCount; ++i)
				{
					passData.spotShadowMaps[i] = builder.Read(graph.CreateSRV(localShadow.spotMaps[i]));
				}
				if (localShadow.pointEnabled)
				{
					for (uint32_t i{ 0 }; i < LocalShadowOutput::kPointFaces; ++i)
					{
						passData.pointShadowMaps[i] = builder.Read(graph.CreateSRV(localShadow.pointMaps[i]));
					}
				}
				if (clusterGrid.valid)
				{
					passData.clusterLightCount = builder.Read(clusterGrid.lightCountBuffer, rhi::PipelineAccess::SrvPixel);
					passData.clusterLightIndices = builder.Read(clusterGrid.lightIndicesBuffer, rhi::PipelineAccess::SrvPixel);
				}
				if (clusterGrid.probesValid)
				{
					passData.clusterProbeCount = builder.Read(clusterGrid.probeCountBuffer, rhi::PipelineAccess::SrvPixel);
					passData.clusterProbeIndices = builder.Read(clusterGrid.probeIndicesBuffer, rhi::PipelineAccess::SrvPixel);
				}
				if (ssrTerm.IsValid())
				{
					passData.ssr = builder.Read(graph.CreateSRV(ssrTerm), rhi::PipelineAccess::SrvPixel);
				}
				passData.output = builder.UseColorTarget(graph.CreateRTV(viewportColor), rhi::RenderTargetAction::Clear_Store);
			},
			[device = &_device, lightingPipeline, pointLights, spotLights, directionalLights, viewConstantsVa,
				skyIrradianceShSrv, prefilteredEnvSrv, envBrdfLutSrv, reflectionProbeBufferSrv, reflectionProbeCount,
				probeIndexGridSrv, probeIndexGridOffset, probeBrickMetaSrv, probeBrickMetaOffset, probePoolSrv,
				probeGridOrigin, probeCellSize, probeNormalBias, probeGridCountX, probeGridCountY, probeGridCountZ,
				sunShadow, localShadow, shadowNormalBiasScale, shadowDistance, shadowInvResolution, shadowDebugCascades,
				spotShadowInvResolution, spotShadowNormalOffset, pointShadowBias, clusterGrid](
				const RenderGraphRegistry& registry, const LightingPassData& passData, rhi::CommandContext& commandContext)
			{
				// パス定数(b2)。DeferredLighting.slang の LightingPassConstants の生成ミラー。
				shadergen::gLightingConstantsCB constants{};
				constants.baseColorIndex = registry.GetSrvIndex(passData.baseColor);
				constants.normalIndex = registry.GetSrvIndex(passData.normal);
				constants.rmIndex = registry.GetSrvIndex(passData.rm);
				constants.depthIndex = registry.GetSrvIndex(passData.depth);
				constants.ssaoIndex = passData.ssao.IsValid() ? registry.GetSrvIndex(passData.ssao) : rhi::InvalidBindlessIndex;
				constants.directionalLightBufferIndex = directionalLights != nullptr ? directionalLights->BufferSrv() : rhi::InvalidBindlessIndex;
				constants.directionalLightCount = directionalLights != nullptr ? directionalLights->LightCount() : 0u;
				constants.pointLightBufferIndex = pointLights != nullptr ? pointLights->BufferSrv() : rhi::InvalidBindlessIndex;
				constants.pointLightCount = pointLights != nullptr ? pointLights->LightCount() : 0u;
				constants.spotLightBufferIndex = spotLights != nullptr ? spotLights->BufferSrv() : rhi::InvalidBindlessIndex;
				constants.spotLightCount = spotLights != nullptr ? spotLights->LightCount() : 0u;
				constants.skyIrradianceShIndex = skyIrradianceShSrv;
				constants.prefilteredEnvIndex = prefilteredEnvSrv;
				constants.envBrdfLutIndex = envBrdfLutSrv;
				constants.prefilteredMipCount = SkyLightFeature::kPrefilteredMipCount;
				// ---- ローカル反射プローブ(サイズ降順配列。生成構造体はゼロ初期化 = index 0 が有効値なので
				//      無効は 0xFFFFFFFF を明示)。 ----
				constants.reflectionProbeBufferIndex = reflectionProbeBufferSrv;
				constants.reflectionProbeCount = reflectionProbeCount;
				constants.clusterProbeCountIndex = passData.clusterProbeCount.IsValid()
					? registry.GetSrvIndex(passData.clusterProbeCount) : rhi::InvalidBindlessIndex;
				constants.clusterProbeIndicesIndex = passData.clusterProbeIndices.IsValid()
					? registry.GetSrvIndex(passData.clusterProbeIndices) : rhi::InvalidBindlessIndex;
				constants.maxProbesPerCluster = clusterGrid.maxProbesPerCluster;
				constants.ssrReflectionIndex = passData.ssr.IsValid()
					? registry.GetSrvIndex(passData.ssr) : rhi::InvalidBindlessIndex;
				// ---- 適応プローブボリューム GI(無効 index = 未ベイク=空 SH のまま)。 ----
				constants.probeIndexGridIndex = probeIndexGridSrv;
				constants.probeIndexGridOffset = probeIndexGridOffset;
				constants.probeBrickMetaIndex = probeBrickMetaSrv;
				constants.probeBrickMetaOffset = probeBrickMetaOffset;
				constants.probePoolIndex = probePoolSrv;
				constants.probeGridOriginWs = probeGridOrigin;
				constants.probeCellSizeWs = probeCellSize;
				constants.probeNormalBiasWs = probeNormalBias;
				constants.probeGridCountX = probeGridCountX;
				constants.probeGridCountY = probeGridCountY;
				constants.probeGridCountZ = probeGridCountZ;
				// ---- Clustered(valid のときのみ useClusters=1。無効時は 0 のまま=ポイントライトは全画素ブルート)。 ----
				if (clusterGrid.valid)
				{
					constants.useClusters = 1u;
					constants.clusterLightCountIndex = registry.GetSrvIndex(passData.clusterLightCount);
					constants.clusterLightIndicesIndex = registry.GetSrvIndex(passData.clusterLightIndices);
					constants.maxLightsPerCluster = clusterGrid.maxLightsPerCluster;
					constants.clusterGridX = clusterGrid.gridX;
					constants.clusterGridY = clusterGrid.gridY;
					constants.clusterGridZ = clusterGrid.gridZ;
					constants.clusterTileSizePx = clusterGrid.tileSizePx;
					constants.clusterScreenWidth = clusterGrid.screenWidth;
					constants.clusterScreenHeight = clusterGrid.screenHeight;
					constants.clusterZNear = clusterGrid.zNear;
					constants.clusterZFar = clusterGrid.zFar;
				}
				// ---- CSM(count==0 は全フィールド 0 のまま=シェーダ側でシャドウ無効)。 ----
				// 真 SDSM: 有効時 shadowMatrices/TexelSizes/Splits は未充填(シェーダは shadowFitSrv 経由で
				// フィットバッファを読む)。0xFFFFFFFF = 無効(生成構造体はゼロ初期化 = 0 は有効 index)。
				constants.shadowFitSrv = passData.shadowFit.IsValid()
					? registry.GetSrvIndex(passData.shadowFit) : 0xFFFFFFFFu;
				if (sunShadow.count > 0)
				{
					constants.shadowMatrices[0] = sunShadow.cascades[0].viewProj;
					constants.shadowMatrices[1] = sunShadow.cascades[1].viewProj;
					constants.shadowMatrices[2] = sunShadow.cascades[2].viewProj;
					constants.shadowMatrices[3] = sunShadow.cascades[3].viewProj;
					constants.shadowTexelSizes = Vector4f{
						sunShadow.cascades[0].texelWorldSize, sunShadow.cascades[1].texelWorldSize,
						sunShadow.cascades[2].texelWorldSize, sunShadow.cascades[3].texelWorldSize };
					constants.shadowMapIndices[0] = registry.GetSrvIndex(passData.shadowMaps[0]);
					constants.shadowMapIndices[1] = registry.GetSrvIndex(passData.shadowMaps[1]);
					constants.shadowMapIndices[2] = registry.GetSrvIndex(passData.shadowMaps[2]);
					constants.shadowMapIndices[3] = registry.GetSrvIndex(passData.shadowMaps[3]);
					constants.shadowSplits = Vector4f{
						sunShadow.splits[0], sunShadow.splits[1], sunShadow.splits[2], sunShadow.splits[3] };
					constants.shadowRangeNear = sunShadow.rangeNear;
					constants.shadowNearPlane = sunShadow.nearPlane;
					constants.shadowCascadeCount = sunShadow.count;
					constants.shadowNormalBiasScale = shadowNormalBiasScale;
					constants.shadowDistance = shadowDistance;
					constants.shadowInvResolution = shadowInvResolution;
					constants.shadowDebugCascades = shadowDebugCascades; // r.Shadow.Visualize
				}
				// ---- ローカルライトシャドウ(スポット先頭 4 灯 / ポイント先頭 1 灯)。 ----
				for (uint32_t i{ 0 }; i < localShadow.spotCount; ++i)
				{
					const uint32_t srv{ registry.GetSrvIndex(passData.spotShadowMaps[i]) };
					switch (i)
					{
					case 0: constants.spotShadowMatrices[0] = localShadow.spotMatrices[0]; constants.spotShadowMapIndices[0] = srv; break;
					case 1: constants.spotShadowMatrices[1] = localShadow.spotMatrices[1]; constants.spotShadowMapIndices[1] = srv; break;
					case 2: constants.spotShadowMatrices[2] = localShadow.spotMatrices[2]; constants.spotShadowMapIndices[2] = srv; break;
					default: constants.spotShadowMatrices[3] = localShadow.spotMatrices[3]; constants.spotShadowMapIndices[3] = srv; break;
					}
				}
				constants.spotShadowCount = localShadow.spotCount;
				constants.spotShadowInvResolution = spotShadowInvResolution;
				constants.spotShadowNormalOffset = spotShadowNormalOffset;
				if (localShadow.pointEnabled)
				{
					constants.pointShadowEnabled = 1u;
					constants.pointShadowBias = pointShadowBias;
					constants.pointShadowMapIndices[0][0] = registry.GetSrvIndex(passData.pointShadowMaps[0]);
					constants.pointShadowMapIndices[0][1] = registry.GetSrvIndex(passData.pointShadowMaps[1]);
					constants.pointShadowMapIndices[0][2] = registry.GetSrvIndex(passData.pointShadowMaps[2]);
					constants.pointShadowMapIndices[0][3] = registry.GetSrvIndex(passData.pointShadowMaps[3]);
					constants.pointShadowMapIndices[1][0] = registry.GetSrvIndex(passData.pointShadowMaps[4]);
					constants.pointShadowMapIndices[1][1] = registry.GetSrvIndex(passData.pointShadowMaps[5]);
				}
				commandContext.SetPipeline(lightingPipeline);
				SetShaderConstants(commandContext, ShaderConstantSlot::View, viewConstantsVa); // b1: PerView(invViewProj/cameraWorldPos)
				UploadPassConstants(*device, commandContext, constants);
				commandContext.Draw(3, 1, 0, 0); // フルスクリーン三角形
			}) };

		// ---- Blackboard へ正準リソースを発行。以後、SceneColor の**物理実体を差し替えた**パス
		//      (スカイ/雲/TAA)は Set し直す。同一リソースへの上書き(参照スフィア等)は再発行不要
		//      (version-less ハンドル=同一性なので常に最新が読める)。 ----
		ctx.sceneColor = lighting.output;
		ctx.sceneDepth = gbuffer.depth;
		graph.Blackboard().Set(kBbSceneColor, ctx.sceneColor);
		graph.Blackboard().Set(kBbSceneDepth, ctx.sceneDepth);
	}

	void RenderPipeline::AddPathTracerOverride(FrameContext& ctx)
	{
		RenderGraph& graph{ ctx.graph };
		const RenderScene* const scene{ ctx.scene };
		RenderView& view{ ctx.view };
		RGTextureHandle& sceneColor{ ctx.sceneColor };
		const SkyLightFeature* const skyLight{ ctx.skyLight };
		const bool skyLightReady{ ctx.skyLightReady };
		const PointLightFeature* const pointLights{ ctx.pointLights };
		const SpotLightFeature* const spotLights{ ctx.spotLights };
		const DirectionalLightFeature* const directionalLights{ ctx.directionalLights };

		// ---- リファレンス・パストレーサ(r.PathTracer): シーンカラーをパストレース結果へ差し替える。 ----
		// 空はミスシェーディング(スカイキューブ)・AA/GI は蓄積が担うため、後続のスカイ/雲/デバッグ球/TAA は
		// スキップする。ラスタのライティングは消費者を失い graph の参照カウントで淘汰される(深度は
		// グリッド/ピッキングが読むので生きる)。露出/トーンマップは共通経路=ラスタと直接比較できる。
		// r.PathTracer はグローバル CVar のため、適用可否は desc の applyGlobalPathTracer で
		// viewport ごとに選ぶ(プレビュー/サムネイルは false)。
		const bool pathTracerActive{ _applyGlobalPathTracer && GCVarPathTracer.Get() != 0
			&& scene != nullptr
			&& _pathTracerPass->IsSupported() && scene->GetRayTracingScene().IsReady() };
		if (pathTracerActive)
		{
			const int32_t bounces{ GCVarPathTracerBounces.Get() };
			_pathTracerPass->Settings().maxBounces = static_cast<uint32_t>(std::clamp(bounces, 1, 16));
			_pathTracerPass->Settings().radianceClamp = std::fmax(GCVarPathTracerClamp.Get(), 0.0f);

			PathTracerInputs ptInputs{};
			ptInputs.tlasSrv = scene->GetRayTracingScene().TlasSrv();
			ptInputs.shadeTableSrv = scene->GetRayTracingScene().ShadeTableSrv();
			ptInputs.shadeTableOffset = scene->GetRayTracingScene().ShadeTableOffsetBytes();
			ptInputs.skyCubeSrv = skyLightReady ? skyLight->SourceCubemapSrv() : rhi::InvalidBindlessIndex;
			ptInputs.materials = &scene->GetMaterialSystem();
			ptInputs.directionalLights = directionalLights;
			ptInputs.pointLights = pointLights;
			ptInputs.spotLights = spotLights;
			sceneColor = _pathTracerPass->AddPass(graph, ptInputs, view);
			graph.Blackboard().Set(kBbSceneColor, sceneColor);
		}

		ctx.pathTracerActive = pathTracerActive;
	}

	void RenderPipeline::AddSkyAndCloudPasses(FrameContext& ctx)
	{
		RenderGraph& graph{ ctx.graph };
		const RenderScene* const scene{ ctx.scene };
		RenderView& view{ ctx.view };
		// 正射影ビュー(軸固定 Top/Front 等): 空・雲・環境背景は透視レイ復元(w=0 の方向逆射影)前提
		// のため積まない = DCC 同様の無地背景。IBL(ライティングへの寄与)は ResolveLightingInputs
		// 側で解決済みなので陰影には影響しない。判定は viewToClip の w 行(列優先 m[11])。
		{
			float viewToClipM[16];
			std::memcpy(viewToClipM, &view.ViewToClip(), sizeof(viewToClipM));
			if (viewToClipM[11] == 0.0f)
			{
				return;
			}
		}
		RGTextureHandle& sceneColor{ ctx.sceneColor };
		const RGTextureHandle sceneDepth{ ctx.sceneDepth };
		const bool pathTracerActive{ ctx.pathTracerActive };
		const DirectionalLightFeature* const directionalLights{ ctx.directionalLights };
		const SkyLightFeature* const skyLight{ ctx.skyLight };
		const bool skyLightReady{ ctx.skyLightReady };

		// ---- スタジオ背景モード(environmentBackground=false。サムネイル/プレビュー): 環境は IBL に
		//      だけ使い、背景は無地のチェッカーボード。大気散乱・雲も背景装飾なので積まない。 ----
		if (!pathTracerActive && (!_environmentBackground || !view.Settings().showEnvironmentBackground))
		{
			if (scene != nullptr && scene->GetSkyLightFeature().HasCubeSource())
			{
				scene->GetSkyLightFeature().UpdateEnvironmentCapture(graph); // IBL 焼き直しは従来どおり
			}
			sceneColor = _environmentBackgroundPass->AddCheckerPass(graph, sceneColor, sceneDepth, view);
			graph.Blackboard().Set(kBbSceneColor, sceneColor);
			return;
		}

		// ---- HDR 環境マップモード(cooked TextureCube): SkyLight に外部キューブが設定されたシーンは
		//      大気散乱を止め、IBL はソース変更時のみ焼き直し、背景はキューブを直接描く。 ----
		if (!pathTracerActive && scene != nullptr && scene->GetSkyLightFeature().HasCubeSource())
		{
			SkyLightFeature& environmentSkyLight{ scene->GetSkyLightFeature() };
			environmentSkyLight.UpdateEnvironmentCapture(graph); // ソース変更後の初回だけキャプチャが積まれる
			sceneColor = _environmentBackgroundPass->AddPass(graph, sceneColor, sceneDepth,
				environmentSkyLight.CubeSourceSrv(), view, environmentSkyLight.CubeSourceYaw(),
				environmentSkyLight.CubeSourceIntensity(), view.Settings().environmentBackgroundBlur);
			graph.Blackboard().Set(kBbSceneColor, sceneColor);
		}
		// ---- スカイ大気散乱: LUT 生成(CS ×4)→ HDR シーンカラーへフルスクリーン合成。未設定ならスキップ。
		//      入出力は Blackboard(SceneColor/SceneDepth)経由。 ----
		else if (!pathTracerActive && scene != nullptr && scene->GetSkyAtmosphereFeature().IsActive())
		{
			AddSkyAtmospherePasses(graph, scene->GetSkyAtmosphereFeature(), directionalLights,
				GCVarSkyLight.Get() != 0 ? &scene->GetSkyLightFeature() : nullptr, view);
			sceneColor = graph.Blackboard().Get<RGTextureHandle>(kBbSceneColor);
		}

		// ---- ボリューメトリック雲(r.VolumetricClouds): スカイの上へ premultiplied alpha で合成。 ----
		// 単位系(km/惑星半径)と太陽はスカイと共有する(スカイ非アクティブ時は既定パラメータ)。
		const int32_t volumetricCloudsMode{ GCVarVolumetricClouds.Get() };
		const bool sceneWantsClouds{ scene == nullptr || scene->VolumetricCloudsEnabled() };
		if (!pathTracerActive && volumetricCloudsMode != 0 && sceneWantsClouds)
		{
			const SkyAtmosphereParams defaultSkyParams{};
			const SkyAtmosphereParams& skyParams{ scene != nullptr
				? scene->GetSkyAtmosphereFeature().Parameters() : defaultSkyParams };
			// 1=通常、2〜4=密度パイプラインの段階可視化(白黒)。
			const uint32_t cloudDebugMode{ volumetricCloudsMode >= 2 ? static_cast<uint32_t>(volumetricCloudsMode) : 0u };
			// 雲の環境光色 = 空 SH(プローブでなく純スカイ。雲は空中にあるのでシーンプローブは不適)。
			const uint32_t cloudAmbientShSrv{ skyLightReady ? skyLight->IrradianceShSrv() : rhi::InvalidBindlessIndex };
			// 大気透過率 LUT(スカイパスが同一グラフ内で公開。スカイ非アクティブ時は無効 = 透過率 1)。
			RGTextureHandle skyTransmittanceLut{};
			(void)graph.Blackboard().TryGet(kBbSkyTransmittanceLut, skyTransmittanceLut);
			sceneColor = _volumetricCloudsPass->AddPasses(graph, skyParams, directionalLights, view,
				sceneDepth, sceneColor, cloudDebugMode, cloudAmbientShSrv, skyTransmittanceLut,
				ctx.state.cloudsHistory);
			graph.Blackboard().Set(kBbSceneColor, sceneColor); // 雲合成出力へ差し替え
		}
	}

	void RenderPipeline::AddTranslucentPass(FrameContext& ctx)
	{
		// PT 有効時はスキップ(PT が全経路を描く。ラスタの半透明を上乗せすると二重になる)。
		if (ctx.pathTracerActive || ctx.translucentPackets.empty())
		{
			return;
		}
		ctx.sceneColor = _translucentPass->AddPass(
			ctx.graph, ctx.sceneColor, ctx.sceneDepth, ctx.view, ctx.translucentPackets);
		ctx.graph.Blackboard().Set(kBbSceneColor, ctx.sceneColor);
	}

	void RenderPipeline::AddDebugSpherePasses(FrameContext& ctx)
	{
		RenderGraph& graph{ ctx.graph };
		const RenderScene* const scene{ ctx.scene };
		RenderView& view{ ctx.view };
		RGTextureHandle& sceneColor{ ctx.sceneColor };
		const RGTextureHandle sceneDepth{ ctx.sceneDepth };
		const bool pathTracerActive{ ctx.pathTracerActive };
		const bool skyLightReady{ ctx.skyLightReady };
		const uint32_t skyIrradianceShSrv{ ctx.skyIrradianceShSrv };
		const uint32_t prefilteredEnvSrv{ ctx.prefilteredEnvSrv };
		const uint32_t envBrdfLutSrv{ ctx.envBrdfLutSrv };

		// ---- プローブ格子のデバッグ球(r.GI.ShowProbes): 焼かれた SH がそのまま見える。 ----
		// HDR ラスタなので TAA より前(TAA/Bloom 出力は RTV 無し)。遮蔽は深度 SRV の手動比較。
		if (!pathTracerActive && GCVarGiShowProbes.Get() != 0 && scene != nullptr && _device.SupportsRayTracing())
		{
			sceneColor = _probeBakePass->AddDebugSpheresPass(graph, sceneColor, sceneDepth, view);
			graph.Blackboard().Set(kBbSceneColor, sceneColor);
		}

		// ---- ライティング参照スフィア(r.DebugLightingSpheres): カメラ前に IBL 応答の球を並べる。 ----
		// ※ TAA より前に置くこと: TAA/Bloom の出力はコンピュート出力(RenderTarget 用途なし=RTV 無し)なので
		//   ここでラスタのカラーターゲットにはできない(後段に置くと BeginRendering の RTV アサートで落ちる)。
		// IBL(プローブ優先・無ければスカイ)を Diffuse / Specular で可視化する HUD。球ごとに 1 draw。
		// IBL 参照球はスカイ IBL の応答を可視化する(ローカルプローブは位置依存になったため対象外)。
		const int32_t lightingSpheresMode{ GCVarDebugLightingSpheres.Get() };
		if (!pathTracerActive && lightingSpheresMode != 0 && scene != nullptr && skyLightReady)
		{
			// カメラ基底(viewToWorld の列)。translation=col3、右/上=col0/col1、前方=-col2(RH: forward=-Z)。
			const Matrix44f viewToWorld{ view.WorldToView().InverseFast() };
			float m[16];
			std::memcpy(m, &viewToWorld, sizeof(m));
			const Vector3f camPos{ m[12], m[13], m[14] };
			const Vector3f camRight{ m[0], m[1], m[2] };
			const Vector3f camUp{ m[4], m[5], m[6] };
			const Vector3f camForward{ -m[8], -m[9], -m[10] };

			// 球 1 個の記述(ワールド中心 + シェーディング種別)。execute ラムダ捕捉のため trivially-destructible に保つ
			// (RenderGraph の制約)ので std::array 固定長で運ぶ。
			struct DebugSphere { Vector3f center; float radius; uint32_t mode; float roughness; float metallic; };
			constexpr float kDist{ 3.0f };    // カメラ前方の距離(固定=画面上サイズ一定)
			constexpr float kRadius{ 0.4f };
			constexpr float kSpacing{ 1.0f }; // 横並び間隔
			constexpr float kRowY{ -0.7f };   // やや下
			constexpr uint32_t kMaxSpheres{ 6 };

			// モード別レイアウト(mode: 0=Diffuse, 1=Specular)。{mode, roughness, metallic}
			struct SphereSpec { uint32_t mode; float roughness; float metallic; };
			std::array<SphereSpec, kMaxSpheres> specs{};
			uint32_t count{ 0 };
			switch (lightingSpheresMode)
			{
			case 1: // 鏡面のみ
				specs[count++] = { 1u, 0.0f, 1.0f };
				break;
			case 2: // Diffuse + Specular(鏡面)
				specs[count++] = { 0u, 0.0f, 0.0f };
				specs[count++] = { 1u, 0.05f, 1.0f };
				break;
			default: // 3 以上: Diffuse + roughness グラデ列(金属)
				specs[count++] = { 0u, 0.0f, 0.0f };
				specs[count++] = { 1u, 0.0f, 1.0f };
				specs[count++] = { 1u, 0.25f, 1.0f };
				specs[count++] = { 1u, 0.5f, 1.0f };
				specs[count++] = { 1u, 0.75f, 1.0f };
				specs[count++] = { 1u, 1.0f, 1.0f };
				break;
			}

			std::array<DebugSphere, kMaxSpheres> spheres{};
			for (uint32_t i{ 0 }; i < count; ++i)
			{
				const float xOffset{ (static_cast<float>(i) - static_cast<float>(count - 1) * 0.5f) * kSpacing };
				const Vector3f center{ camPos + camForward * kDist + camRight * xOffset + camUp * kRowY };
				spheres[i] = { center, kRadius, specs[i].mode, specs[i].roughness, specs[i].metallic };
			}

			const uint32_t irradianceShSrv{ skyIrradianceShSrv };
			const uint32_t prefEnvSrv{ prefilteredEnvSrv };
			const uint32_t brdfLutSrv{ envBrdfLutSrv };
			const uint32_t mipCount{ SkyLightFeature::kPrefilteredMipCount };

			struct SpheresPassData { RGTextureHandle output{}; };
			const SpheresPassData& spherePass{ graph.AddRasterPass<SpheresPassData>(
				u8"DebugLightingSpheres",
				[&](RasterPassBuilder& builder, SpheresPassData& passData)
				{
					passData.output = builder.UseColorTarget(graph.CreateRTV(sceneColor), rhi::RenderTargetAction::Load_Store);
				},
				[device = &_device, pipeline = _debugLightingSpheresPipeline, viewConstantsVa = view.ViewConstants(),
					spheres, count, irradianceShSrv, prefEnvSrv, brdfLutSrv, mipCount](
					const RenderGraphRegistry&, const SpheresPassData&, rhi::CommandContext& commandContext)
				{
					commandContext.SetPipeline(pipeline);
					SetShaderConstants(commandContext, ShaderConstantSlot::View, viewConstantsVa); // b1: PerView(invViewProj/cameraWorldPos)
					for (uint32_t i{ 0 }; i < count; ++i)
					{
						const DebugSphere& s{ spheres[i] };
						shadergen::gDebugLightingSpheresCB constants{};
						constants.irradianceShIndex = irradianceShSrv;
						constants.prefilteredEnvIndex = prefEnvSrv;
						constants.envBrdfLutIndex = brdfLutSrv;
						constants.prefilteredMipCount = mipCount;
						constants.mode = s.mode;
						constants.roughness = s.roughness;
						constants.metallic = s.metallic;
						constants.sphereCenterRadius = Vector4f{ s.center.GetX(), s.center.GetY(), s.center.GetZ(), s.radius };
						UploadPassConstants(*device, commandContext, constants);
						commandContext.Draw(3, 1, 0, 0);
					}
				}) };
			sceneColor = spherePass.output;
		}
	}

	void RenderPipeline::AddTemporalPasses(FrameContext& ctx)
	{
		RenderGraph& graph{ ctx.graph };
		RenderView& view{ ctx.view };
		RGTextureHandle& sceneColor{ ctx.sceneColor };
		const RGTextureHandle sceneDepth{ ctx.sceneDepth };
		const bool pathTracerActive{ ctx.pathTracerActive };
		const Span<const DrawPacket> velocityPackets{ ctx.velocityPackets };
		MeshletVelocityDraw& meshletVelocityDraw{ ctx.meshletVelocityDraw };

		// ---- TAA(r.TAA): 雲合成後の HDR へ履歴を蓄積(トーンマップ前=線形色で蓄積が正道)。 ----
		// velocity は動的メッシュのみ描き、静的ピクセルは resolve 内のカメラ再投影がカバーする。
		// ジッタの注入と PerView(prevViewProj/jitter)は ViewportRenderer の責務(ここは消費のみ)。
		// パストレーサ有効時はスキップ(蓄積が AA を担う。IsTaaEnabled も false になりジッタ注入も止まる)。
		if (!pathTracerActive && GetAaMode() == AaMode::Taa)
		{
			const RGTextureHandle velocity{ _velocityPass->AddPass(graph, sceneDepth, velocityPackets, view,
				meshletVelocityDraw.capacity > 0 ? &meshletVelocityDraw : nullptr) };
			sceneColor = _taaPass->AddPass(graph, sceneColor, sceneDepth, velocity, view, ctx.state.taaHistory);
			graph.Blackboard().Set(kBbSceneColor, sceneColor); // TAA 履歴(蓄積結果)へ差し替え
		}

		// ---- Bloom(r.Bloom): TAA 後(テンポラルに安定した HDR)へ。トーンマップ前=線形色。 ----
		// 自動露出は bloom 合成後を計測する(strength≈4% の一様加算なので実害なし)。
		if (GCVarBloom.Get() != 0)
		{
			sceneColor = _bloomPass->AddPass(graph, sceneColor, view);
			graph.Blackboard().Set(kBbSceneColor, sceneColor); // bloom 合成出力へ差し替え
		}
	}

	RGTextureHandle RenderPipeline::TryAddDebugViewPass(FrameContext& ctx)
	{
		RenderGraph& graph{ ctx.graph };
		const RenderScene* const scene{ ctx.scene };
		RenderView& view{ ctx.view };
		const uint32_t width{ ctx.width };
		const uint32_t height{ ctx.height };
		MeshletScene* const meshletScene{ ctx.meshletScene };
		const GBufferOutput& gbuffer{ ctx.gbuffer };
		const RGTextureHandle sceneColor{ ctx.sceneColor };
		const RGTextureHandle sceneDepth{ ctx.sceneDepth };
		const RGTextureHandle ssaoTerm{ ctx.ssaoTerm };
		const uint32_t skyIrradianceShSrv{ ctx.skyIrradianceShSrv };
		const RGTextureHandle phase1HzbTexture{ ctx.phase1HzbTexture };
		const uint32_t phase1HzbMips{ ctx.phase1HzbMips };
		const RGTextureHandle visBufferTexture{ ctx.visBufferTexture };
		const MeshletCullOutputs& meshletCull{ ctx.meshletCull };

		// ---- バッファ可視化: 有効時は選択バッファの表示で置き換える。 ----
		// 寄与しないパス(ライティング/スカイ/トーンマップ等)は RenderGraph の参照カウントで自動カリングされる。
		// 表示の真実は **per-view** の ViewMode(ViewportContext 所有→view へ毎フレームコピー)ただ一つ。
		// 旧グローバル CVar r.DebugView は廃止済み(可視化値も ViewMode へ統合)なので、
		// どの viewport(メイン/プレビュー/サムネイル)も自分の設定にだけ従う。
		const int32_t debugViewValue{ DebugViewValueFromViewMode(view.Settings().viewMode) };
		if (debugViewValue > static_cast<int32_t>(DebugViewMode::None) && debugViewValue < static_cast<int32_t>(DebugViewMode::Count))
		{
			// 深度線形化用の near は射影行列(PerspectiveInfiniteReverseRh)の列3 z 成分(列優先: 要素14)。
			float viewToClipM[16];
			std::memcpy(viewToClipM, &view.ViewToClip(), sizeof(viewToClipM));
			const float nearPlane{ viewToClipM[14] };

			DebugViewInputs inputs{};
			inputs.albedo = gbuffer.baseColor;
			inputs.normal = gbuffer.normal;
			inputs.rm = gbuffer.rm;
			inputs.depth = sceneDepth;
			inputs.ssao = ssaoTerm;
			inputs.sceneColorHdr = sceneColor;
			// RT 検証(8-10)/アンビエント SH(11)用のグラフ外リソース。RT シーン未構築は invalid のまま
			// (シェーダが暗い赤で明示)。ambientSh は baked 差し替え後の最終値(=ライティングと同じもの)。
			if (scene != nullptr && scene->GetRayTracingScene().IsReady())
			{
				inputs.tlasSrv = scene->GetRayTracingScene().TlasSrv();
				inputs.shadeTableSrv = scene->GetRayTracingScene().ShadeTableSrv();
				inputs.shadeTableOffset = scene->GetRayTracingScene().ShadeTableOffsetBytes();
			}
			inputs.ambientShSrv = skyIrradianceShSrv;
			// Hi-Z モード(12)は深度ピラミッドを SPD で生成して可視化する。他モードでは生成しない
			//(= コストゼロ)。r.Hzb.Mip で表示レベルを選ぶ。
			if (debugViewValue == static_cast<int32_t>(DebugViewMode::Hzb))
			{
				// 二相化が走ったフレームは **相1 Hi-Z(hzb1)そのもの**を表示して中身を検証する
				// (相2 のオクルージョン入力。ここが garbage なら過剰カリングの直接の証拠)。それ以外は
				// シーン深度から新規生成(従来どおり)。
				if (phase1HzbTexture.IsValid())
				{
					inputs.hzb = phase1HzbTexture;
					inputs.hzbMip = static_cast<uint32_t>(
						std::clamp(GCVarHzbMip.Get(), 0, static_cast<int32_t>(phase1HzbMips) - 1));
				}
				else
				{
					const HzbResult hzb{ _hzbPass->AddPass(graph, sceneDepth, width, height) };
					inputs.hzb = hzb.texture;
					inputs.hzbMip = static_cast<uint32_t>(
						std::clamp(GCVarHzbMip.Get(), 0, static_cast<int32_t>(hzb.mipLevels) - 1));
				}
			}
			// メッシュレット可視化(13)。r.VisBuffer 0 や「メッシュレット対応インスタンス 0」のときは
			// 無効ハンドルのまま渡す(シェーダが暗いマゼンタで「経路に入っていない」ことを明示する)。
			inputs.visBuffer = visBufferTexture;
			inputs.meshletCounters = meshletCull.counters;
			inputs.meshletDispatchArgs = meshletCull.meshDispatchArgs;
			inputs.meshletVisibleList = meshletCull.visibleList;
			if (GCVarVisBufferOcclusionDebug.Get() != 0) { inputs.meshletOccludedFlags = meshletCull.occludedFlags; }
			inputs.meshletSlotClass = meshletCull.slotClass; // hybrid のときだけ有効(非 hybrid = 全 HW 色)
			inputs.overdraw = ctx.overdrawBuffer;           // Overdraw モードのときだけラスタが計上している
			if (meshletScene != nullptr && meshletScene->InstanceCount() > 0)
			{
				inputs.meshletInstancesSrv = meshletScene->InstancesSrv();
			}
			// 露出を掛けて表示するモード(HDR シーンカラー / アンビエント SH)は通常描画と同じ露出解決を使う
			// (自動露出ならヒストグラム+適応パスを積んで状態バッファを読む。他モードでは積まない = コストゼロ)。
			if (debugViewValue == static_cast<int32_t>(DebugViewMode::SceneColorHdr)
				|| debugViewValue == static_cast<int32_t>(DebugViewMode::AmbientSh))
			{
				inputs.autoExposureState = AddExposurePasses(ctx);
			}
			return _debugViewPass->AddPass(graph, inputs, width, height,
				static_cast<DebugViewMode>(debugViewValue), _tonemapPass->Settings().exposure, nearPlane, view);
		}

		return RGTextureHandle{}; // 可視化なし = 通常経路を続行
	}

	RGBufferHandle RenderPipeline::AddExposurePasses(FrameContext& ctx)
	{
		// ---- 露出: view の ExposureSettings が真実。Manual は自動露出パスを積まず固定 EV100、
		//      Auto はグローバル r.AutoExposure が全体スイッチ(無効時はマニュアル露出フォールバック)。 ----
		const ExposureSettings viewExposure{ ctx.view.Settings().exposure };
		const bool manualExposure{ viewExposure.mode == ExposureMode::Manual };
		if (manualExposure)
		{
			// EV100 → 線形露出。AutoExposurePass と同じ定式化(exposure = 1 / (1.2 · 2^EV100))。
			_tonemapPass->Settings().exposure = 1.0f / (1.2f * std::exp2(viewExposure.manualEV100));
			return RGBufferHandle{};
		}
		if (GCVarAutoExposure.Get() == 0)
		{
			return RGBufferHandle{};
		}
		_autoExposurePass->Settings().exposureCompensation = GCVarExposureCompensation.Get();
		return _autoExposurePass->AddPasses(ctx.graph, ctx.sceneColor, ctx.width, ctx.height, ctx.state.autoExposure);
	}

	RGTextureHandle RenderPipeline::AddOutputPasses(FrameContext& ctx)
	{
		RenderGraph& graph{ ctx.graph };
		RenderView& view{ ctx.view };
		const uint32_t width{ ctx.width };
		const uint32_t height{ ctx.height };
		const RGTextureHandle sceneColor{ ctx.sceneColor };
		const RGTextureHandle sceneDepth{ ctx.sceneDepth };
		const Span<const DrawPacket> selectionPackets{ ctx.selectionPackets };

		// ---- 露出(AddExposurePasses): Manual = 固定 EV100 / Auto = 自動露出パス + 状態バッファ。 ----
		const RGBufferHandle autoExposureState{ AddExposurePasses(ctx) };

		// ---- トーンマップ(GT + sRGB OETF): HDR → LDR。α に知覚 luma(FXAA 入力)。 ----
		RGTextureHandle ldrColor{ _tonemapPass->AddPass(graph, sceneColor, width, height, autoExposureState) };

		// ---- FXAA(r.Fxaa): LDR + α luma へ掛ける。グリッド等のエディタ描画は AA 後に乗せて鮮明に保つ。 ----
		if (GetAaMode() == AaMode::Fxaa)
		{
			ldrColor = _fxaaPass->AddPass(graph, ldrColor, width, height);
		}

		// ---- エディタ床グリッド: tonemap 後の LDR へ Y=0 平面のグリッドを深度テスト付きで
		//      合成する。HDR 段だと exposure×トーンマップで線が飽和するため、あえてここで乗せる。
		//      ON/OFF の真実は view 設定(showGrid)のみ(CVar は持たない)。 ----
		if (_gridPass != nullptr && view.Settings().showGrid)
		{
			ldrColor = _gridPass->AddPass(graph, ldrColor, sceneDepth, view);
		}

		// ---- エディタ開発アイコン(ライト/プローブ等のビルボード): LDR へ深度テスト付き(PS 手動)で
		//      合成する。ON/OFF の真実は view 設定(showEditorIcons)= OFF なら未収集で空 span。 ----
		if (_editorIconPass != nullptr)
		{
			ldrColor = _editorIconPass->AddPass(graph, ldrColor, sceneDepth, view, ctx.editorIconPackets);
		}

		// ---- メッシュ統計オーバーレイ: 表示中メッシュの TRI/VTX/UV を S2H で左上へ印字する。 ----
		// ON/OFF と値の真実は view 設定(showMeshStats + meshStats*)のみ(CVar は持たない)。
		if (_meshStatsPass != nullptr && view.Settings().showMeshStats)
		{
			ldrColor = _meshStatsPass->AddPass(graph, ldrColor,
				view.Settings().meshStatsTriangleCount, view.Settings().meshStatsVertexCount,
				view.Settings().meshStatsUvChannelCount);
		}

		// ---- デバッグ描画(DebugDrawQueue): ライン群を LDR へ乗せる。キューが空なら no-op。 ----
		// CVar は持たない(積まれた線分の有無がそのままトグル)。深度テストは線分ごとに PS で手動。
		// チャネル=シーン識別値(scene 固有の線分は自シーンのビューにだけ出る)。
		ldrColor = _debugDrawPass->AddPass(graph, ldrColor, sceneDepth, view,
			reinterpret_cast<uint64_t>(ctx.scene));

		// ---- 選択アウトライン(r.SelectionOutline): 選択メッシュの縁取りを LDR へ合成(ギズモの下)。 ----
		// HasSelection ゲートは mask 構築側(選択なし = SelectionMask リスト未収集 = 空 span で no-op)。
		if (_selectionOutlinePass != nullptr && GCVarSelectionOutline.Get() != 0)
		{
			ldrColor = _selectionOutlinePass->AddPass(graph, ldrColor, selectionPackets, view);
		}

		// ---- トランスフォームギズモ: Update(ホバー/ドラッグ解決)+ ハンドル描画を LDR の最前面へ。 ----
		// 表示は選択連動(EngineLoop が選択セット受信時に SetVisible/SetPosition)。
		if (_gizmoPass != nullptr)
		{
			ldrColor = _gizmoPass->AddPass(graph, ldrColor, view);
		}

		// ---- ワールド座標軸ナビ: カメラ回転に追従する ±XYZ の軸表示を右上の最前面へ。 ----
		// ON/OFF の真実は view 設定(showViewAxes)のみ(CVar は持たない)。
		if (_viewAxesPass != nullptr && view.Settings().showViewAxes)
		{
			ldrColor = _viewAxesPass->AddPass(graph, ldrColor, view);
		}

		// ---- 履歴バッファ検証(r.HistoryDebug): LDR へテンポラル蓄積を適用する(基盤の動作確認用)。 ----
		// mode 1 = 残像(prev が前フレームである証明)、mode 2 = 再投影蓄積(prevViewProj の証明)。
		const int32_t historyDebugMode{ GCVarHistoryDebug.Get() };
		if (historyDebugMode != 0)
		{
			ldrColor = _historyDebugPass->AddPass(graph, view, ldrColor, sceneDepth, historyDebugMode,
				ctx.state.historyDebugHistory);
		}

		return ldrColor;
	}

	RGTextureHandle RenderPipeline::AddReplacementOverlayPasses(FrameContext& ctx, RGTextureHandle ldrColor)
	{
		// 置き換え表示(バッファ可視化/ワイヤフレーム)にも選択・操作系のオーバーレイを乗せる
		// (どのモードでも「選択が見える・ギズモで操作できる・軸ナビで回せる」を保つ)。
		// 深度を読むオーバーレイ(グリッド/アイコン/デバッグ線)は積まない — 深度 SRV の Read が
		// 可視化モードの参照カウントカリング(表示に寄与しないパスの自動削除)を壊すため。
		RenderGraph& graph{ ctx.graph };
		RenderView& view{ ctx.view };
		if (_selectionOutlinePass != nullptr && GCVarSelectionOutline.Get() != 0)
		{
			ldrColor = _selectionOutlinePass->AddPass(graph, ldrColor, ctx.selectionPackets, view);
		}
		if (_gizmoPass != nullptr)
		{
			ldrColor = _gizmoPass->AddPass(graph, ldrColor, view);
		}
		if (_viewAxesPass != nullptr && view.Settings().showViewAxes)
		{
			ldrColor = _viewAxesPass->AddPass(graph, ldrColor, view);
		}
		if (_meshStatsPass != nullptr && view.Settings().showMeshStats)
		{
			ldrColor = _meshStatsPass->AddPass(graph, ldrColor,
				view.Settings().meshStatsTriangleCount, view.Settings().meshStatsVertexCount,
				view.Settings().meshStatsUvChannelCount);
		}
		return ldrColor;
	}

	// Deferred: G-Buffer(MeshFeature が MRT へ書く)→ フルスクリーンのライティングパスで合成する。
	// 実体は上のステージ関数列(積む順に呼ぶ)。ステージ間の受け渡しは FrameContext(上で定義)。
	RGTextureHandle RenderPipeline::Render(RenderGraph& graph, const RenderScene* scene, RenderView& view,
		RenderViewState& state)
	{
		const uint32_t width{ view.Width() };
		const uint32_t height{ view.Height() };

		// HDR シーンカラー(リニア)。ライティング/スカイはここへ書き、最終段のトーンマップで LDR 化する。
		// TODO: R11G11B10_Float(帯域=RGBA8)への切り替えを検証する(α不要か・暗部バンディング・プリエクスポージャ要否)。
		rhi::TextureDesc colorDesc{};
		colorDesc.width = width;
		colorDesc.height = height;
		colorDesc.format = kSceneColorHdrFormat; // 単一定義(半透明 forward PSO とターゲット契約を共有)
		colorDesc.usage = rhi::TextureUsage::RenderTarget | rhi::TextureUsage::ShaderResource;

		FrameContext ctx{
			.graph = graph,
			.scene = scene,
			.view = view,
			.state = state,
			// メッシュレット GPU シーン(シーン寿命 = RenderScene 所有)。scene 無しの view では使わない。
			.meshletScene = scene != nullptr ? &scene->GetMeshletScene() : nullptr,
			.width = width,
			.height = height,
			.viewportColor = graph.CreateTexture(u8"SceneColorHdr", colorDesc),
		};

		CollectDrawLists(ctx);
		// ワイヤフレーム表示(view の ViewMode): 全パイプラインを線描画 1 パスで置き換える
		// (collect は Wireframe リストのみ済み。以降のステージは積まない=最小コスト)。
		if (view.Settings().viewMode == ViewMode::Wireframe)
		{
			const WireframeOutput wireframe{ _wireframePass->AddPass(graph, ctx.wireframePackets, view) };
			// クリック選択(GPU ピッキング): ワイヤ表示は面ではなく**線そのもの**に当てる
			// (wireframeLines = ID ラインラスタ+自前深度+近傍探索。DCC のワイヤ選択と同じ)。
			// メッシュレット直引きは不要(ワイヤ収集は全インスタンス legacy 提出)。
			if (_pickingPass != nullptr)
			{
				_pickingPass->AddPasses(graph, ctx.pickingPackets, RGTextureHandle{}, view,
					RGTextureHandle{}, RGBufferHandle{}, 0, /*wireframeLines=*/true);
			}
			return AddReplacementOverlayPasses(ctx, wireframe.color);
		}
		AddGBufferPasses(ctx);                // VisBuffer 経路 or レガシー直描き
		AddDecalPasses(ctx);                  // G-Buffer デカール(SSAO/ライティングが読む前に書き換え)
		// シャドウは G-Buffer の**後**: 真 SDSM(r.Shadow.SDSM.Gpu)が今フレームのシーン深度を
		// その場でリダクション→フィットするため(遅延ゼロ)。シャドウ↔G-Buffer 間に依存は無い。
		AddShadowPasses(ctx);                 // CSM + ローカルライトシャドウ
		AddEnvironmentMaintenancePasses(ctx); // SDSM リダクション / 環境 BRDF LUT / ReflectionProbe キャプチャ
		AddSsaoPasses(ctx);
		AddSsrPasses(ctx);                    // Stochastic SSR(ライティングが反射の最上層として合成)
		AddPickingPasses(ctx);
		ResolveLightingInputs(ctx);           // IBL/ライト参照の解決(パスは積まない)
		UpdateRayTracingAndProbeVolume(ctx);  // BLAS/TLAS + gi.bakevolume
		AddLightingPass(ctx);                 // Clustered カリング + Deferred ライティング
		AddPathTracerOverride(ctx);           // r.PathTracer: シーンカラーを PT 結果へ差し替え
		AddSkyAndCloudPasses(ctx);
		AddTranslucentPass(ctx);              // 半透明 forward(スカイ/雲の後・TAA 前。TranslucencyPass.md)
		AddDebugSpherePasses(ctx);            // GI プローブ球 / ライティング参照球(HDR 段)
		AddTemporalPasses(ctx);               // TAA + Bloom
		if (ctx.ssrActive)
		{
			// 今フレームの最終 HDR(TAA/Bloom 後)を SSR の色履歴へ(翌フレームの反射ソース)。
			_ssrPass->AddSceneColorCapture(graph, ctx.sceneColor, width, height, ctx.state.ssrColorHistory);
		}
		if (const RGTextureHandle debugView{ TryAddDebugViewPass(ctx) }; debugView.IsValid())
		{
			// バッファ可視化(view の ViewMode): 選択バッファの表示で置き換え+選択/操作オーバーレイ。
			return AddReplacementOverlayPasses(ctx, debugView);
		}
		return AddOutputPasses(ctx);          // 露出/トーンマップ/FXAA + エディタオーバーレイ
	}

	// ReflectionProbe のキャプチャ: probePosition から 6 面(90° FoV・128²)のミニパイプライン
	// (G-Buffer + ライティングのみ。SSAO/スカイ合成/雲/ポストは省略)を実行し、面ごとに
	// プローブのソースキューブへ書き込む(遠平面はスカイキューブで補完)。最後に SH/プリフィルタを焼く。
	void RenderPipeline::AddReflectionProbeCapturePasses(RenderGraph& graph, const RenderScene* scene,
		const ReflectionProbeHandle probeHandle, const Vector3f& probePosition)
	{
		ReflectionProbeFeature& probe{ scene->GetReflectionProbeFeature() };
		const uint32_t kFaceSize{ probe.CubemapSize() }; // r.ReflectionProbe.Resolution(可変)

		RGTextureHandle sourceCube{ probe.BeginCapture(graph) };

		// キャプチャ内ライティングの入力(前フレームまでの安定状態を使う)。
		const SkyLightFeature& skyLight{ scene->GetSkyLightFeature() };
		const uint32_t skyCubeSrv{ skyLight.IsCaptured() ? skyLight.SourceCubemapSrv() : rhi::InvalidBindlessIndex };
		const bool skyReady{ skyLight.IsReadyForSampling() };
		const uint32_t captureShSrv{ skyReady ? skyLight.IrradianceShSrv() : rhi::InvalidBindlessIndex };
		const uint32_t capturePrefilteredSrv{ skyReady ? skyLight.PrefilteredCubemapSrv() : rhi::InvalidBindlessIndex };
		const uint32_t captureEnvBrdfSrv{ skyReady ? skyLight.EnvBrdfLutSrv() : rhi::InvalidBindlessIndex };
		const PointLightFeature* pointLights{ &scene->GetPointLightFeature() };
		const SpotLightFeature* spotLights{ &scene->GetSpotLightFeature() };
		const DirectionalLightFeature* directionalLights{ &scene->GetDirectionalLightFeature() };

		// 面ごとの視点基底。キューブ規約(CubeFaceDirection: +X,-X,+Y,-Y,+Z,-Z、v 下向き)と一致させる
		// (right × up = forward の右手直交。uAxis = right、vAxis = -up)。
		struct FaceBasis final
		{
			Vector3f right;
			Vector3f up;
			Vector3f forward;
		};
		static const FaceBasis kFaces[6]{
			{ { 0.0f, 0.0f, -1.0f }, { 0.0f, 1.0f, 0.0f }, { 1.0f, 0.0f, 0.0f } },   // +X
			{ { 0.0f, 0.0f, 1.0f },  { 0.0f, 1.0f, 0.0f }, { -1.0f, 0.0f, 0.0f } },  // -X
			{ { 1.0f, 0.0f, 0.0f },  { 0.0f, 0.0f, -1.0f }, { 0.0f, 1.0f, 0.0f } },  // +Y
			{ { 1.0f, 0.0f, 0.0f },  { 0.0f, 0.0f, 1.0f },  { 0.0f, -1.0f, 0.0f } }, // -Y
			{ { 1.0f, 0.0f, 0.0f },  { 0.0f, 1.0f, 0.0f },  { 0.0f, 0.0f, 1.0f } },  // +Z
			{ { -1.0f, 0.0f, 0.0f }, { 0.0f, 1.0f, 0.0f },  { 0.0f, 0.0f, -1.0f } }, // -Z
		};

		const Matrix44f viewToClip{ Matrix44f::PerspectiveInfiniteReverseRh(Math::HalfPi, 1.0f, 0.1f) };

		for (uint32_t face{ 0 }; face < 6; ++face)
		{
			const FaceBasis& basis{ kFaces[face] };

			// world→view(列優先・列ベクトル。行 = right/up/back、平行移動 = -dot(axis, eye))。
			const Vector3f back{ -basis.forward.GetX(), -basis.forward.GetY(), -basis.forward.GetZ() };
			const auto dot3 = [](const Vector3f& a, const Vector3f& b)
			{
				return a.GetX() * b.GetX() + a.GetY() * b.GetY() + a.GetZ() * b.GetZ();
			};
			float m[16]{};
			m[0] = basis.right.GetX(); m[4] = basis.right.GetY(); m[8] = basis.right.GetZ();  m[12] = -dot3(basis.right, probePosition);
			m[1] = basis.up.GetX();    m[5] = basis.up.GetY();    m[9] = basis.up.GetZ();     m[13] = -dot3(basis.up, probePosition);
			m[2] = back.GetX();        m[6] = back.GetY();        m[10] = back.GetZ();        m[14] = -dot3(back, probePosition);
			m[15] = 1.0f;
			Matrix44f worldToView{};
			std::memcpy(&worldToView, m, sizeof(m));

			RenderView faceView{};
			faceView.SetDimensions(kFaceSize, kFaceSize);
			faceView.SetViewTransforms(worldToView, viewToClip);

			// per-view 定数(transient)。テンポラル系は使わないので prev は現在値。
			shadergen::gViewParamsCB perView{};
			perView.viewProj = faceView.ViewProj();
			perView.invViewProj = faceView.ViewProj().InverseFast();
			std::memcpy(&perView.cameraWorldPos, &probePosition, sizeof(perView.cameraWorldPos));
			perView.prevViewProj = perView.viewProj;
			perView.prevInvViewProj = perView.invViewProj;
			perView.invViewProjUnjittered = perView.invViewProj; // ジッタなし view は同値
			perView.frameIndex = 0;
			const rhi::TransientAllocation viewConstants{ _device.AllocateTransient(sizeof(perView), 256) };
			std::memcpy(viewConstants.cpuAddress, &perView, sizeof(perView));
			faceView.SetViewConstants(viewConstants.gpuAddress);

			// collect(カリング無し)→ graph 所有メモリへコピー(faceView はループローカルで寿命が短い)。
			// faceView は既定マスク = GBuffer のみ(明示設定なしで従来動作)。
			for (IRenderFeature* feature : scene->Features())
			{
				feature->CollectDrawPackets(faceView);
			}
			faceView.SortDrawList(DrawListTags::GBuffer);
			const Span<const DrawPacket> collected{ faceView.GetDrawList(DrawListTags::GBuffer) };
			const Span<DrawPacket> packets{ graph.AllocateFrameArray<DrawPacket>(collected.size()) };
			if (!collected.empty())
			{
				std::memcpy(packets.data(), collected.data(), collected.size() * sizeof(DrawPacket));
			}

			// ---- 面の G-Buffer(トランジェント 128²)。 ----
			const auto makeFaceTexture = [&](const char8_t* name, rhi::TextureFormat format) -> RGTextureHandle
			{
				rhi::TextureDesc desc{};
				desc.width = kFaceSize;
				desc.height = kFaceSize;
				desc.format = format;
				desc.usage = rhi::TextureUsage::RenderTarget | rhi::TextureUsage::ShaderResource;
				return graph.CreateTexture(name, desc);
			};
			const RGTextureHandle faceBaseColor{ makeFaceTexture(u8"ProbeFaceBaseColor", kGBufferBaseColorFormat) };
			const RGTextureHandle faceNormal{ makeFaceTexture(u8"ProbeFaceNormal", kGBufferNormalFormat) };
			const RGTextureHandle faceRm{ makeFaceTexture(u8"ProbeFaceRoughnessMetallic", kGBufferRoughnessMetallicFormat) };
			const RGTextureHandle faceLit{ makeFaceTexture(u8"ProbeFaceLit", rhi::TextureFormat::R16G16B16A16_Float) };

			rhi::TextureDesc faceDepthDesc{};
			faceDepthDesc.width = kFaceSize;
			faceDepthDesc.height = kFaceSize;
			faceDepthDesc.format = kGBufferDepthFormat;
			faceDepthDesc.usage = rhi::TextureUsage::DepthStencil | rhi::TextureUsage::ShaderResource;
			faceDepthDesc.clearDepth = 0.0f;
			const RGTextureHandle faceDepth{ graph.CreateTexture(u8"ProbeFaceDepth", faceDepthDesc) };

			struct ProbeGBufferPassData
			{
				RGTextureHandle baseColor{};
				RGTextureHandle normal{};
				RGTextureHandle rm{};
				RGTextureHandle depth{};
				Span<const DrawPacket> packets{};
			};
			const ProbeGBufferPassData& faceGBuffer{ graph.AddRasterPass<ProbeGBufferPassData>(
				u8"ProbeFaceGBuffer",
				[&](RasterPassBuilder& builder, ProbeGBufferPassData& passData)
				{
					passData.baseColor = builder.UseColorTarget(graph.CreateRTV(faceBaseColor), rhi::RenderTargetAction::Clear_Store);
					passData.normal = builder.UseColorTarget(graph.CreateRTV(faceNormal), rhi::RenderTargetAction::Clear_Store);
					passData.rm = builder.UseColorTarget(graph.CreateRTV(faceRm), rhi::RenderTargetAction::Clear_Store);
					passData.depth = builder.UseDepthTarget(graph.CreateDSV(faceDepth), rhi::DepthStencilTargetAction::Clear_Store, 0.0f);
					passData.packets = Span<const DrawPacket>{ packets.data(), packets.size() };
				},
				[](const RenderGraphRegistry& /*registry*/, const ProbeGBufferPassData& passData, rhi::CommandContext& commandContext)
				{
					for (const DrawPacket& packet : passData.packets)
					{
						packet.Execute(commandContext);
					}
				}) };

			// ---- 面のライティング(SSAO 無し=無効 index。シェーダ側で遮蔽なし扱い)。 ----
			struct ProbeLightingPassData
			{
				RGTextureSRV baseColor{};
				RGTextureSRV normal{};
				RGTextureSRV rm{};
				RGTextureSRV depth{};
				RGTextureHandle output{};
			};
			const ProbeLightingPassData& faceLighting{ graph.AddRasterPass<ProbeLightingPassData>(
				u8"ProbeFaceLighting",
				[&](RasterPassBuilder& builder, ProbeLightingPassData& passData)
				{
					passData.baseColor = builder.Read(graph.CreateSRV(faceGBuffer.baseColor));
					passData.normal = builder.Read(graph.CreateSRV(faceGBuffer.normal));
					passData.rm = builder.Read(graph.CreateSRV(faceGBuffer.rm));
					passData.depth = builder.Read(graph.CreateSRV(faceGBuffer.depth));
					passData.output = builder.UseColorTarget(graph.CreateRTV(faceLit), rhi::RenderTargetAction::Clear_Store);
				},
				[device = &_device, lightingPipeline = _pipeline, pointLights, spotLights, directionalLights,
					viewConstantsVa = viewConstants.gpuAddress, captureShSrv, capturePrefilteredSrv, captureEnvBrdfSrv](
					const RenderGraphRegistry& registry, const ProbeLightingPassData& passData, rhi::CommandContext& commandContext)
				{
					shadergen::gLightingConstantsCB constants{};
					constants.baseColorIndex = registry.GetSrvIndex(passData.baseColor);
					constants.normalIndex = registry.GetSrvIndex(passData.normal);
					constants.rmIndex = registry.GetSrvIndex(passData.rm);
					constants.depthIndex = registry.GetSrvIndex(passData.depth);
					constants.ssaoIndex = rhi::InvalidBindlessIndex;
					constants.directionalLightBufferIndex = directionalLights->BufferSrv();
					constants.directionalLightCount = directionalLights->LightCount();
					constants.pointLightBufferIndex = pointLights->BufferSrv();
					constants.pointLightCount = pointLights->LightCount();
					constants.spotLightBufferIndex = spotLights->BufferSrv();
					constants.spotLightCount = spotLights->LightCount();
					constants.skyIrradianceShIndex = captureShSrv;
					constants.prefilteredEnvIndex = capturePrefilteredSrv;
					constants.envBrdfLutIndex = captureEnvBrdfSrv;
					constants.prefilteredMipCount = SkyLightFeature::kPrefilteredMipCount;
					// キャプチャ内ライティングはローカルプローブ/SSR を見ない(自己参照とスクリーン依存を避ける)。
					constants.reflectionProbeBufferIndex = rhi::InvalidBindlessIndex;
					constants.reflectionProbeCount = 0;
					constants.ssrReflectionIndex = rhi::InvalidBindlessIndex;
					commandContext.SetPipeline(lightingPipeline);
					SetShaderConstants(commandContext, ShaderConstantSlot::View, viewConstantsVa);
					UploadPassConstants(*device, commandContext, constants);
					commandContext.Draw(3, 1, 0, 0);
				}) };

			// ---- 面をプローブキューブへ(遠平面はスカイ補完)。 ----
			sourceCube = probe.AddFaceCopyPass(graph, face, faceLighting.output, faceGBuffer.depth, skyCubeSrv, sourceCube);
		}

		probe.FinishCapture(graph, sourceCube, probeHandle);
	}

	void RenderPipeline::AddSkyAtmospherePasses(RenderGraph& graph, const SkyAtmosphereFeature& sky,
		const DirectionalLightFeature* directionalLights, SkyLightFeature* skyLight, RenderView& view)
	{
		// 入出力は Blackboard 経由(SceneColor を読み、スカイ合成後のハンドルへ更新する)。
		const RGTextureHandle sceneDepth{ graph.Blackboard().Get<RGTextureHandle>(kBbSceneDepth) };
		const RGTextureHandle sceneColor{ graph.Blackboard().Get<RGTextureHandle>(kBbSceneColor) };

		const SkyAtmosphereParams& params{ sky.Parameters() };

		// ---- GPU 定数(SkyAtmosphereCommon.slang の SkyAtmosphereConstants の生成ミラー)を組み立てる。
		//      各パスの execute で XxxPassConstants(b2)へネストして upload する。 ----
		shadergen::SkyAtmosphereConstants atmosphere{};

		// world(Y-up・任意単位)→ スカイ空間(惑星中心原点・Z-up・km)。
		// X+90° 回転(Y_w→Z_sky, Z_w→-Y_sky)+ 一様スケール km + Z 平行移動(world Y=0 が地表)。
		const float km{ params.kilometersPerWorldUnit };
		const Matrix44f skyFromWorld{ Matrix44f::FromScaleRotationTranslation(
			Vector3f{ km, km, km },
			Quaternion::FromRotationX(0.5f * Math::Pi),
			Vector3f{ 0.0f, 0.0f, params.bottomRadiusKm }) };
		const Matrix44f skyInvViewProj{ skyFromWorld * view.ViewProj().InverseFast() };
		// 列 0..3 は連続配置(.g.h の offsetof static_assert が保証)なので行列を丸ごと memcpy できる。
		static_assert(sizeof(Matrix44f) == 4 * sizeof(Vector4f));
		std::memcpy(&atmosphere.skyInvViewProjCol0, &skyInvViewProj, sizeof(Matrix44f));

		// カメラ位置は view 行列の逆の平行移動列(列優先: 要素 12..14)から取り、スカイ空間へ変換する。
		const Matrix44f worldFromView{ view.WorldToView().InverseFast() };
		float worldFromViewM[16];
		std::memcpy(worldFromViewM, &worldFromView, sizeof(worldFromViewM));
		atmosphere.cameraPosKm = Vector3f{
			worldFromViewM[12] * km,
			-worldFromViewM[14] * km,
			worldFromViewM[13] * km + params.bottomRadiusKm };

		// 太陽方向とイルミナンス。既定はシーン先頭の DirectionalLight に連動する(方向 = 進行方向の逆、
		// イルミナンス = 色 × 強度)。シーンライティングと空が1つのノブで整合する。
		// ライトが無い/連動オフならコンポーネント由来の値を使う。
		float sunWorld[3]{ params.sunDirection[0], params.sunDirection[1], params.sunDirection[2] };
		float sunIlluminance[3]{ params.sunIlluminance[0], params.sunIlluminance[1], params.sunIlluminance[2] };
		if (params.useDirectionalLightAsSun && directionalLights != nullptr)
		{
			GpuDirectionalLight light{};
			if (directionalLights->TryGetFirstLight(light))
			{
				sunWorld[0] = -light.direction[0];
				sunWorld[1] = -light.direction[1];
				sunWorld[2] = -light.direction[2];
				sunIlluminance[0] = light.color[0] * light.intensity;
				sunIlluminance[1] = light.color[1] * light.intensity;
				sunIlluminance[2] = light.color[2] * light.intensity;
			}
		}
		// スカイ空間へは回転のみ適用する(長さは binder/ライト側で正規化済み)。
		atmosphere.sunDirection = Vector3f{ sunWorld[0], -sunWorld[2], sunWorld[1] };

		const auto toVector3 = [](const float (&v)[3]) { return Vector3f{ v[0], v[1], v[2] }; };
		atmosphere.rayleighScattering = toVector3(params.rayleighScattering);
		atmosphere.mieScattering = toVector3(params.mieScattering);
		atmosphere.mieExtinction = toVector3(params.mieExtinction);
		float mieAbsorption[3];
		for (int i{ 0 }; i < 3; ++i)
		{
			const float absorption{ params.mieExtinction[i] - params.mieScattering[i] };
			mieAbsorption[i] = absorption > 0.0f ? absorption : 0.0f;
		}
		atmosphere.mieAbsorption = toVector3(mieAbsorption);
		atmosphere.absorptionExtinction = toVector3(params.absorptionExtinction);
		atmosphere.groundAlbedo = toVector3(params.groundAlbedo);
		atmosphere.sunIlluminance = toVector3(sunIlluminance);

		atmosphere.rayleighDensityExpScale = -1.0f / params.rayleighScaleHeightKm;
		atmosphere.mieDensityExpScale = -1.0f / params.mieScaleHeightKm;
		atmosphere.miePhaseG = params.miePhaseG;
		atmosphere.bottomRadiusKm = params.bottomRadiusKm;
		atmosphere.topRadiusKm = params.topRadiusKm;
		atmosphere.multipleScatteringFactor = params.multipleScatteringFactor;

		// オゾン層の 2 区間線形密度(地球: 高度 25km まで線形増加 → 以降線形減少。Bruneton の layer 定義)。
		atmosphere.absorptionDensity0LayerWidth = 25.0f;
		atmosphere.absorptionDensity0ConstantTerm = -2.0f / 3.0f;
		atmosphere.absorptionDensity0LinearTerm = 1.0f / 15.0f;
		atmosphere.absorptionDensity1ConstantTerm = 8.0f / 3.0f;
		atmosphere.absorptionDensity1LinearTerm = -1.0f / 15.0f;

		atmosphere.rayMarchMinMaxSpp = Vector2f{ params.rayMarchMinSpp, params.rayMarchMaxSpp };
		atmosphere.screenResolution = Vector2f{ static_cast<float>(view.Width()), static_cast<float>(view.Height()) };
		atmosphere.transmittanceLutSize = Vector2f{
			static_cast<float>(SkyAtmosphereFeature::kTransmittanceLutWidth),
			static_cast<float>(SkyAtmosphereFeature::kTransmittanceLutHeight) };
		atmosphere.skyViewLutSize = Vector2f{
			static_cast<float>(SkyAtmosphereFeature::kSkyViewLutWidth),
			static_cast<float>(SkyAtmosphereFeature::kSkyViewLutHeight) };
		atmosphere.multiScatteringLutRes = static_cast<float>(SkyAtmosphereFeature::kMultiScatteringLutRes);

		// ---- LUT(トランジェント・毎フレーム再生成)。すべて RGBA16F、CS 書き込み → 後段で SRV。 ----
		const auto makeLut = [&](const char8_t* name, uint32_t width, uint32_t height) -> RGTextureHandle
		{
			rhi::TextureDesc desc{};
			desc.width = width;
			desc.height = height;
			desc.format = rhi::TextureFormat::R16G16B16A16_Float;
			desc.usage = rhi::TextureUsage::UnorderedAccess | rhi::TextureUsage::ShaderResource;
			return graph.CreateTexture(name, desc);
		};
		const RGTextureHandle transmittanceLut{ makeLut(u8"SkyTransmittanceLut",
			SkyAtmosphereFeature::kTransmittanceLutWidth, SkyAtmosphereFeature::kTransmittanceLutHeight) };
		const RGTextureHandle multiScatteringLut{ makeLut(u8"SkyMultiScatteringLut",
			SkyAtmosphereFeature::kMultiScatteringLutRes, SkyAtmosphereFeature::kMultiScatteringLutRes) };
		const RGTextureHandle skyViewLut{ makeLut(u8"SkyViewLut",
			SkyAtmosphereFeature::kSkyViewLutWidth, SkyAtmosphereFeature::kSkyViewLutHeight) };

		rhi::TextureDesc apDesc{};
		apDesc.width = SkyAtmosphereFeature::kAerialPerspectiveResolution;
		apDesc.height = SkyAtmosphereFeature::kAerialPerspectiveResolution;
		apDesc.depthOrArraySize = static_cast<uint16_t>(SkyAtmosphereFeature::kAerialPerspectiveResolution);
		apDesc.dimension = rhi::TextureDimension::Texture3D;
		apDesc.format = rhi::TextureFormat::R16G16B16A16_Float;
		apDesc.usage = rhi::TextureUsage::UnorderedAccess | rhi::TextureUsage::ShaderResource;
		const RGTextureHandle aerialPerspectiveLut{ graph.CreateTexture(u8"SkyAerialPerspectiveLut", apDesc) };

		struct SkyLutPassData
		{
			RGTextureUAV output{};
			RGTextureSRV transmittance{};
			RGTextureSRV multiScattering{};
		};

		// ---- 透過率 LUT(8x8 スレッドグループ)。 ----
		(void)graph.AddComputePass<SkyLutPassData>(
			u8"SkyTransmittanceLut",
			[&](ComputePassBuilder& builder, SkyLutPassData& passData)
			{
				passData.output = builder.Write(graph.CreateUAV(transmittanceLut));
			},
			[device = &_device, pipeline = sky.TransmittanceLutPipeline(), atmosphere](
				const RenderGraphRegistry& registry, const SkyLutPassData& passData, rhi::CommandContext& commandContext)
			{
				// パス定数(b2)。SkyTransmittanceLut.slang の SkyTransmittanceLutPassConstants の生成ミラー。
				shadergen::gSkyTransmittanceConstantsCB constants{};
				constants.atmosphere = atmosphere;
				constants.outputUavIndex = registry.GetUavIndex(passData.output);
				commandContext.SetPipeline(pipeline);
				UploadPassConstants(*device, commandContext, constants);
				commandContext.Dispatch(
					(SkyAtmosphereFeature::kTransmittanceLutWidth + 7) / 8,
					(SkyAtmosphereFeature::kTransmittanceLutHeight + 7) / 8, 1);
			});

		// ---- 多重散乱 LUT(1 テクセル = 1 グループ、Z 64 方向を groupshared で合算)。 ----
		(void)graph.AddComputePass<SkyLutPassData>(
			u8"SkyMultiScatteringLut",
			[&](ComputePassBuilder& builder, SkyLutPassData& passData)
			{
				passData.transmittance = builder.Read(graph.CreateSRV(transmittanceLut));
				passData.output = builder.Write(graph.CreateUAV(multiScatteringLut));
			},
			[device = &_device, pipeline = sky.MultiScatteringLutPipeline(), atmosphere](
				const RenderGraphRegistry& registry, const SkyLutPassData& passData, rhi::CommandContext& commandContext)
			{
				// パス定数(b2)。SkyMultiScatteringLut.slang の SkyMultiScatteringLutPassConstants の生成ミラー。
				shadergen::gSkyMultiScatteringConstantsCB constants{};
				constants.atmosphere = atmosphere;
				constants.transmittanceLutIndex = registry.GetSrvIndex(passData.transmittance);
				constants.outputUavIndex = registry.GetUavIndex(passData.output);
				commandContext.SetPipeline(pipeline);
				UploadPassConstants(*device, commandContext, constants);
				commandContext.Dispatch(
					SkyAtmosphereFeature::kMultiScatteringLutRes,
					SkyAtmosphereFeature::kMultiScatteringLutRes, 1);
			});

		// ---- SkyView LUT(8x8 スレッドグループ)。 ----
		(void)graph.AddComputePass<SkyLutPassData>(
			u8"SkyViewLut",
			[&](ComputePassBuilder& builder, SkyLutPassData& passData)
			{
				passData.transmittance = builder.Read(graph.CreateSRV(transmittanceLut));
				passData.multiScattering = builder.Read(graph.CreateSRV(multiScatteringLut));
				passData.output = builder.Write(graph.CreateUAV(skyViewLut));
			},
			[device = &_device, pipeline = sky.SkyViewLutPipeline(), atmosphere](
				const RenderGraphRegistry& registry, const SkyLutPassData& passData, rhi::CommandContext& commandContext)
			{
				// パス定数(b2)。SkyViewLut.slang の SkyViewLutPassConstants の生成ミラー。
				shadergen::gSkyViewConstantsCB constants{};
				constants.atmosphere = atmosphere;
				constants.transmittanceLutIndex = registry.GetSrvIndex(passData.transmittance);
				constants.multiScatteringLutIndex = registry.GetSrvIndex(passData.multiScattering);
				constants.outputUavIndex = registry.GetUavIndex(passData.output);
				commandContext.SetPipeline(pipeline);
				UploadPassConstants(*device, commandContext, constants);
				commandContext.Dispatch(
					(SkyAtmosphereFeature::kSkyViewLutWidth + 7) / 8,
					(SkyAtmosphereFeature::kSkyViewLutHeight + 7) / 8, 1);
			});

		// ---- Procedural SkyLight: SkyView LUT からキューブへ展開して IBL(SH9/プリフィルタ)を毎フレーム焼く。
		//      太陽方向・大気変化に自動追従。 ----
		if (skyLight != nullptr)
		{
			skyLight->CaptureFromSkyView(graph, skyViewLut,
				Span<const std::byte>{ reinterpret_cast<const std::byte*>(&atmosphere), sizeof(atmosphere) });
		}

		// ---- エアリアルパースペクティブ 3D LUT(4x4x4 スレッドグループ、32^3)。 ----
		(void)graph.AddComputePass<SkyLutPassData>(
			u8"SkyAerialPerspectiveLut",
			[&](ComputePassBuilder& builder, SkyLutPassData& passData)
			{
				passData.transmittance = builder.Read(graph.CreateSRV(transmittanceLut));
				passData.multiScattering = builder.Read(graph.CreateSRV(multiScatteringLut));
				passData.output = builder.Write(graph.CreateUAV(aerialPerspectiveLut));
			},
			[device = &_device, pipeline = sky.AerialPerspectiveLutPipeline(), atmosphere](
				const RenderGraphRegistry& registry, const SkyLutPassData& passData, rhi::CommandContext& commandContext)
			{
				// パス定数(b2)。SkyAerialPerspectiveLut.slang の SkyAerialPerspectiveLutPassConstants の生成ミラー。
				shadergen::gSkyAerialPerspectiveConstantsCB constants{};
				constants.atmosphere = atmosphere;
				constants.transmittanceLutIndex = registry.GetSrvIndex(passData.transmittance);
				constants.multiScatteringLutIndex = registry.GetSrvIndex(passData.multiScattering);
				constants.outputUavIndex = registry.GetUavIndex(passData.output);
				commandContext.SetPipeline(pipeline);
				UploadPassConstants(*device, commandContext, constants);
				constexpr uint32_t groups{ SkyAtmosphereFeature::kAerialPerspectiveResolution / 4 };
				commandContext.Dispatch(groups, groups, groups);
			});

		// ---- スカイ合成: 深度 + LUT 群を読み、lit color へ premultiplied alpha でブレンドする。 ----
		uint32_t skyFlags{ 0 };
		if (params.fastSky) { skyFlags |= kSkyFlagFastSky; }
		if (params.fastAerialPerspective) { skyFlags |= kSkyFlagFastAerialPerspective; }
		if (params.renderSunDisk) { skyFlags |= kSkyFlagRenderSunDisk; }

		struct SkyRayMarchPassData
		{
			RGTextureSRV transmittance{};
			RGTextureSRV multiScattering{};
			RGTextureSRV skyView{};
			RGTextureSRV aerialPerspective{};
			RGTextureSRV depth{};
			RGTextureHandle output{};
		};
		const SkyRayMarchPassData& skyPass{ graph.AddRasterPass<SkyRayMarchPassData>(
			u8"SkyRayMarching",
			[&](RasterPassBuilder& builder, SkyRayMarchPassData& passData)
			{
				passData.transmittance = builder.Read(graph.CreateSRV(transmittanceLut));
				passData.multiScattering = builder.Read(graph.CreateSRV(multiScatteringLut));
				passData.skyView = builder.Read(graph.CreateSRV(skyViewLut));
				passData.aerialPerspective = builder.Read(graph.CreateSRV(aerialPerspectiveLut));
				passData.depth = builder.Read(graph.CreateSRV(sceneDepth));
				passData.output = builder.UseColorTarget(graph.CreateRTV(sceneColor), rhi::RenderTargetAction::Load_Store);
			},
			[device = &_device, pipeline = sky.RayMarchingPipeline(), atmosphere, skyFlags](
				const RenderGraphRegistry& registry, const SkyRayMarchPassData& passData, rhi::CommandContext& commandContext)
			{
				// パス定数(b2)。SkyRayMarching.slang の SkyRayMarchingPassConstants の生成ミラー。
				shadergen::gSkyRayMarchingConstantsCB constants{};
				constants.atmosphere = atmosphere;
				constants.transmittanceLutIndex = registry.GetSrvIndex(passData.transmittance);
				constants.multiScatteringLutIndex = registry.GetSrvIndex(passData.multiScattering);
				constants.skyViewLutIndex = registry.GetSrvIndex(passData.skyView);
				constants.aerialPerspectiveLutIndex = registry.GetSrvIndex(passData.aerialPerspective);
				constants.depthTextureIndex = registry.GetSrvIndex(passData.depth);
				constants.flags = skyFlags;
				commandContext.SetPipeline(pipeline);
				UploadPassConstants(*device, commandContext, constants);
				commandContext.Draw(3, 1, 0, 0); // フルスクリーン三角形
			}) };

		graph.Blackboard().Set(kBbSceneColor, skyPass.output); // スカイ合成出力へ差し替え
		graph.Blackboard().Set(kBbSkyTransmittanceLut, transmittanceLut); // 雲パスが太陽色の減衰に読む
	}
}
