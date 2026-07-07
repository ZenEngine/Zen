#include <ZnRenderer/TextureRenderResource.h>
#include <ZnRenderCore/GpuUploadManager.h>
#include <ZnRhi/Rhi.h>

namespace zen
{
	TextureRenderResource TextureRenderResource::Create(
		rhi::Device& device, GpuUploadManager& uploads, uint32_t width, uint32_t height, rhi::TextureFormat format,
		Span<const std::byte> pixels, bool srgb, const char8_t* debugName)
	{
		TextureRenderResource resource{};

		rhi::TextureCreateDesc desc{};
		desc.width = width;
		desc.height = height;
		desc.format = format;
		desc.srgb = srgb; // true=SRV を sRGB として読む(アルベド)。バックエンドが ToSrvFormat で sRGB 変種を選ぶ。
		desc.usage = rhi::TextureUsage::ShaderResource | rhi::TextureUsage::CopyDestination;
		desc.debugName = debugName;
		resource._texture = device.CreateTexture(desc);
		resource._srvIndex = device.GetSrvIndex(resource._texture);

		// 行ピッチ整形・レイアウト遷移・転送は GpuUploadManager のバッチに委ねる(描画前 Flush で 1 submit)。
		uploads.UploadTexture(resource._texture, 0, 0, pixels);

		return resource;
	}

	void TextureRenderResource::Destroy(rhi::Device& device)
	{
		if (_texture.IsValid())
		{
			device.DestroyTexture(_texture);
			_texture = {};
		}
		_srvIndex = rhi::InvalidBindlessIndex;
	}
}
