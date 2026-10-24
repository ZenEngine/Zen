#include <ZnAsset/ProductBlob.h>
#include <ZnEngine/Assets/ResPrefab.h>
#include <ZnEngine/Assets/Products/PrefabProduct.h>
#include <ZnEngine/Engine.products.generated.h> // ProductTraits<PrefabProduct>
#include <optional>
#include <utility>

namespace zen
{
	bool ResPrefab::LoadProduct(ResourceLoadContext& ctx)
	{
		// payload = ZPRB(PrefabProduct)。version 不一致は Open 失敗 = 再 cook 対象(fail-loud)。
		// エンティティ列は blob を保持したままの view として持つだけで(丸コピーしない)、World への
		// 実体化は PrefabInstantiator が行う(資産は実体化のタイミングを決めない)。
		const std::optional<ProductView<PrefabProduct>> view{
			ProductView<PrefabProduct>::Open(ctx.payload.Bytes()) };
		if (!view)
		{
			return false;
		}
		const std::optional<Span<const uint8_t>> entities{ view->TryResolve(view->Root().entities) };
		if (!entities || entities->empty())
		{
			return false;
		}
		const Span<const std::byte> cooked{
			reinterpret_cast<const std::byte*>(entities->data()), entities->size() };

		AdoptProduct(std::move(ctx.payload)); // blob を保持 = view の裏付け
		_cooked = cooked;
		return true;
	}

	void ResPrefab::SetCookedEntities(const Span<const std::byte> cooked)
	{
		// cooker/テスト用の直接投入。product blob 経由ではないので、寿命規約を揃えるために
		// ProductStorage へ複製して保持し、view をそこへ張る。
		AdoptProduct(ProductStorage::Copy(cooked));
		_cooked = ProductBytes();
	}
}
