#include <ZnAsset/AssetFile.h>
#include <ZnAsset/ProductBlob.h>
#include <ZnEngine/Assets/ResEffect.h>
#include <ZnEngine/Engine.products.generated.h> // ProductTraits<EffectProduct>
#include <ZnCore/Logging/Log.h>

#include <optional>
#include <utility>

namespace zen
{
	namespace
	{
		ZEN_DEFINE_LOG_CATEGORY_STATIC(LogEffectAsset, Info, All);

		bool ReadKernel(const ResourceLoadContext& ctx, uint32_t chunk, std::vector<std::byte>& out)
		{
			return chunk < ctx.header.bulkChunks.size() && ReadAssetBulkChunk(ctx.path, ctx.header.bulkChunks[chunk], out)
				&& !out.empty();
		}
	}

	bool ResEffect::LoadProduct(ResourceLoadContext& ctx)
	{
		// payload = ZPRB(EffectProduct)。version 不一致・破損は Open/Resolve 失敗 = 再 cook 対象(fail-loud)。
		const std::optional<ProductView<EffectProduct>> view{ ProductView<EffectProduct>::Open(ctx.payload.Bytes()) };
		if (!view)
		{
			return false;
		}
		const EffectProduct& root{ view->Root() };
		Span<const EffectProductPart> parts{};
		Span<const EffectProductInput> inputs{};
		Span<const uint8_t> bytes{};
		Span<const uint8_t> inputInitial{};
		Span<const EffectProductInputCopy> inputCopies{};
		Span<const EffectProductRenderer> renderers{};
		if (!ResolveInto(*view, root.parts, parts) || !ResolveInto(*view, root.inputs, inputs)
			|| !ResolveInto(*view, root.bytes, bytes) || !ResolveInto(*view, root.inputInitial, inputInitial)
			|| !ResolveInto(*view, root.inputCopies, inputCopies) || !ResolveInto(*view, root.renderers, renderers))
		{
			return false;
		}
		for (const EffectProductRenderer& renderer : renderers)
		{
			if (renderer.part >= parts.size())
			{
				ZEN_LOG(LogEffectAsset, Error, u8"Effect '{Path}': Renderer が無い Part {Index} を指しています(再 cook が必要)",
					ctx.path, renderer.part);
				return false;
			}
		}

		std::vector<std::array<std::vector<std::byte>, static_cast<size_t>(PartKernel::Count)>> partKernels(parts.size());
		for (size_t i = 0; i < parts.size(); ++i)
		{
			const EffectProductPart& part{ parts[i] };
			if (part.capacity == 0 || static_cast<uint64_t>(part.paramOffset) + part.paramSize > bytes.size()
				|| part.listBufferBytes < (64u + 4u * part.capacity) * 4u // ヘッダ + alive ×2 + dead + stillborn
				|| !ReadKernel(ctx, part.updateChunk, partKernels[i][0])
				|| !ReadKernel(ctx, part.initChunk, partKernels[i][1])
				|| !ReadKernel(ctx, part.evaluateChunk, partKernels[i][2]))
			{
				ZEN_LOG(LogEffectAsset, Error, u8"Effect '{Path}': Part {Index} が壊れています(再 cook が必要)",
					ctx.path, static_cast<uint32_t>(i));
				return false;
			}
		}
		for (const EffectProductInput& input : inputs)
		{
			if (static_cast<uint64_t>(input.offset) + 16u > root.inputBlockBytes)
			{
				return false;
			}
		}
		// 参照から展開した Part の Input ブロックと写し(EffectSystem.md §1-1)は Input 領域の中に収まること。
		if (inputInitial.size() > root.inputBlockBytes)
		{
			return false;
		}
		for (const EffectProductInputCopy& copy : inputCopies)
		{
			if (static_cast<uint64_t>(copy.source) + 16u > root.inputBlockBytes
				|| static_cast<uint64_t>(copy.destination) + 16u > root.inputBlockBytes)
			{
				return false;
			}
		}

		AdoptProduct(std::move(ctx.payload)); // move しても buffer のアドレスは動かない = view/Span は有効なまま
		_root = &root;
		_parts = parts;
		_inputs = inputs;
		_bytes = bytes;
		_inputInitial = inputInitial;
		_inputCopies = inputCopies;
		_renderers = renderers;
		_partKernels = std::move(partKernels);
		return true;
	}

	Span<const std::byte> ResEffect::PartParams(const uint32_t part) const noexcept
	{
		if (part >= _parts.size())
		{
			return {};
		}
		const EffectProductPart& p{ _parts[part] };
		return Span<const std::byte>{ reinterpret_cast<const std::byte*>(_bytes.data()) + p.paramOffset, p.paramSize };
	}

	Span<const std::byte> ResEffect::PartKernelBytes(const uint32_t part, const PartKernel kernel) const noexcept
	{
		if (part >= _partKernels.size())
		{
			return {};
		}
		const std::vector<std::byte>& bytes{ _partKernels[part][static_cast<size_t>(kernel)] };
		return Span<const std::byte>{ bytes.data(), bytes.size() };
	}

	uint32_t ResEffect::InputNameHash(const char8_t* name) noexcept
	{
		uint32_t h{ 2166136261u };
		for (const char8_t* c = name; c != nullptr && *c != u8'\0'; ++c)
		{
			h ^= static_cast<uint8_t>(*c);
			h *= 16777619u;
		}
		return h;
	}

	const EffectProductInput* ResEffect::FindInput(const uint32_t nameHash) const noexcept
	{
		for (const EffectProductInput& input : _inputs)
		{
			if (input.nameHash == nameHash)
			{
				return &input;
			}
		}
		return nullptr;
	}
}
