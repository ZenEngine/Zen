#pragma once
#include <ZnCore/Math/Matrix44.h>
// パイプライン共通(組み込みステージが共有する CVar・純関数ヘルパ・ライティング定数の充填)。
// RenderPipeline.md §3。ここに置くのは「複数ステージが読む」ものだけ(1 ステージ専用の CVar は各 .cpp)。
#include <ZnRenderer/Pipeline/RenderFrame.h>
#include "InternalProducts.h"
#include <ZnRenderCore/RenderViewSettings.h>
#include <ZnRhi/RhiTypes.h>
#include <ZnCore/Console/Console.h>
#include <ZnCore/Math/Vector3.h>
#include <Passes/DeferredLighting.PsDeferredLighting.g.h> // gLightingConstantsCB(ライティング/フォグ/水/プローブが共有)
#include "../Shadow/CascadedShadowRenderer.h" // ShadowOutput::kCascadeCount
#include "../Shadow/LocalShadowRenderer.h"    // LocalShadowOutput::kMaxShadowedSpots / kPointFaces
#include <cstdint>

namespace zen
{
	class GiProbeVolume;
	class RenderView;

	namespace shadergen = generated::targets::windows_dx12;

	// ---- 共有 CVar(定義は PipelineCommon.cpp)----
	extern CVarInt GCVarHzbMip;
	extern CVarInt GCVarAutoExposure;
	extern CVarFloat GCVarExposureCompensation;
	extern CVarInt GCVarSkyLight;
	extern CVarInt GCVarSsaoQuality;
	extern CVarInt GCVarSsaoAsync;
	extern CVarInt GCVarSsr;
	extern CVarInt GCVarReflectionsMode; // r.Reflections.Mode(ReflectionsNode.cpp。SsrNode が 0 以外で退く)
	extern CVarInt GCVarDecal;
	extern CVarInt GCVarSss;
	extern CVarInt GCVarSpecularAa;
	extern CVarFloat GCVarSpecularAaStrength;
	extern CVarInt GCVarShadow;
	extern CVarInt GCVarShadowMeshlet;
	extern CVarFloat GCVarShadowMeshletLodError;
	extern CVarFloat GCVarShadowMeshletLodErrorMasked;
	extern CVarInt GCVarShadowMeshletAsync;
	extern CVarInt GCVarShadowMeshletOcclusion;
	extern CVarInt GCVarShadowMeshletOcclusionForwardReceivers;
	extern CVarInt GCVarShadowMeshletOcclusionReceiverReach;
	extern CVarInt GCVarMeshletHierarchyCull;
	extern CVarInt GCVarMeshletHierarchyCullOcclusion;
	extern CVarInt GCVarShadowMeshletHierarchyOcclusion;
	extern CVarInt GCVarShadowMeshletOcclusionReceiverSlices;
	extern CVarInt GCVarShadowMeshletUnorderedSlots;
	extern CVarInt GCVarShadowMeshletSwRaster;
	extern CVarInt GCVarShadowMeshletSwRasterWavePack;
	extern CVarInt GCVarShadowMeshletSwRasterScanline;
	extern CVarFloat GCVarShadowMeshletSwPixelThreshold;
	extern CVarFloat GCVarShadowMeshletMinContribution;
	extern CVarInt GCVarVisBuffer;
	extern CVarFloat GCVarVisBufferLodError;
	extern CVarInt GCVarVisBufferOcclusion;
	extern CVarInt GCVarVisBufferOcclusionDebug;
	extern CVarInt GCVarVisBufferOcclusionTwoPhase;
	extern CVarInt GCVarVisBufferOcclusionMinTexels;
	extern CVarInt GCVarShadowMeshletOcclusionMinTexels;
	extern CVarInt GCVarVisBufferClusterLod;
	extern CVarInt GCVarVisBufferSwRaster;
	extern CVarInt GCVarVisBufferSwRasterWavePack;
	extern CVarInt GCVarVisBufferSwRasterScanline;
	extern CVarFloat GCVarVisBufferSwPixelThreshold;
	extern CVarInt GCVarBloom;
	extern CVarInt GCVarBloomAsync;
	extern CVarInt GCVarLocalExposure;
	extern CVarInt GCVarLocalExposureDebugView;
	extern CVarInt GCVarDof;
	extern CVarFloat GCVarDofFocusDistance;
	extern CVarFloat GCVarDofFStop;
	extern CVarFloat GCVarDofFocalLength;
	extern CVarInt GCVarDofDebugView;
	extern CVarInt GCVarDofTemporal;
	extern CVarInt GCVarDofScatter;
	extern CVarInt GCVarMotionBlur;
	extern CVarFloat GCVarMotionBlurShutter;
	extern CVarInt GCVarMotionBlurDebugView;
	extern CVarInt GCVarOcean;
	extern CVarInt GCVarRiver;
	extern CVarInt GCVarRiverFlowBake;
	extern CVarInt GCVarRiverDebugView;
	extern CVarInt GCVarRiverProfileDisable;
	extern CVarInt GCVarOceanResolution;
	extern CVarInt GCVarOceanDebugView;
	extern CVarInt GCVarOceanForward;
	extern CVarInt GCVarOceanQuality;
	extern CVarInt GCVarOceanHiZ;
	extern CVarInt GCVarOceanReflection;
	extern CVarInt GCVarOceanAerialPerspective;
	extern CVarFloat GCVarOceanMeshPixelsPerQuad;
	extern CVarInt GCVarOceanSkirt;
	extern CVarInt GCVarOceanProfileDisable;
	extern CVarFloat GCVarShadowDistance;
	extern CVarInt GCVarShadowFar;
	extern CVarFloat GCVarShadowFarDistance;
	extern CVarFloat GCVarShadowFarNormalBias;
	extern CVarFloat GCVarShadowFarReceiverHeight;
	extern CVarFloat GCVarShadowFarCasterReach;
	extern CVarInt GCVarShadowVisualize;
	extern CVarInt GCVarShadowSdsm;
	extern CVarInt GCVarShadowSdsmGpu;
	extern CVarInt GCVarShadowCache;
	extern CVarInt GCVarShadowCacheForceRebuild;
	extern CVarInt GCVarShadowCacheInvalidate;
	extern CVarInt GCVarShadowCacheSettleFrames;
	extern CVarInt GCVarShadowCacheDebugSkipStaticRedraw;
	extern CVarInt GCVarShadowMaskedTailMips;
	extern CVarInt GCVarDebugLightingSpheres;
	extern CVarInt GCVarDebugInjectNaN;
	extern CVarInt GCVarAA;
	extern CVarInt GCVarPathTracer;
	extern CVarInt GCVarPathTracerBounces;
	extern CVarFloat GCVarPathTracerClamp;
	extern CVarInt GCVarHistoryDebug;
	extern CVarInt GCVarCloudForceScene;
	extern CVarInt GCVarVolumetricFog;
	extern CVarInt GCVarFogDebugView;
	extern CVarInt GCVarVolumetricClouds;
	extern CVarInt GCVarClusteredLighting;
	extern CVarInt GCVarSelectionOutline;
	extern CVarInt GCVarGiShowProbes;

	/** 任意成果の読み(不在は既定値=「その機能 Off」)。 */
	template<class Tag>
	[[nodiscard]] typename Tag::Type OptionalProduct(const RenderFrame& ctx)
	{
		const typename Tag::Type* value{ ctx.TryRead<Tag>() };
		return value != nullptr ? *value : typename Tag::Type{};
	}

	/**
	* アンチエイリアシングのモード(単一ノブ r.AA)。
	* External = 外部のテンポラルアップスケーラ(XeSS/FSR 等のプラグインノード)が AA を担う: 標準 TAA は走らず、
	* velocity は集め、ジッタは ITemporalJitterProvider(そのノード)が決める。
	*/
	enum class AaMode : int32_t
	{
		Off = 0,
		Taa = 1,
		Fxaa = 2,
		External = 3,
	};
	[[nodiscard]] AaMode GetAaMode();

	/**
	* この view で実際に走る AA モード。グローバル r.AA(エンジン全体の選択)と view の
	* ShowFlags::AntiAliasing の AND: フラグを落とした viewport は Off に縮退し、TAA/FXAA/外部
	* アップスケーラもジッタ注入も走らない(ジッタだけ残ると平均化されず ±0.5px の振動が見える)。
	*/
	[[nodiscard]] AaMode EffectiveAaMode(const RenderViewSettings& settings);

	/** RenderView からの糖衣(呼び出し側の view.Settings() を省く)。 */
	[[nodiscard]] AaMode EffectiveAaMode(const RenderView& view);
	/** テンポラル蓄積(TAA または外部アップスケーラ)が velocity を要るモードか。 */
	[[nodiscard]] inline bool IsTemporalVelocityWanted(const AaMode mode) noexcept
	{
		return mode == AaMode::Taa || mode == AaMode::External;
	}

	/**
	* ノイズの時間位相(SSAO / 肌 SSS の IGN。0..63)。テンポラル蓄積が平均してくれるフレームだけ回し、それ以外は 0 に
	* 固定する(蓄積無しで回すと毎フレームちらつく。固定なら静的なディザ)。
	* - Taa: 標準 TAA が蓄積する。
	* - External: 外部アップスケーラが蓄積する。ただし初期化に失敗した provider はジッタも蓄積も止めるので、
	*   view が「このフレームは蓄積が走る」と言っているとき(RenderView::TemporalAccumulationActive)だけ回す。
	*/
	[[nodiscard]] uint32_t TemporalNoiseIndex(const RenderView& view);

	/**
	* そのビューのそのフレームで時間方向の蓄積が走るか(TemporalNoiseIndex が位相を回すのと同じ条件)。
	* 乱数を使う手法が「収束させる段がある」前提に立てるかの判定(肌 SSS の方式の選択)。
	*/
	[[nodiscard]] bool TemporalAccumulationRuns(const RenderView& view);

	/** TemporalNoiseIndex の判定部分(view を作らずに確かめられる純関数)。 */
	[[nodiscard]] inline uint32_t TemporalNoiseIndexFor(const AaMode mode, const bool accumulationActive, const uint64_t frameIndex) noexcept
	{
		const bool accumulates{ mode == AaMode::Taa || (mode == AaMode::External && accumulationActive) };
		return accumulates ? static_cast<uint32_t>(frameIndex % 64) : 0u;
	}

	/**
	* 幾何スペキュラ AA の強度(0 = 無効)。G-Buffer を書く 2 経路(ラスタの MeshFeature と
	* VisBuffer リゾルブ)が**同じ値**を使うこと。片方だけ掛けると r.VisBuffer の切り替えで
	* 粗さが変わる。実体はシェーダ側 ZnShaders.Shading.SpecularAa。
	*/
	[[nodiscard]] inline float SpecularAaStrength() noexcept
	{
		// std::max は windows.h の max マクロと衝突するため使わない(このヘッダは Rhi 経由で引き込む)。
		const float strength = GCVarSpecularAaStrength.Get();
		return (GCVarSpecularAa.Get() != 0 && strength > 0.0f) ? strength : 0.0f;
	}

	/** 正射影ビューか(m[11]==0。GridPass/スカイ/雲と同じ判定)。 */
	[[nodiscard]] bool IsOrthographicView(const RenderView& view);

	/** view の ViewMode → DebugViewMode 値(0 = 通常描画=可視化なし)。 */
	[[nodiscard]] int32_t DebugViewValueFromViewMode(ViewMode mode) noexcept;

	/**
	* ライティング内訳のデバッグビュー(ViewMode 30-33)。**通常描画(RenderBranch::Main)のまま**
	* ライティング PS の入出力を差し替えるので DebugViewMode ではなくこちらの系統になる。
	* シェーダ側 SceneLighting.slang の kDebugLighting* と値を一致させること。
	*/
	enum class DebugLightingMode : uint32_t
	{
		Off = 0,
		LightingOnly,   // 1: アルベド = 中間グレー + 完全拡散(光と影の分布だけを見る)
		DetailLighting, // 2: アルベドだけ潰し粗さ/金属度は保つ(法線マップのディテールを見る)
		DirectOnly,     // 3: 環境光/IBL/GI/SSR を落とす
		IndirectOnly,   // 4: 直接光の全灯を落とす
		SssThickness,   // 5: 肌の分離バッファへ、拡散放射照度の代わりに太陽の透過の厚みを書く(viewmode SssThickness が読む)
	};

	/** view の ViewMode → ライティング内訳モード(Off = 通常のライティング)。 */
	[[nodiscard]] DebugLightingMode DebugLightingModeFromViewMode(ViewMode mode) noexcept;

	/**
	* ライティング PS(DeferredLighting.slang)のシャドウ関連 CPU 設定値。メインのライティングパスと
	* ReflectionProbe キャプチャ内のミニライティング/フォグ/水が同じ充填関数を使う。
	*/
	struct ShadowLightingParams final
	{
		float normalBiasScale{ 0.0f };
		float distance{ 0.0f };
		float invResolution{ 0.0f };
		uint32_t debugCascades{ 0 };
		float spotInvResolution{ 0.0f };
		float spotNormalOffset{ 0.0f };
		float spotNearZ{ 0.05f };
		float pointBias{ 0.0f };
		// 遠景影(FarTerrainShadowRenderer。Docs/Design/DistantShadows.md)。farValid=false なら定数は無効 index(従来どおり)。
		bool farValid{ false };
		Matrix44f farViewProj{ Matrix44f::Identity };
		float farDistance{ 0.0f };
		float farNormalBiasWorld{ 0.0f };
		float farInvResolution{ 0.0f };
	};

	[[nodiscard]] ShadowLightingParams MakeShadowLightingParams(CascadedShadowRenderer& csm,
		LocalShadowRenderer& local, uint32_t debugCascades);
	/**
	* 遠景影(地形カスケード)の定数を足す(DistantShadows.md)。太陽影を引く全パス(遅延ライティング・水・半透明)が呼ぶ =
	* 受光面の種類で遠景の有無が変わらない。farShadow.valid でなければ何もしない(= 無効 index のまま)。
	* 呼び手は farShadow.map の Read 宣言と ShadowLightingSrvs::farShadow の充填も対で行う。
	*/
	void ApplyFarShadowLightingParams(ShadowLightingParams& params, const FarShadowOutput& farShadow);

	/** シャドウマップの SRV(パスの Read 宣言を registry で解決したもの)。未使用は 0xFFFFFFFF。 */
	struct ShadowLightingSrvs final
	{
		uint32_t cascades[ShadowOutput::kCascadeCount]{
			rhi::InvalidBindlessIndex, rhi::InvalidBindlessIndex, rhi::InvalidBindlessIndex, rhi::InvalidBindlessIndex };
		uint32_t fit{ rhi::InvalidBindlessIndex };
		uint32_t farShadow{ rhi::InvalidBindlessIndex }; // 遠景影の深度マップ(無効 = 遠景影なし)
		uint32_t spots[LocalShadowOutput::kMaxShadowedSpots]{
			rhi::InvalidBindlessIndex, rhi::InvalidBindlessIndex, rhi::InvalidBindlessIndex, rhi::InvalidBindlessIndex };
		uint32_t points[LocalShadowOutput::kPointFaces]{
			rhi::InvalidBindlessIndex, rhi::InvalidBindlessIndex, rhi::InvalidBindlessIndex,
			rhi::InvalidBindlessIndex, rhi::InvalidBindlessIndex, rhi::InvalidBindlessIndex };
	};

	void FillShadowLightingConstants(shadergen::gLightingConstantsCB& constants, const ShadowOutput& sunShadow,
		const LocalShadowOutput& localShadow, const ShadowLightingSrvs& srvs, const ShadowLightingParams& params);

	/** 適応プローブボリューム GI(gi.bakevolume)のライティング定数(ビュー非依存。キャプチャとも共有)。 */
	struct ProbeVolumeLightingParams final
	{
		uint32_t indexGridSrv{ rhi::InvalidBindlessIndex }; // 無効 = 未ベイク(空 SH のまま)
		uint32_t indexGridOffset{ 0 };
		uint32_t brickMetaSrv{ rhi::InvalidBindlessIndex };
		uint32_t brickMetaOffset{ 0 };
		uint32_t poolSrv{ rhi::InvalidBindlessIndex };
		Vector3f gridOrigin{ 0.0f, 0.0f, 0.0f };
		float cellSize{ 1.0f };
		float normalBias{ 0.0f };
		uint32_t gridCount[3]{ 0, 0, 0 };
	};

	/** null(シーン無し)/未ベイクのときは無効 index のまま = シェーダ側は空 SH アンビエントへ落ちる。 */
	[[nodiscard]] ProbeVolumeLightingParams MakeProbeVolumeLightingParams(const GiProbeVolume* volume);
	void FillProbeVolumeLightingConstants(shadergen::gLightingConstantsCB& constants, const ProbeVolumeLightingParams& params);
}
