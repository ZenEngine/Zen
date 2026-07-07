#pragma once
#include <ZnCore/Misc/Guid.h>
#include <cstdint>
#include <vector>

namespace zen
{
	/** cooked テクスチャの asset 型 ID(C# Texture2DAsset の [AssetType] と一致させること)。"TEX2"。 */
	inline constexpr uint32_t kTexture2DAssetTypeId{ 0x32584554u };

	/** cooked テクスチャのピクセル形式(rhi::TextureFormat とは独立=直列化安定コード)。 */
	enum class CookedTextureFormat : uint32_t
	{
		Rgba8Unorm = 0,
		Bc7Unorm = 1,
		Bc1Unorm = 2, // RGB(+1bit alpha)。既定・不透明色
		Bc3Unorm = 3, // RGBA。既定・アルファ付き
		Bc5Unorm = 4, // RG 2ch。法線(Z はシェーダで再構成)
	};

	/** cooked テクスチャ(直列化形)。metadata は payload、ブロック/ピクセル本体は bulk。 */
	struct CookedTextureData final
	{
		uint32_t width{ 0 };
		uint32_t height{ 0 };
		uint32_t mipCount{ 1 };
		CookedTextureFormat format{ CookedTextureFormat::Bc7Unorm };
		bool srgb{ false }; // true=sRGB としてサンプル(アルベド等)。法線/データは false。
		std::vector<std::byte> data{}; // mip0 のブロック(BC7)または生ピクセル(RGBA8)
	};

	/** cooked テクスチャ .znasset を書き出す(MeshCook の WriteMeshAssetFile と同型)。 */
	[[nodiscard]] bool WriteCookedTexture(const char8_t* path, const Guid& assetGuid, const CookedTextureData& texture);

	/** cooked テクスチャ .znasset を読む。型ID/必須 bulk を検証。失敗で false。 */
	[[nodiscard]] bool ReadCookedTexture(const char8_t* path, CookedTextureData& outTexture);
}
