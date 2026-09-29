#include <ZnTextureCook/TextureProduct.h>
#include <ZnTextureCook/TextureCook.products.generated.h>
#include <ZnAsset/AssetFile.h>
#include <ZnAsset/ProductBlob.h>
#include <vector>

namespace zen
{
	size_t TextureProductMipByteSize(const TextureProductFormat format, const uint32_t width, const uint32_t height) noexcept
	{
		const size_t blocks{ static_cast<size_t>((width + 3u) / 4u) * ((height + 3u) / 4u) };
		switch (format)
		{
		case TextureProductFormat::Bc1Unorm:
		case TextureProductFormat::Bc4Unorm:
			return blocks * 8u;
		case TextureProductFormat::Bc3Unorm:
		case TextureProductFormat::Bc5Unorm:
		case TextureProductFormat::Bc7Unorm:
		case TextureProductFormat::Bc6HUfloat:
			return blocks * 16u;
		case TextureProductFormat::Rgba16Float:
			return static_cast<size_t>(width) * height * 8u;
		case TextureProductFormat::Rgba8Unorm:
		default:
			return static_cast<size_t>(width) * height * 4u;
		}
	}

	bool WriteTextureProduct(
		const char8_t* path, const Guid& assetGuid,
		uint32_t width, uint32_t height, uint32_t mipCount, TextureProductFormat format, bool srgb,
		uint8_t addressMode, Span<const std::byte> pixels)
	{
		// ピクセル本体を mip ごとの bulk チャンクへ分ける(チャンク i = mip i。mip 単位で読めるように)。
		// 連結が mip の合計に足りなければ、足りる mip 数へ丸める(旧 cooker の mip0 のみ等)。
		const uint32_t chainMips{ mipCount > 0 ? mipCount : 1u };
		std::vector<Span<const std::byte>> bulks{};
		bulks.reserve(chainMips);
		size_t offset{ 0 };
		uint32_t w{ width };
		uint32_t h{ height };
		for (uint32_t mip{ 0 }; mip < chainMips; ++mip)
		{
			const size_t bytes{ chainMips == 1 ? pixels.size() : TextureProductMipByteSize(format, w, h) };
			if (bytes == 0 || offset + bytes > pixels.size())
			{
				break;
			}
			bulks.push_back(Span<const std::byte>{ pixels.data() + offset, bytes });
			offset += bytes;
			w = w > 1u ? w / 2u : 1u;
			h = h > 1u ? h / 2u : 1u;
		}
		if (bulks.empty())
		{
			return false;
		}
		const uint32_t writtenMips{ static_cast<uint32_t>(bulks.size()) };

		// meta payload = product blob('ZPRB' + TextureProduct。AssetSystemV2 §5)。ピクセル本体は bulk。
		const std::vector<std::byte> payload{ BuildFlatProductBlob<TextureProduct>(
			[&](TextureProduct& product)
			{
				product.width = width;
				product.height = height;
				product.mipCount = writtenMips;
				product.format = static_cast<uint32_t>(format);
				product.srgb = srgb;
				product.pixelChunk = 0;
				product.addressMode = addressMode;
				product.mipChunkCount = writtenMips;
			}) };

		AssetFileHeader header{};
		header.assetGuid = assetGuid;
		header.assetTypeId = AssetTypeIds::kTexture2D;
		header.schemaVersion = ProductTraits<TextureProduct>::kVersion; // version スロット=ProductVersion
		header.isProduct = true;
		// mip は CAS(product と同じディレクトリの cas/<内容ハッシュ>.bin)へ置く = 不変の内容を参照する。
		// 再 cook は新しい内容を新しい名前へ書き、product は参照を差し替えるだけ。旧世代(読み込み中の資産・残っている
		// 読み込み要求)は旧 blob を開いたまま読み続けられる(VideoMemoryBudget.md §8.2 世代の契約)。
		header.bulkChunks.resize(bulks.size());
		for (size_t mip{ 0 }; mip < bulks.size(); ++mip)
		{
			if (!StoreAssetCasChunk(path, bulks[mip], header.bulkChunks[mip]))
			{
				return false;
			}
		}
		return SaveAssetFileWithChunkRefs(path, header, Span<const std::byte>{ payload.data(), payload.size() });
	}
}

namespace zen
{
	bool WriteTextureCubeProduct(
		const char8_t* path, const Guid& assetGuid,
		uint32_t faceSize, uint32_t mipCount, TextureProductFormat format,
		Span<const std::byte> pixels)
	{
		const std::vector<std::byte> payload{ BuildFlatProductBlob<TextureCubeProduct>(
			[&](TextureCubeProduct& product)
			{
				product.faceSize = faceSize;
				product.mipCount = mipCount;
				product.format = static_cast<uint32_t>(format);
				product.pixelChunk = 0;
			}) };

		const Span<const std::byte> bulks[1]{ pixels };

		AssetFileHeader header{};
		header.assetGuid = assetGuid;
		header.assetTypeId = AssetTypeIds::kTextureCube;
		header.schemaVersion = ProductTraits<TextureCubeProduct>::kVersion;
		header.isProduct = true;
		return SaveAssetFile(path, header,
			Span<const std::byte>{ payload.data(), payload.size() },
			Span<const Span<const std::byte>>{ bulks, 1 });
	}
}

// モジュール宣言(登録 + 静的リンクアンカー + DLL 時のメモリオーバーライド。詳細は ModuleManager.h)。
#include <ZnCore/Modules/ModuleManager.h>
ZEN_IMPLEMENT_MODULE(zen::DefaultModuleImpl, TextureCook)
