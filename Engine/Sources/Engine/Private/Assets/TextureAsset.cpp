#include <ZnEngine/Assets/TextureAsset.h>
#include <ZnTextureCook/CookedTexture.h>
#include <ZnRhi/Rhi.h>

namespace zen
{
	TextureAsset TextureAsset::FromPixels(
		rhi::Device& device, uint32_t width, uint32_t height, rhi::TextureFormat format,
		Span<const std::byte> pixels, const Guid& sourceGuid)
	{
		TextureAsset asset{};
		asset._guid = sourceGuid;
		asset._renderResource = TextureRenderResource::Create(device, width, height, format, pixels, u8"Texture");
		return asset;
	}

	std::optional<TextureAsset> TextureAsset::Load(rhi::Device& device, const char8_t* path)
	{
		CookedTextureData cooked{};
		if (!ReadCookedTexture(path, cooked) || cooked.data.empty())
		{
			return std::nullopt;
		}
		const rhi::TextureFormat format{ (cooked.format == CookedTextureFormat::Bc7Unorm)
			? rhi::TextureFormat::Bc7Rgba_Unorm : rhi::TextureFormat::R8G8B8A8_Unorm };

		TextureAsset asset{};
		asset._renderResource = TextureRenderResource::Create(
			device, cooked.width, cooked.height, format,
			Span<const std::byte>{ cooked.data.data(), cooked.data.size() }, u8"Texture");
		return asset;
	}

	void TextureAsset::Destroy(rhi::Device& device)
	{
		_renderResource.Destroy(device);
	}
}
