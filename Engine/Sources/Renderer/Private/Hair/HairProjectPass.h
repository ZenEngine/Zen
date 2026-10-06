#pragma once
#include <ZnRenderer/RendererApi.h>
#include <ZnRenderer/HairFeature.h> // HairPackedPoint / HairStrandGpu / HairClusterBoundsGpu(GPU へ渡す形)
#include <ZnRenderCore/RenderGraph/RenderGraphHandle.h>
#include <ZnCore/Math/Matrix44.h>
#include <ZnRhi/RhiFwd.h>
#include <ZnRhi/RhiTypes.h>
#include <cstdint>

namespace zen
{
	class RenderGraph;
	class RenderView;
	class PsoCache;
	class ShaderLibrary;

	/** 投影する 1 グルーム(1 つの頂点 LOD)の GPU 資源と値。 */
	struct HairProjectInputs final
	{
		RGBufferHandle points{};      // HairPackedPoint[]
		RGBufferHandle strands{};     // HairStrandGpu[]
		RGBufferHandle clusters{};    // HairClusterBoundsGpu[]
		uint32_t strandCount{ 0 };
		uint32_t pointCount{ 0 };     // 点バッファの点の数(頂点ごとの照明の出力の件数)
		uint32_t segmentCount{ 0 };   // 全ストランドの (点の数 − 1) の和(= 投影の出力の件数)
		float maxRadius{ 0.0f };      // 半径の量子化の基準(m)
		float widthScale{ 1.0f };     // 幅の倍率
		float lodKeep{ 1.0f };        // 本数 LOD で残すストランドの割合(乱数 < lodKeep を描く)。ラスタの HairRasterSettings::lodKeep と同じ値を渡す
		RGTextureHandle density{};    // 密度ボリューム(照明が使う。無効 = 密度なし)
		float boundsMin[3]{};         // グルームの境界箱(ローカル。密度ボリュームの置き方)
		float boundsMax[3]{};
		float selfShadowOpacity{ 0.6f }; // 影のタイルの「幅 1 テクセルの毛 1 本の不透明度」(照明が Σα を本数へ直す)
		Matrix44f localToWorld{ Matrix44f::Identity };
	};

	/**
	* 髪の投影(Passes/HairProject.slang): グルームの点を画面へ投影して、ラスタの入力(HairScreenSegment の列)を作る。
	* ストランド 1 本 = 1 スレッド。出力の件数は常に segmentCount(視点より手前に掛かる線分は長さ 0 で書く)。
	*/
	class ZNRENDERER_API HairProjectPass final
	{
	public:
		HairProjectPass(rhi::Device& device, ShaderLibrary& shaders, PsoCache& psoCache);
		~HairProjectPass();
		HairProjectPass(const HairProjectPass&) = delete;
		HairProjectPass& operator=(const HairProjectPass&) = delete;

		/** 戻り値 = HairScreenSegment[segmentCount](raw。UAV | SRV)。大きさと射影は view から取る。 */
		[[nodiscard]] RGBufferHandle AddPass(RenderGraph& graph, const RenderView& view, const HairProjectInputs& inputs);

	private:
		rhi::Device& _device;
		rhi::PipelineHandle _pipeline{};
	};
}
