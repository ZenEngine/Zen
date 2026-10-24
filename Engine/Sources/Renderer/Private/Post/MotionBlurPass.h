#pragma once
#include <ZnRenderer/RendererApi.h>
#include <ZnRenderCore/RenderGraph/RenderGraphHandle.h>
#include <ZnRenderer/PostProcess/MotionBlurParams.h>
#include <ZnRhi/RhiFwd.h>
#include <ZnRhi/RhiTypes.h>
#include <cstdint>

namespace zen
{
	class RenderGraph;
	class RenderView;
	class PsoCache;
	class ShaderLibrary;

	/** モーションブラーの入力(Docs/Design/PostProcessDofMotionBlur.md)。 */
	struct MotionBlurInputs final
	{
		RGTextureHandle sceneColor{}; // DOF 後の HDR(全解像度 RGBA16F)
		RGTextureHandle sceneDepth{}; // reverse-Z(前景/背景の分類 + 静的画素のカメラ再投影)
		RGTextureHandle velocity{};   // RG16F UV 差(cur − prev)。0 = 静的(カメラ再投影で埋める)
	};

	/**
	* モーションブラー(MotionBlur.slang)。velocity を px へ正規化(静的画素はカメラ再投影)→ TileMax(20px)→
	* NeighborMax → 深度を見た再構成(McGuire 2012 / Jimenez 2014)。
	*/
	class ZNRENDERER_API MotionBlurPass final
	{
	public:
		MotionBlurPass(rhi::Device& device, ShaderLibrary& shaders, PsoCache& psoCache);
		~MotionBlurPass();

		MotionBlurPass(const MotionBlurPass&) = delete;
		MotionBlurPass& operator=(const MotionBlurPass&) = delete;

		/** 4 パスを積み、ブラー済みのシーンカラー(新規テクスチャ)を返す。debugView = 速度可視化。 */
		[[nodiscard]] RGTextureHandle AddPasses(RenderGraph& graph, const MotionBlurInputs& inputs,
			const MotionBlurParams& settings, const RenderView& view, bool debugView);

		static constexpr uint32_t kTileSize{ 20 }; // px(MotionBlur.slang の kMbTileSize と一致)

	private:
		rhi::Device& _device;
		rhi::PipelineHandle _setupPipeline{};
		rhi::PipelineHandle _tileMaxPipeline{};
		rhi::PipelineHandle _neighborMaxPipeline{};
		rhi::PipelineHandle _reconstructPipeline{};
	};
}
