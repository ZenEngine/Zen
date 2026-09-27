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
		// 衝突チャネル/プリセット(名前は所有コピー = product 世代に依らず持てる)。
		_collisionChannels.clear();
		for (const ProjectSettingsCollisionChannel& channel : view->ResolveOr(view->Root().collisionChannels))
		{
			const std::u8string_view name{ view->ResolveOr(channel.name) };
			_collisionChannels.push_back(CollisionChannelDefinition{
				channel.bit, String{ StringView{ name.data(), name.size() } }, channel.defaultResponse });
		}
		_collisionPresets.clear();
		for (const ProjectSettingsCollisionPreset& preset : view->ResolveOr(view->Root().collisionPresets))
		{
			const std::u8string_view name{ view->ResolveOr(preset.name) };
			_collisionPresets.push_back(CollisionPresetDefinition{
				String{ StringView{ name.data(), name.size() } }, preset.objectChannel, preset.responses });
		}
		AdoptProduct(std::move(ctx.payload)); // view の裏付け(文字列は blob 内を指す)
		return true;
	}
}
