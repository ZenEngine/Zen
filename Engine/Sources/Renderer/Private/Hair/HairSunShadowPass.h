#pragma once
#include <ZnRenderer/RendererApi.h>
#include <ZnRenderCore/RenderGraph/RenderGraphHandle.h>
#include <ZnCore/Containers/Span.h>
#include <ZnCore/Math/Matrix44.h>
#include <ZnCore/Math/Vector3.h>
#include <ZnRhi/RhiFwd.h>
#include <ZnRhi/RhiTypes.h>
#include <cstdint>

namespace zen
{
	class RenderGraph;
	class PsoCache;
	class ShaderLibrary;

	/** タイル 1 枚の受ける側の定数(96B。ZnShaders/Shading/HairShadow.slang の HairShadowTileGpu と同じ並び)。 */
	struct HairShadowTileGpu final
	{
		float origin[3]{};
		float invExtentWs{ 0.0f };
		float axisU[3]{};
		float layerDepthWs{ 0.0f };
		float axisV[3]{};
		float strength{ 1.0f };
		float axisW[3]{};
		uint32_t instance{ 0xFFFFFFFFu };
		float atlasUvOffset[2]{};
		float atlasUvScale[2]{};
		float atlasTexelSize[2]{};
		float pad[2]{};
	};
	static_assert(sizeof(HairShadowTileGpu) == 96);

	/** 影を作るインスタンス 1 つ(HairRenderer と同じグルームの RG ハンドル = 同じグラフへ 2 回 import しない)。 */
	struct HairSunShadowInstance final
	{
		uint32_t instance{ 0 };       // HairFeature のインスタンスのハンドル(髪が自分の影を除くための番号)
		RGBufferHandle points{};
		RGBufferHandle strands{};
		RGBufferHandle clusters{};
		uint32_t strandCount{ 0 };
		float maxRadius{ 0.0f };
		float widthScale{ 1.0f };
		float lodKeep{ 1.0f };
		Matrix44f localToWorld{ Matrix44f::Identity };
		Vector3f centerWs{};          // 境界球(ワールド)
		float radiusWs{ 0.0f };
		float strength{ 1.0f };       // 影の濃さ(GroomComponent)
	};

	struct HairSunShadowSettings final
	{
		uint32_t tileSize{ 256 };      // タイルの一辺(テクセル。毛の間隔より粗く = テクセルに数本が入る粒度)
		uint32_t maxTiles{ 8 };        // 1 フレームのタイル数の上限(あふれた分は影なし + 統計)
		float opacity{ 0.6f };         // 幅 1 テクセルの毛 1 本の不透明度
		float layerDepthScale{ 0.125f }; // 層 0 の厚み = 境界球の半径 × これ(境界は × 1, 2, 4, 8 = 半径の 1/8 〜 1 倍)
	};

	/** 作った影(受ける側へ渡す。valid = false ならタイル数 0)。 */
	struct HairShadowOutput final
	{
		RGTextureHandle depthAtlas{};   // R32F(最前面の深度。髪の無いテクセルは 3e38)
		RGTextureHandle layersAtlas{};  // RGBA16F(4 層の不透明度。累積)
		uint32_t tilesSrv{ rhi::InvalidBindlessIndex }; // タイルの表(一時割り当ての raw SRV)
		uint32_t tilesOffsetBytes{ 0 };
		uint32_t tileCount{ 0 };
		uint32_t droppedInstances{ 0 }; // 上限であふれたインスタンス
		float strandOpacity{ 0.6f };    // 幅 1 テクセルの毛 1 本の不透明度(設定の写し。受ける側が Σα を本数へ直す)
		bool valid{ false };
	};

	/**
	* 髪の太陽の層付きシャドウタイル(Passes/HairShadow.slang。Docs/Design/StrandHair.md §6.3)。
	* インスタンスごとに、太陽の向きから境界球に合わせた正射影で「最前面の深度 + 4 層の不透明度」を作り、アトラスへ並べる。
	* 受ける側は ZnShaders/Shading/HairShadow.slang の HairSunShadow(照明の共有関数が呼ぶ)。
	*/
	class ZNRENDERER_API HairSunShadowPass final
	{
	public:
		HairSunShadowPass(rhi::Device& device, ShaderLibrary& shaders, PsoCache& psoCache);
		~HairSunShadowPass();
		HairSunShadowPass(const HairSunShadowPass&) = delete;
		HairSunShadowPass& operator=(const HairSunShadowPass&) = delete;

		[[nodiscard]] bool IsValid() const noexcept
		{
			return _clearPipeline.IsValid() && _depthPipeline.IsValid() && _layersPipeline.IsValid() && _resolvePipeline.IsValid();
		}

		/** sunDirection = 光の進行方向(単位ベクトル)。instances は画面上の大きさが大きい順に渡す(上限で切るのは後ろ)。 */
		[[nodiscard]] HairShadowOutput AddPass(RenderGraph& graph, Span<const HairSunShadowInstance> instances,
			const Vector3f& sunDirection, const HairSunShadowSettings& settings);

	private:
		rhi::Device& _device;
		rhi::PipelineHandle _clearPipeline{};
		rhi::PipelineHandle _depthPipeline{};
		rhi::PipelineHandle _layersPipeline{};
		rhi::PipelineHandle _resolvePipeline{};
	};
}
