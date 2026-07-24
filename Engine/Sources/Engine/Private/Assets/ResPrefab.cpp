#include <ZnEngine/Assets/Resource.h>
#include <ZnAsset/ProductBlob.h>
#include <ZnEngine/Assets/ResPrefab.h>
#include <ZnEngine/Assets/Products/PrefabProduct.h>
#include <ZnEngine/Engine.products.generated.h> // ProductTraits<PrefabProduct>
#include <optional>
#include <cstdint>
#include <cstddef>

namespace zen
{
	bool ResPrefab::Serialize(const ResourceLoadContext& ctx)
	{
		// payload = ZPRB(PrefabProduct)。version 不一致は Open 失敗 = 再 cook 対象(fail-loud。
		// 旧: 生バイト丸コピーで検証が実体化時まで遅延していた)。中身のエンティティ列は純データとして
		// 持つだけで、World への実体化は PrefabInstantiator が行う(資産は実体化のタイミングを決めない)。
		const std::optional<ProductBlobView> view{ ProductBlobView::Open<PrefabProduct>(
			ctx.payload, ProductTraits<PrefabProduct>::kVersion) };
		if (!view)
		{
			return false;
		}
		const Span<const uint8_t> entities{ view->Resolve(view->Root<PrefabProduct>().entities) };
		if (entities.empty())
		{
			return false;
		}
		const std::byte* first{ reinterpret_cast<const std::byte*>(entities.data()) };
		_cooked.assign(first, first + entities.size());
		return true;
	}
}
