#pragma once
#include <ZnRenderer/RendererApi.h>
#include "HairCompositePass.h" // HairMotion
#include <ZnRenderCore/RenderGraph/RenderGraphHandle.h>
#include <ZnRhi/RhiFwd.h>
#include <ZnRhi/RhiTypes.h>
#include <cstdint>

namespace zen
{
	class RenderGraph;
	class RenderView;
	class PsoCache;
	class ShaderLibrary;

	/**
	* 髪の太い毛のハードウェア経路(Passes/HairThick.slang。Docs/Design/StrandHair.md §4.6)。
	* 画面上の幅が minWidth(画素)以上の線分を、不透明の四角形として SceneColor / SceneDepth(と速度)へ直接描く。
	* 同じしきい値を HairRasterSettings::thickWidth へ渡すこと(ソフトウェアのラスタがその線分を捨てる = 二重に描かない)。
	* ソフトウェアのラスタより前に積む(細い毛が、太い毛の深度でテストされる)。
	*/
	class ZNRENDERER_API HairThickPass final
	{
	public:
		HairThickPass(rhi::Device& device, ShaderLibrary& shaders, PsoCache& psoCache);
		~HairThickPass();
		HairThickPass(const HairThickPass&) = delete;
		HairThickPass& operator=(const HairThickPass&) = delete;

		[[nodiscard]] bool IsValid() const noexcept { return _pipeline.IsValid() && _velocityPipeline.IsValid(); }

		/**
		* segments = HairScreenSegment の列、colors = 点ごとの色(float4。無効 = 白)。
		* velocity が有効なら速度(R16G16F)も書く(motion を使う)。無効なら色と深度だけ。
		*/
		void AddPass(RenderGraph& graph, const RenderView& view, RGBufferHandle segments, uint32_t segmentCount,
			RGBufferHandle colors, RGTextureHandle sceneColor, RGTextureHandle sceneDepth, RGTextureHandle velocity,
			float minWidth, const HairMotion& motion);

	private:
		rhi::Device& _device;
		rhi::PipelineHandle _pipeline{};         // 色 + 深度
		rhi::PipelineHandle _velocityPipeline{}; // 色 + 速度 + 深度
	};
}
