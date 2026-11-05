#pragma once
#include <ZnRenderer/Pipeline/LdrOutput.h>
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
	* トーンマップ後の LDR(sRGB 符号化)に掛けるフルスクリーンパス。luma は RGB から自前計算する = 入力契約は
	* 「LDR sRGB の RGB」だけ(Tonemap を差し替えても成立)。無効時はパスを積まない(r.AA=2 以外)。
	*/
	class FxaaPass final
	{
	public:
		FxaaPass(rhi::Device& device, ShaderLibrary& shaders, PsoCache& psoCache);
		~FxaaPass();

		FxaaPass(const FxaaPass&) = delete;
		FxaaPass& operator=(const FxaaPass&) = delete;

		/** FXAA パスを graph へ積み、AA 済み LDR(入力と同じ形式 = B8G8R8A8 か R10G10B10A2)のハンドルを返す。 */
		[[nodiscard]] RGTextureHandle AddPass(RenderGraph& graph, RGTextureHandle ldrColor,
			uint32_t width, uint32_t height);

		/**
		* HDR 表示用: 表示リニア(R16G16B16A16_Float・1.0 = 100 nits)へ掛け、同形式を返す。luma は紙白を 1.0 にして
		* sRGB 符号化した値で測る(閾値の感度を SDR と揃える。HdrOutput.md §5)。
		*/
		[[nodiscard]] RGTextureHandle AddPassHdr(RenderGraph& graph, RGTextureHandle hdrColor,
			uint32_t width, uint32_t height, float paperWhiteNits);

	private:
		[[nodiscard]] RGTextureHandle AddPassInternal(RenderGraph& graph, RGTextureHandle source, uint32_t width, uint32_t height,
			rhi::TextureFormat format, rhi::PipelineHandle pipeline, float hdrLumaScale);

		rhi::Device& _device;
		LdrPipelines _pipeline{};
		rhi::PipelineHandle _hdrPipeline{};
	};
}
