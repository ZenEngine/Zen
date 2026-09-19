#pragma once
#include <ZnEngine/EngineApi.h>
#include <ZnEngine/Assets/Resource.h>
#include <ZnPlacementCook/PlacementTypes.h> // PlacementLayerDesc(レシピの復号結果)
#include <ZnCore/Containers/Span.h>
#include <cstdint>
#include <vector>

namespace zen
{
	/**
	* バイオーム product('BIOM' = 焼きレシピ 'PLRC' そのもの。Docs/Design/ProceduralLandscape.md §5/§7)。
	* エディタの BiomeCooker がレイヤー定義(グラフはコンパイル済み命令列)を書き、ランタイムは Runtime tier の層だけを
	* GPU 生成(BiomeComponent → FoliageFeature の viability モード)に使う。Baked tier の層は焼き(zen bake-placement)の入力で、
	* ここでは参照されない。
	*/
	class ResBiome final : public Resource
	{
	public:
		ZN_ASSET_TYPE(u8"Zen.Biome");

		ResBiome() = default;
		ResBiome(ResBiome&&) noexcept = default;
		ResBiome& operator=(ResBiome&&) noexcept = default;
		ResBiome(const ResBiome&) = delete;
		ResBiome& operator=(const ResBiome&) = delete;


		ZNENGINE_API bool LoadProduct(ResourceLoadContext& ctx) override;

		[[nodiscard]] bool IsLoaded() const noexcept { return _loaded; }
		/** 全レイヤー(レシピの並び = layer index)。 */
		[[nodiscard]] Span<const PlacementLayerDesc> Layers() const noexcept { return _layers; }
		/** Runtime tier のレイヤー index 列。 */
		[[nodiscard]] Span<const uint32_t> RuntimeLayers() const noexcept { return _runtimeLayers; }

	private:
		std::vector<PlacementLayerDesc> _layers{};
		std::vector<uint32_t> _runtimeLayers{};
		bool _loaded{ false };
	};
}
