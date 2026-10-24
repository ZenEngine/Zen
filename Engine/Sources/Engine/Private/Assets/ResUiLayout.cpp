#include <ZnAsset/ProductBlob.h>
#include <ZnEngine/Assets/ResUiLayout.h>
#include <ZnEngine/Assets/Products/UiLayoutProduct.h>
#include <ZnEngine/Engine.products.generated.h> // ProductTraits<UiLayoutProduct>
#include <optional>
#include <utility>

namespace zen
{
	bool ResUiLayout::LoadProduct(ResourceLoadContext& ctx)
	{
		// payload = ZPRB(UiLayoutProduct)。version 不一致は Open 失敗 = 再 cook 対象(fail-loud)。
		// マークアップは blob を保持したままの view として持つだけで(丸コピーしない)、
		// ウィジェットの実体化は Ui 統合層が行う(Engine は UiCore を知らない)。
		const std::optional<ProductView<UiLayoutProduct>> view{
			ProductView<UiLayoutProduct>::Open(ctx.payload.Bytes()) };
		if (!view)
		{
			return false;
		}
		const std::optional<Span<const uint8_t>> markup{ view->TryResolve(view->Root().markup) };
		if (!markup || markup->empty())
		{
			return false;
		}
		const Span<const std::byte> cooked{
			reinterpret_cast<const std::byte*>(markup->data()), markup->size() };

		AdoptProduct(std::move(ctx.payload)); // blob を保持 = view の裏付け
		_cooked = cooked;
		return true;
	}

	void ResUiLayout::SetCookedMarkup(const Span<const std::byte> cooked)
	{
		// 直接投入(cooker/ライブ編集)。寿命規約を揃えるため ProductStorage へ複製して保持する。
		AdoptProduct(ProductStorage::Copy(cooked));
		_cooked = ProductBytes();
	}
}
