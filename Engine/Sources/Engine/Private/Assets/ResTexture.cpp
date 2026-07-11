#include <ZnEngine/Assets/ResTexture.h>
#include <ZnTextureCook/CookedTexture.h>
#include <utility>

namespace zen
{
	ResTexture ResTexture::FromPixels(
		uint32_t width, uint32_t height, rhi::TextureFormat format,
		Span<const std::byte> pixels, const Guid& sourceGuid)
	{
		ResTexture asset{};
		asset.SetSourceGuid(sourceGuid);
		asset._width = width;
		asset._height = height;
		asset._format = format;
		asset._pixels.assign(pixels.begin(), pixels.end());
		return asset;
	}

	bool ResTexture::Serialize(const ResourceLoadContext& ctx)
	{
		// cooked 形式(payload=w/h/mip/format, bulk=BC7/RGBA8 ピクセル)は ZnTextureCook が真実。path 経由で復号する
		// (guid は ResourceManager がヘッダから設定済み)。ctx.payload は使わない=texture は独自形式で bulk を要すため。
		CookedTextureData cooked{};
		if (!ReadCookedTexture(ctx.path, cooked) || cooked.data.empty())
		{
			return false;
		}
		_width = cooked.width;
		_height = cooked.height;
		switch (cooked.format)
		{
		case CookedTextureFormat::Bc7Unorm: _format = rhi::TextureFormat::Bc7Rgba_Unorm; break;
		case CookedTextureFormat::Bc1Unorm: _format = rhi::TextureFormat::Bc1Rgba_Unorm; break;
		case CookedTextureFormat::Bc3Unorm: _format = rhi::TextureFormat::Bc3Rgba_Unorm; break;
		case CookedTextureFormat::Bc5Unorm: _format = rhi::TextureFormat::Bc5Rg_Unorm; break;
		default:                            _format = rhi::TextureFormat::R8G8B8A8_Unorm; break;
		}
		_srgb = cooked.srgb;
		_pixels = std::move(cooked.data); // CPU ピクセルは保持する(GPU 化の源泉はブリッジ層が引く)
		return true;
	}
}
