#include <ZnAsset/ProductBlob.h>
#include <ZnEngine/Assets/ResScriptData.h>
#include <ZnEngine/Assets/Products/ScriptDataProduct.h>
#include <ZnEngine/Engine.products.generated.h> // ProductTraits<ScriptDataProduct>

#include <optional>
#include <utility>

namespace zen
{
	bool ResScriptData::LoadProduct(ResourceLoadContext& ctx)
	{
		// payload = ZPRB(ScriptDataProduct)。version 不一致は Open 失敗 = 再 cook 対象(fail-loud)。
		const std::optional<ProductView<ScriptDataProduct>> view{ ProductView<ScriptDataProduct>::Open(ctx.payload.Bytes()) };
		if (!view)
		{
			return false;
		}
		const ScriptDataProduct& root{ view->Root() };
		std::u8string_view typeName{};
		Span<const uint8_t> values{};
		if (!ResolveInto(*view, root.typeName, typeName) || !ResolveInto(*view, root.values, values) || typeName.empty())
		{
			return false;
		}
		_typeName = typeName;
		_values = Span<const std::byte>{ reinterpret_cast<const std::byte*>(values.data()), values.size() };
		// view / span は payload の中を指す。AdoptProduct で所有を移しても指す先は動かない(ResCurve と同じ)。
		AdoptProduct(std::move(ctx.payload));
		return true;
	}

	void ResScriptData::SetData(std::u8string typeName, std::vector<std::byte> values)
	{
		_owned = true;
		_ownedTypeName = std::move(typeName);
		_ownedValues = std::move(values);
	}
}
