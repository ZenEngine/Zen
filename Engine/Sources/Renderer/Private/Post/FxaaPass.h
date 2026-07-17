#pragma once
#include <ZnRenderCore/RenderGraph/RenderGraphHandle.h>
#include <ZnRhi/RhiFwd.h>
#include <ZnRhi/RhiTypes.h>

namespace zen
{
	class RenderGraph;
	class PsoCache;
	class ShaderLibrary;

	/**
	* FXAA(FXAA3 CONSOLE + G3D パッチ。Filament 移植 = ZnShaders/PostProcess/Fxaa.slang)。
	* トーンマップ後の LDR(sRGB 符号化、α = 知覚 luma)に掛けるフルスクリーンパス。
	* Tonemap が α へ luma を書く前提(Tonemap.slang 参照)。無効時はパスを積まない(r.Fxaa)。
	*/
	class FxaaPass final
	{
	public:
		FxaaPass(rhi::Device& device, ShaderLibrary& shaders, PsoCache& psoCache);
		~FxaaPass();

		FxaaPass(const FxaaPass&) = delete;
		FxaaPass& operator=(const FxaaPass&) = delete;

		/** FXAA パスを graph へ積み、AA 済み LDR(B8G8R8A8)のハンドルを返す。 */
		[[nodiscard]] RGTextureHandle AddPass(RenderGraph& graph, RGTextureHandle ldrColor,
			uint32_t width, uint32_t height);

	private:
		rhi::Device& _device;
		rhi::PipelineHandle _pipeline{};
	};
}
