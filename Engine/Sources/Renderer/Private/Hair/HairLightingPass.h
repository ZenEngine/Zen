#pragma once
#include <ZnRenderer/RendererApi.h>
#include "HairProjectPass.h" // HairProjectInputs(グルームの GPU 資源と変換)
#include <ZnRenderCore/RenderGraph/RenderGraphHandle.h>
#include <ZnCore/Math/Vector3.h>
#include <ZnRhi/RhiFwd.h>
#include <ZnRhi/RhiTypes.h>
#include <cstdint>

namespace zen
{
	class RenderGraph;
	class RenderView;
	class PsoCache;
	class ShaderLibrary;
	struct TranslucentLightingInputs;

	/**
	* 髪の頂点ごとの照明(Passes/HairLighting.slang。Docs/Design/StrandHair.md §5.1 / §5.3)。
	* ストランド 1 本 = 1 スレッド。点ごとの出射放射輝度(float4 × pointCount。点バッファと同じ添字)を返す。
	* 光の入射(向き・減衰・影)は遅延 / 半透明と同じ部品、BRDF だけ髪の式。視線に依存するのでビューごと。
	* b1(PerView)は view.GetViewConstants() を束縛する(太陽の影の距離フェードが視点位置を読む)。
	*/
	class ZNRENDERER_API HairLightingPass final
	{
	public:
		HairLightingPass(rhi::Device& device, ShaderLibrary& shaders, PsoCache& psoCache);
		~HairLightingPass();
		HairLightingPass(const HairLightingPass&) = delete;
		HairLightingPass& operator=(const HairLightingPass&) = delete;

		/** groom.pointCount ぶんの色を書く。lighting = 半透明 / 粒の照明と同じ照明資源。 */
		[[nodiscard]] RGBufferHandle AddPass(RenderGraph& graph, const RenderView& view, const HairProjectInputs& groom,
			const TranslucentLightingInputs& lighting, const HairShadingParams& shading, uint32_t instance = 0xFFFFFFFFu);

	private:
		rhi::Device& _device;
		rhi::PipelineHandle _pipeline{};
	};
}
