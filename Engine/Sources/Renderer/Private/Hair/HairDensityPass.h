#pragma once
#include <ZnRenderer/RendererApi.h>
#include <ZnRenderCore/RenderGraph/RenderGraphHandle.h>
#include <ZnRhi/RhiFwd.h>
#include <ZnRhi/RhiTypes.h>
#include <cstdint>

namespace zen
{
	class RenderGraph;
	class PsoCache;
	class ShaderLibrary;

	/** 密度を作る入力(グルームの GPU バッファの RG ハンドルとローカルの境界箱)。 */
	struct HairDensityInputs final
	{
		RGBufferHandle points{};
		RGBufferHandle strands{};
		RGBufferHandle clusters{};
		RGTextureHandle volume{};     // 書き先(Texture3D R16F。HairFeature::kDensityResolution³)
		uint32_t strandCount{ 0 };
		float maxRadius{ 0.0f };
		float widthScale{ 1.0f };
		float boundsMin[3]{};
		float boundsMax[3]{};
	};

	/**
	* 髪の密度ボリューム(Passes/HairDensity.slang。Docs/Design/StrandHair.md §6.2)。グルームごとに 1 回だけ作る(剛体 = ローカル空間で不変)。
	* 升の値 = 減衰係数(1/m)。受ける側は ZnShaders/Shading/HairScatter.slang の HairDensityOpticalDepth。
	*/
	class ZNRENDERER_API HairDensityPass final
	{
	public:
		HairDensityPass(rhi::Device& device, ShaderLibrary& shaders, PsoCache& psoCache);
		~HairDensityPass();
		HairDensityPass(const HairDensityPass&) = delete;
		HairDensityPass& operator=(const HairDensityPass&) = delete;

		[[nodiscard]] bool IsValid() const noexcept
		{
			return _clearPipeline.IsValid() && _accumulatePipeline.IsValid() && _resolvePipeline.IsValid();
		}

		void AddPass(RenderGraph& graph, const HairDensityInputs& inputs, uint32_t resolution);

	private:
		rhi::Device& _device;
		rhi::PipelineHandle _clearPipeline{};
		rhi::PipelineHandle _accumulatePipeline{};
		rhi::PipelineHandle _resolvePipeline{};
	};
}
