#include <ZnAsset/ProductBlob.h>
#include <ZnEngine/Assets/ResLevel.h>
#include <ZnEngine/Assets/Products/LevelProduct.h>
#include <ZnEngine/Engine.products.generated.h> // ProductTraits<LevelProduct>

#include <optional>
#include <utility>

namespace zen
{
	bool ResLevel::LoadProduct(ResourceLoadContext& ctx)
	{
		// LevelProduct(エンティティ列 + レベル設定)。開けなければ設定を持つ前の PrefabProduct として読む(互換)。
		const std::optional<ProductView<LevelProduct>> view{ ProductView<LevelProduct>::Open(ctx.payload.Bytes()) };
		if (!view)
		{
			_defaultExperienceChoice = ExperienceChoice::Inherit;
			_defaultExperience = Guid{};
			_partition = {};
			return ResPrefab::LoadProduct(ctx);
		}
		const std::optional<Span<const uint8_t>> entities{ view->TryResolve(view->Root().entities) };
		if (!entities || entities->empty())
		{
			return false;
		}
		const Span<const std::byte> cooked{ reinterpret_cast<const std::byte*>(entities->data()), entities->size() };
		const uint8_t choice{ view->Root().defaultExperienceChoice };
		_defaultExperienceChoice = choice <= static_cast<uint8_t>(ExperienceChoice::None)
			? static_cast<ExperienceChoice>(choice)
			: ExperienceChoice::Inherit; // 未知の値は継承(下の層に任せる)
		_defaultExperience = view->Root().defaultExperience;
		const std::optional<Span<const uint8_t>> partition{ view->TryResolve(view->Root().partition) };
		_partition = partition ? Span<const std::byte>{ reinterpret_cast<const std::byte*>(partition->data()), partition->size() }
			: Span<const std::byte>{};
		AdoptProduct(std::move(ctx.payload)); // blob を保持 = view の裏付け(entities と partition はこの中を指す)
		SetCookedView(cooked);
		return true;
	}
}
