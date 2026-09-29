#include <ZnRenderer/TextureRenderResource.h>
#include <ZnRenderCore/GpuUploadManager.h>
#include <ZnRhi/Rhi.h>

namespace zen
{
	namespace
	{
		// 2D テクスチャ 1 mip の密パックバイト数(cooked の連結規約と一致: BC は 4x4 ブロック行、4 未満も 1 ブロック)。
		[[nodiscard]] size_t MipByteSize(rhi::TextureFormat format, uint32_t width, uint32_t height) noexcept
		{
			switch (format)
			{
			case rhi::TextureFormat::Bc1Rgba_Unorm:
			case rhi::TextureFormat::Bc4R_Unorm:
				return static_cast<size_t>((width + 3u) / 4u) * ((height + 3u) / 4u) * 8u;
			case rhi::TextureFormat::Bc3Rgba_Unorm:
			case rhi::TextureFormat::Bc5Rg_Unorm:
			case rhi::TextureFormat::Bc7Rgba_Unorm:
			case rhi::TextureFormat::Bc6HRgb_Ufloat:
				return static_cast<size_t>((width + 3u) / 4u) * ((height + 3u) / 4u) * 16u;
			case rhi::TextureFormat::R8G8B8A8_Unorm:
				return static_cast<size_t>(width) * height * 4u;
			default:
				return 0; // 未対応 = 複数 mip の分割不可(呼び出し側は mip0 のみへ縮退)
			}
		}
	}

	size_t TextureMipByteSize(const rhi::TextureFormat format, const uint32_t width, const uint32_t height) noexcept
	{
		return MipByteSize(format, width, height);
	}

	TextureRenderResource TextureRenderResource::Create(
		rhi::Device& device, GpuUploadManager& uploads, uint32_t width, uint32_t height, rhi::TextureFormat format,
		Span<const std::byte> pixels, bool srgb, const char8_t* debugName, uint32_t mipCount, const rhi::TextureUsage extraUsage)
	{
		TextureRenderResource resource{};

		// mip 数はピクセル列が実際に足りる範囲へ丸める(旧 cooked = mip0 のみ、手続き生成 = 1)。
		// mipCount <= 1 は従来どおり「pixels 全体 = mip0」(R8/R16 等の MipByteSize 非対応フォーマットもここで安全)。
		uint32_t usableMips{ 1 };
		if (mipCount > 1)
		{
			usableMips = 0;
			size_t offset{ 0 };
			uint32_t w{ width }, h{ height };
			for (uint32_t mip = 0; mip < mipCount; ++mip)
			{
				const size_t bytes{ MipByteSize(format, w, h) };
				if (bytes == 0 || offset + bytes > pixels.size())
				{
					break;
				}
				offset += bytes;
				++usableMips;
				w = w > 1u ? w / 2u : 1u;
				h = h > 1u ? h / 2u : 1u;
			}
			usableMips = usableMips > 0 ? usableMips : 1u;
		}

		rhi::TextureCreateDesc desc{};
		desc.width = width;
		desc.height = height;
		desc.numMipLevels = static_cast<uint8_t>(usableMips);
		desc.format = format;
		desc.srgb = srgb; // true=SRV を sRGB として読む(アルベド)。バックエンドが ToSrvFormat で sRGB 変種を選ぶ。
		desc.usage = rhi::TextureUsage::ShaderResource | rhi::TextureUsage::CopyDestination | extraUsage;
		desc.debugName = debugName;
		resource._texture = device.CreateTexture(desc);
		resource._srvIndex = device.GetSrvIndex(resource._texture);

		// 行ピッチ整形・レイアウト遷移・転送は GpuUploadManager のバッチに委ねる(描画前 Flush で 1 submit)。
		// mip 0..N-1 の密パック連結を 1 サブリソースずつ積む(単一 mip は pixels 全体 = 従来どおり)。
		if (usableMips <= 1)
		{
			uploads.UploadTexture(resource._texture, 0, 0, pixels);
		}
		else
		{
			size_t offset{ 0 };
			uint32_t w{ width }, h{ height };
			for (uint32_t mip = 0; mip < usableMips; ++mip)
			{
				const size_t bytes{ MipByteSize(format, w, h) };
				uploads.UploadTexture(resource._texture, mip, 0, Span<const std::byte>{ pixels.data() + offset, bytes });
				offset += bytes;
				w = w > 1u ? w / 2u : 1u;
				h = h > 1u ? h / 2u : 1u;
			}
		}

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
