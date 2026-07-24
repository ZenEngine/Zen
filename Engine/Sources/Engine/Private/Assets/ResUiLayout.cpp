#include <ZnEngine/Assets/Resource.h>
#include <ZnAsset/ProductBlob.h>
#include <ZnEngine/Assets/ResUiLayout.h>
#include <ZnEngine/Assets/Products/UiLayoutProduct.h>
#include <ZnEngine/Engine.products.generated.h> // ProductTraits<UiLayoutProduct>
#include <optional>
#include <cstdint>
#include <cstddef>

namespace zen
{
	bool ResUiLayout::Serialize(const ResourceLoadContext& ctx)
	{
		// payload = ZPRB(UiLayoutProduct)。version 不一致は Open 失敗 = 再 cook 対象(fail-loud)。
		// 中身のマークアップは純データとして保持するだけで、ウィジェットの実体化は Ui 統合層が行う
		// (Engine は UiCore を知らない)。
		const std::optional<ProductBlobView> view{ ProductBlobView::Open<UiLayoutProduct>(
			ctx.payload, ProductTraits<UiLayoutProduct>::kVersion) };
		if (!view)
		{
			return false;
		}
		const Span<const uint8_t> markup{ view->Resolve(view->Root<UiLayoutProduct>().markup) };
		if (markup.empty())
		{
			return false;
		}
		const std::byte* first{ reinterpret_cast<const std::byte*>(markup.data()) };
		_cooked.assign(first, first + markup.size());
		return true;
	}
}
