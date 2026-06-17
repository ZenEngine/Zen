#include <ZnAsset/AssetFile.h>
#include <ZnCore/Containers/Span.h>
#include <ZnFileSystem/FileHandle.h>
#include <ZnFileSystem/IFileProvider.h>
#include <cstring>

namespace zen
{
	namespace
	{
		// "ZNAS" (Zen Asset)
		constexpr uint32_t AssetMagic{ 0x53414E5Au };
		constexpr uint32_t AssetHeaderVersion{ 1 };

		/**
		* ヘッダの固定長部分。この後ろに dependencies (Guid * dependencyCount) が続く。
		* パディングがファイルに混ざらないよう、全フィールドをuint32で定義する。
		*/
		struct FixedHeader final
		{
			uint32_t magic{ AssetMagic };
			uint32_t headerVersion{ AssetHeaderVersion };
			/** payloadの開始オフセット。ヘッダ拡張時は古いリーダーがここまで飛ばす。 */
			uint32_t headerSize{ 0 };
			uint32_t assetGuid[4]{};
			uint32_t assetTypeId{ 0 };
			uint32_t payloadVersion{ 0 };
			uint32_t dependencyCount{ 0 };
		};
		static_assert(sizeof(FixedHeader) == 40);

		void GuidToParts(const Guid& guid, uint32_t outParts[4])
		{
			std::memcpy(outParts, &guid, sizeof(Guid));
		}

		[[nodiscard]] Guid GuidFromParts(const uint32_t parts[4])
		{
			Guid guid{};
			std::memcpy(&guid, parts, sizeof(Guid));
			return guid;
		}

		[[nodiscard]] bool ValidateFixedHeader(const FixedHeader& fixedHeader)
		{
			return fixedHeader.magic == AssetMagic
				&& fixedHeader.headerVersion == AssetHeaderVersion
				&& fixedHeader.headerSize >= sizeof(FixedHeader) + fixedHeader.dependencyCount * sizeof(Guid);
		}
	}

	bool SaveAssetFile(const char8_t* path, const AssetFileHeader& header, const BinaryWriter& payload)
	{
		if (payload.HasError() || !header.assetGuid.IsValid())
		{
			return false;
		}

		std::unique_ptr<IFileHandle> file{ IFileProvider::GetPhysicalProvider().OpenWrite(path) };
		if (!file)
		{
			return false;
		}

		FixedHeader fixedHeader
		{
			.magic = AssetMagic,
			.headerVersion = AssetHeaderVersion,
			.headerSize = static_cast<uint32_t>(sizeof(FixedHeader) + header.dependencies.size() * sizeof(Guid)),
			.assetTypeId = header.assetTypeId,
			.payloadVersion = header.payloadVersion,
			.dependencyCount = static_cast<uint32_t>(header.dependencies.size())
		};
		GuidToParts(header.assetGuid, fixedHeader.assetGuid);

		if (!file->Write(zen::Span<const std::byte>{ reinterpret_cast<const std::byte*>(&fixedHeader), sizeof(fixedHeader) }))
		{
			return false;
		}
		if (!header.dependencies.empty()
			&& !file->Write(zen::Span<const std::byte>{ reinterpret_cast<const std::byte*>(header.dependencies.data()), header.dependencies.size() * sizeof(Guid) }))
		{
			return false;
		}

		const zen::Span<const std::byte> payloadData{ payload.GetData() };
		if (!payloadData.empty() && !file->Write(payloadData))
		{
			return false;
		}

		return true;
	}

	std::optional<AssetFileHeader> ReadAssetFileHeader(const char8_t* path)
	{
		std::unique_ptr<IFileHandle> file{ IFileProvider::GetPhysicalProvider().OpenRead(path) };
		if (!file || file->Size() < static_cast<int64_t>(sizeof(FixedHeader)))
		{
			return std::nullopt;
		}

		// ヘッダ部分だけを読む(payloadサイズに関わらず一定コスト)。
		FixedHeader fixedHeader{};
		if (!file->ReadExactly(zen::Span<std::byte>{ reinterpret_cast<std::byte*>(&fixedHeader), sizeof(fixedHeader) })
			|| !ValidateFixedHeader(fixedHeader)
			|| file->Size() < static_cast<int64_t>(fixedHeader.headerSize))
		{
			return std::nullopt;
		}

		AssetFileHeader header{};
		header.assetGuid = GuidFromParts(fixedHeader.assetGuid);
		header.assetTypeId = fixedHeader.assetTypeId;
		header.payloadVersion = fixedHeader.payloadVersion;

		if (fixedHeader.dependencyCount > 0)
		{
			header.dependencies.resize(fixedHeader.dependencyCount);
			if (!file->ReadExactly(zen::Span<std::byte>{ reinterpret_cast<std::byte*>(header.dependencies.data()), header.dependencies.size() * sizeof(Guid) }))
			{
				return std::nullopt;
			}
		}

		return header;
	}

	std::optional<BinaryReader> LoadAssetFile(const char8_t* path, AssetFileHeader& outHeader)
	{
		std::unique_ptr<IFileHandle> file{ IFileProvider::GetPhysicalProvider().OpenRead(path) };
		if (!file || file->Size() < static_cast<int64_t>(sizeof(FixedHeader)))
		{
			return std::nullopt;
		}

		std::vector<std::byte> data(static_cast<size_t>(file->Size()));
		if (!file->ReadExactly(data))
		{
			return std::nullopt;
		}

		FixedHeader fixedHeader{};
		std::memcpy(&fixedHeader, data.data(), sizeof(fixedHeader));
		if (!ValidateFixedHeader(fixedHeader) || data.size() < fixedHeader.headerSize)
		{
			return std::nullopt;
		}

		outHeader.assetGuid = GuidFromParts(fixedHeader.assetGuid);
		outHeader.assetTypeId = fixedHeader.assetTypeId;
		outHeader.payloadVersion = fixedHeader.payloadVersion;
		outHeader.dependencies.resize(fixedHeader.dependencyCount);
		if (fixedHeader.dependencyCount > 0)
		{
			std::memcpy(outHeader.dependencies.data(), data.data() + sizeof(FixedHeader), fixedHeader.dependencyCount * sizeof(Guid));
		}

		return BinaryReader{ std::move(data), fixedHeader.headerSize, fixedHeader.payloadVersion };
	}
}
