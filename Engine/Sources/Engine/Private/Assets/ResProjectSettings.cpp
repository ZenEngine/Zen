#include <ZnAsset/ProductBlob.h>
#include <ZnEngine/Assets/ResProjectSettings.h>
#include <ZnEngine/Assets/Products/ProjectSettingsProduct.h>
#include <ZnEngine/Engine.products.generated.h> // ProductTraits<ProjectSettingsProduct>

#include <optional>
#include <utility>

namespace zen
{
	bool ResProjectSettings::LoadProduct(ResourceLoadContext& ctx)
	{
		const std::optional<ProductView<ProjectSettingsProduct>> view{
			ProductView<ProjectSettingsProduct>::Open(ctx.payload.Bytes()) };
		if (!view)
		{
			return false;
		}
		std::u8string_view rules{};
		if (!ResolveInto(*view, view->Root().defaultGameRules, rules))
		{
			return false;
		}
		_defaultExperience = view->Root().defaultExperience;
		_defaultGameRules = rules;
		AdoptProduct(std::move(ctx.payload)); // view の裏付け(文字列は blob 内を指す)
		return true;
	}
}
