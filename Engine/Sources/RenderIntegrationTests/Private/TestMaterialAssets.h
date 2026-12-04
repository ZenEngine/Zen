#pragma once
// テスト用のマテリアル資産(RenderIntegrationTests の中で共有する)。
// golden blob はここ 1 か所に置く: product の版(先頭の版ハッシュ)が変わったら、ここだけ直せば使っているテストが揃う。
#include <ZnAsset/AssetFile.h>
#include <ZnAsset/ProductBlob.h>
#include <ZnCore/Containers/Span.h>
#include <ZnEngine/Assets/Products/MaterialProduct.h>
#include <ZnEngine/Assets/ResMaterial.h>
#include <ZnEngine/Engine.products.generated.h>

#include <cstddef>
#include <cstdint>
#include <cstring>
#include <vector>

namespace zen::test
{
	// MaterialProductBlobTest / DynamicMaterialInstanceTest と同じ golden blob(テクスチャ欄 Albedo@24 = Color / Normal@28 = Normal)。
	inline constexpr char kGoldenMaterialHex[] =
		"505A52422237E4939800000020020000A800000008000000000000000100000002000000B0000000020000004001000002000000010000000000803E0300000004000000050000000600000007000000000000000800000090010000000000009001000003000000000000000000000000000000000000002002000000000000200200000000000000000000000000000000000000000000000000000900000025000000000000004341464542414245180000000000000044443333222211118888777766665555AAAA000000000000BBBB0000000000003001000006000000010002020000000000000000000000001C0000000000000001000000000000000200000000000000CCCC000000000000DDDD000000000000360100000600000003020000000000000000000000000000416C6265646F4E6F726D616C000000000807060504030201100F0E0D0C0B0A09800100000900000000000000010000001817161514131211201F1E1D1C1B1A1989010000040000000400000003000000526F7567686E65737354696E7400000001000000000000001817161514131211201F1E1D1C1B1A19000300000000003F0000003F0000003F0000000000000000010003000000000000000000000000000000000000000000000000000000803F0000803F0000803F000000000000000000FF00000000000000000000000000000000000000000000000000000000803F0000803F0000803F0000000000000000";
	/** golden のパラメータブロックの中の、Albedo のテクスチャ欄の位置(バイト)。 */
	inline constexpr uint32_t kGoldenMaterialAlbedoOffset{ 24 };

	[[nodiscard]] inline std::vector<std::byte> BytesFromHex(const char* hex)
	{
		const size_t length{ std::strlen(hex) };
		std::vector<std::byte> bytes{};
		bytes.reserve(length / 2);
		const auto nibble = [](const char c) -> uint8_t
		{
			return c >= 'A' ? static_cast<uint8_t>(c - 'A' + 10) : static_cast<uint8_t>(c - '0');
		};
		for (size_t i{ 0 }; i + 1 < length; i += 2)
		{
			bytes.push_back(static_cast<std::byte>((nibble(hex[i]) << 4) | nibble(hex[i + 1])));
		}
		return bytes;
	}

	/**
	* golden のマテリアル(+ ダミーの bulk。シェーダは PSO 生成に失敗して既定へ倒れる)を cooked .znasset として書く。
	* 登録(RegisterAssetPath)とロードは呼び手が行う。
	*/
	[[nodiscard]] inline bool WriteGoldenMaterialFile(const char8_t* const path, const Guid& guid)
	{
		const std::vector<std::byte> payload{ BytesFromHex(kGoldenMaterialHex) };
		std::vector<std::vector<std::byte>> storage{};
		storage.push_back(std::vector<std::byte>(32)); // パラメータブロック(Roughness / Tint / テクスチャ欄 2 つ)
		for (int32_t i{ 1 }; i < 9; ++i)
		{
			storage.push_back(std::vector<std::byte>(8, static_cast<std::byte>(0x40 + i)));
		}
		std::vector<Span<const std::byte>> bulks{};
		for (const std::vector<std::byte>& bulk : storage)
		{
			bulks.emplace_back(bulk.data(), bulk.size());
		}
		AssetFileHeader header{};
		header.assetGuid = guid;
		header.assetTypeId = ResMaterial::kTypeId;
		header.schemaVersion = ProductTraits<MaterialProduct>::kVersion;
		header.isProduct = true;
		return SaveAssetFile(path, header, Span<const std::byte>{ payload.data(), payload.size() },
			Span<const Span<const std::byte>>{ bulks.data(), bulks.size() });
	}
}
