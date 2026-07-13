#include <ZnTextureCook/CookedTexture.h>
#include <ZnAsset/AssetFile.h>
#include <ZnFileSystem/Archive.h>
#include <optional>
#include <utility>

namespace zen
{
	bool WriteCookedTexture(const char8_t* path, const Guid& assetGuid, const CookedTextureData& texture)
	{
		// meta payload(記述子)。ブロック/ピクセル本体は bulk。
		// schema v2: srgb フラグを追加(末尾)。v1 cooked は srgb=false 相当で読める。
		BinaryWriter writer{ 2 };
		uint32_t width{ texture.width };
		uint32_t height{ texture.height };
		uint32_t mipCount{ texture.mipCount };
		uint32_t format{ static_cast<uint32_t>(texture.format) };
		uint32_t srgb{ texture.srgb ? 1u : 0u };
		writer(width, height, mipCount, format, srgb);

		const Span<const std::byte> payload{ writer.GetData() };
		const Span<const std::byte> dataBulk{ texture.data.data(), texture.data.size() };
		const Span<const std::byte> bulks[1]{ dataBulk };

		AssetFileHeader header{};
		header.assetGuid = assetGuid;
		header.assetTypeId = kTexture2DAssetTypeId;
		header.schemaVersion = 2;
		return SaveAssetFile(path, header, payload, Span<const Span<const std::byte>>{ bulks, 1 });
	}

	bool ReadCookedTexture(const char8_t* path, CookedTextureData& outTexture)
	{
		std::optional<AssetFileHeader> header{ ReadAssetFileHeader(path) };
		if (!header || header->assetTypeId != kTexture2DAssetTypeId || header->bulkChunks.empty())
		{
			return false;
		}

		std::vector<std::byte> payload{};
		if (!ReadAssetPayload(path, *header, payload))
		{
			return false;
		}

		BinaryReader reader{ std::move(payload), 0, header->schemaVersion };
		uint32_t width{ 0 }, height{ 0 }, mipCount{ 0 }, format{ 0 };
		reader(width, height, mipCount, format);
		uint32_t srgb{ 0 };
		if (header->schemaVersion >= 2)
		{
			reader(srgb); // v1 cooked には無い(srgb=false 相当)
		}
		if (reader.HasError())
		{
			return false;
		}

		if (!ReadAssetBulkChunk(path, header->bulkChunks[0], outTexture.data))
		{
			return false;
		}
		outTexture.width = width;
		outTexture.height = height;
		outTexture.mipCount = mipCount;
		outTexture.format = static_cast<CookedTextureFormat>(format);
		outTexture.srgb = (srgb != 0);
		return true;
	}
}

// 静的リンクアンカー(ビルドシステムが /INCLUDE で参照する。詳細は ModuleBoilerplate.h)。
#include <ZnCore/Modules/ModuleBoilerplate.h>
ZEN_MODULE_BOILERPLATE(TextureCook)
