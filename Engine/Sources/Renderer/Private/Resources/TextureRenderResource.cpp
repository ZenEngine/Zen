#include <ZnCore/Containers/Span.h>
#include <ZnRenderer/TextureRenderResource.h>
#include <ZnRenderCore/GpuUploadManager.h>
#include <ZnRhi/Rhi.h>
#include <cstdint>
#include <cstddef>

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

	TextureRenderResource TextureRenderResource::CreateCube(
		rhi::Device& device, GpuUploadManager& uploads, const uint32_t faceSize, const uint32_t mipCount,
		const rhi::TextureFormat format, Span<const std::byte> pixels, const char8_t* debugName)
	{
		TextureRenderResource resource{};

		// キューブ = 6-slice 2D array(rhi にキューブ次元は無い)+ TextureCube ビューの SRV。
		rhi::TextureCreateDesc desc{};
		desc.width = faceSize;
		desc.height = faceSize;
		desc.depthOrArraySize = 6;
		desc.numMipLevels = static_cast<uint8_t>(mipCount);
		desc.format = format;
		desc.usage = rhi::TextureUsage::ShaderResource | rhi::TextureUsage::CopyDestination;
		desc.debugName = debugName;
		resource._texture = device.CreateTexture(desc);
		const rhi::TextureViewDesc cubeView{ .dimension = rhi::TextureViewDimension::TextureCube };
		resource._srvIndex = device.GetSrvIndex(resource._texture, cubeView);

		// face-major × mip 内側(= D3D12 サブリソース順)で密パックを 1 サブリソースずつ積む。
		// BC6H はブロック 4x4×16B(4 未満の mip も 1 ブロック)。それ以外は texel 密パック。
		const bool blockCompressed{ format == rhi::TextureFormat::Bc6HRgb_Ufloat };
		const uint32_t bytesPerTexel{ format == rhi::TextureFormat::R16G16B16A16_Float ? 8u : 4u };
		const std::byte* src{ pixels.data() };
		size_t remaining{ pixels.size() };
		for (uint32_t face{ 0 }; face < 6u; ++face)
		{
			for (uint32_t mip{ 0 }; mip < mipCount; ++mip)
			{
				const uint32_t mipSize{ faceSize >> mip };
				const uint32_t blocks{ (mipSize + 3u) / 4u };
				const size_t bytes{ blockCompressed
					? static_cast<size_t>(blocks) * blocks * 16u
					: static_cast<size_t>(mipSize) * mipSize * bytesPerTexel };
				if (bytes > remaining)
				{
					return resource; // ピクセル不足(壊れた product)。生成済みぶんだけで打ち切り
				}
				uploads.UploadTexture(resource._texture, mip, face, Span<const std::byte>{ src, bytes });
				src += bytes;
				remaining -= bytes;
			}
		}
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
