#include <ZnEngine/Assets/ResBiome.h>
#include <ZnPlacementCook/PlacementRecipe.h>
#include <ZnPlacementCook/PlacementViability.h>

namespace zen
{
	bool ResBiome::LoadProduct(ResourceLoadContext& ctx)
	{
		std::vector<PlacementLayerDesc> layers{};
		if (!ReadPlacementRecipe(ctx.payload.Bytes(), layers))
		{
			return false;
		}
		for (const PlacementLayerDesc& layer : layers)
		{
			if (!ValidatePlacementViabilityProgram(layer.viability))
			{
				return false;
			}
		}
		_layers = std::move(layers);
		_runtimeLayers.clear();
		for (uint32_t i = 0; i < _layers.size(); ++i)
		{
			if (_layers[i].tier == PlacementTier::Runtime && !_layers[i].species.empty())
			{
				_runtimeLayers.push_back(i);
			}
		}
		_loaded = true;
		return true;
	}
}
