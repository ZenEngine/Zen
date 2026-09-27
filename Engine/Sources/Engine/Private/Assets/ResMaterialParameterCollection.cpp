#include <ZnEngine/Assets/ResMaterialParameterCollection.h>
#include <ZnEngine/Assets/Products/MaterialParameterCollectionProduct.h>
#include <ZnEngine/Engine.products.generated.h> // ProductTraits<MaterialParameterCollectionProduct>
#include <ZnAsset/ProductBlob.h>
#include <ZnCore/Logging/Log.h>
#include <optional>
#include <utility>

namespace zen
{
	namespace
	{
		ZEN_DEFINE_LOG_CATEGORY_STATIC(LogMaterialParameterCollection, Info, All);
	}

	bool ResMaterialParameterCollection::LoadProduct(ResourceLoadContext& ctx)
	{
		return LoadFromBlob(std::move(ctx.payload));
	}

	bool ResMaterialParameterCollection::LoadFromBlob(ProductStorage&& blob)
	{
		// payload = ZPRB(MaterialParameterCollectionProduct)。version 不一致・破損は Open/Resolve 失敗 = 再 cook 対象。
		const std::optional<ProductView<MaterialParameterCollectionProduct>> view{
			ProductView<MaterialParameterCollectionProduct>::Open(blob.Bytes()) };
		if (!view)
		{
			return false;
		}
		const MaterialParameterCollectionProduct& root{ view->Root() };
		Span<const MaterialParameterCollectionEntry> entries{};
		Span<const float> defaults{};
		if (!ResolveInto(*view, root.parameters, entries) || !ResolveInto(*view, root.defaults, defaults))
		{
			return false;
		}
		if (defaults.size() % 4 != 0)
		{
			ZEN_LOG(LogMaterialParameterCollection, Error, u8"MaterialParameterCollection: 既定値の長さ {Count} が float4 の倍数ではありません(再 cook が必要)",
				static_cast<uint32_t>(defaults.size()));
			return false;
		}
		const uint32_t registerCount{ static_cast<uint32_t>(defaults.size() / 4) };
		std::vector<Parameter> parameters{};
		parameters.reserve(entries.size());
		for (const MaterialParameterCollectionEntry& entry : entries)
		{
			const std::optional<std::u8string_view> name{ view->TryResolve(entry.name) };
			if (!name || entry.registerIndex >= registerCount || (entry.componentCount != 1 && entry.componentCount != 4))
			{
				return false; // 破損(範囲外レジスタ/未知の成分数)は fail-loud
			}
			parameters.push_back(Parameter{ entry.parameterId, String{ StringView{ name->data(), name->size() } },
				entry.registerIndex, entry.componentCount });
		}
		// 値は所有コピー(product blob には依存しない = 以後の Set* で書き換えられる)。
		_parameters = std::move(parameters);
		_values.assign(defaults.begin(), defaults.end());
		_registerCount = registerCount;
		++_generation;
		return true;
	}

	const ResMaterialParameterCollection::Parameter* ResMaterialParameterCollection::FindParameter(const StringView name) const noexcept
	{
		for (const Parameter& parameter : _parameters)
		{
			if (parameter.name.Equals(name))
			{
				return &parameter;
			}
		}
		return nullptr;
	}

	const ResMaterialParameterCollection::Parameter* ResMaterialParameterCollection::FindParameter(const Guid& parameterId) const noexcept
	{
		for (const Parameter& parameter : _parameters)
		{
			if (parameter.parameterId == parameterId)
			{
				return &parameter;
			}
		}
		return nullptr;
	}

	bool ResMaterialParameterCollection::SetScalar(const StringView name, const float value) noexcept
	{
		const Parameter* parameter{ FindParameter(name) };
		if (parameter == nullptr)
		{
			return false;
		}
		_values[static_cast<size_t>(parameter->registerIndex) * 4] = value;
		++_generation;
		return true;
	}

	bool ResMaterialParameterCollection::SetVector(const StringView name, const float x, const float y, const float z, const float w) noexcept
	{
		const Parameter* parameter{ FindParameter(name) };
		if (parameter == nullptr)
		{
			return false;
		}
		float* slot{ _values.data() + static_cast<size_t>(parameter->registerIndex) * 4 };
		slot[0] = x;
		slot[1] = y;
		slot[2] = z;
		slot[3] = w;
		++_generation;
		return true;
	}

	bool ResMaterialParameterCollection::GetValue(const StringView name, float* outXyzw) const noexcept
	{
		const Parameter* parameter{ FindParameter(name) };
		if (parameter == nullptr || outXyzw == nullptr)
		{
			return false;
		}
		const float* slot{ _values.data() + static_cast<size_t>(parameter->registerIndex) * 4 };
		outXyzw[0] = slot[0];
		outXyzw[1] = slot[1];
		outXyzw[2] = slot[2];
		outXyzw[3] = slot[3];
		return true;
	}
}
