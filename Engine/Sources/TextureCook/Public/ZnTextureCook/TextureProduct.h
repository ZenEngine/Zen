#pragma once
#include <ZnAsset/ProductBlob.h>
#include <ZnCore/Reflection/TypeInfo.h>
#include <ZnCore/Misc/Guid.h>
#include <ZnCore/Containers/Span.h>
#include <cstddef>
#include <cstdint>

namespace zen
{
	/** テクスチャ product の asset 型 ID(C# Texture2DAsset の [AssetType] と一致させること)。"TEX2"。 */
	inline constexpr uint32_t kTexture2DAssetTypeId{ 0x32584554u };

	/** ピクセル形式(rhi::TextureFormat とは独立=直列化安定コード。product の format 欄の意味)。 */
	enum class TextureProductFormat : uint32_t
	{
		Rgba8Unorm = 0,
		Bc7Unorm = 1,
		Bc1Unorm = 2, // RGB(+1bit alpha)。既定・不透明色
		Bc3Unorm = 3, // RGBA。既定・アルファ付き
		Bc5Unorm = 4, // RG 2ch。法線(Z はシェーダで再構成)
	};

	/**
	* テクスチャ product の wire 宣言(AssetSystemV2 §5。この POD 宣言 = レイアウトの単一真実)。
	* 書き手は native cooker(WriteTextureProduct=ProductBlobBuilder 相当)、読み手は ResTexture
	* (ProductBlobView::Open 直読み)。ピクセル本体は blob に埋めず bulk チャンク参照。
	* レイアウト変更 = ProductVersion が変わり旧 cooked は Open 失敗 → 再 cook。
	*/
	ZNSTRUCT(Product)
	struct TextureProduct final
	{
		ZNPROPERTY(Field = 1)
		uint32_t width{ 0 };

		ZNPROPERTY(Field = 2)
		uint32_t height{ 0 };

		ZNPROPERTY(Field = 3)
		uint32_t mipCount{ 0 };

		/** TextureProductFormat の数値(Bc7/Rgba8 等)。 */
		ZNPROPERTY(Field = 4)
		uint32_t format{ 0 };

		/** アルベド等の sRGB フラグ(SRV を sRGB として読む)。 */
		ZNPROPERTY(Field = 5)
		bool srgb{ false };

		/** ピクセル本体(全 mip 連結)の bulk チャンク。 */
		ZNPROPERTY(Field = 6)
		uint32_t pixelChunk{ 0 };
	};

	/**
	* テクスチャ product .znasset を書き出す(native cooker 用)。メタは product blob('ZPRB')、
	* ピクセル本体は bulk。ResTexture は ProductBlobView<TextureProduct> で直読みする(中間構造体なし)。
	*/
	[[nodiscard]] bool WriteTextureProduct(
		const char8_t* path, const Guid& assetGuid,
		uint32_t width, uint32_t height, uint32_t mipCount, TextureProductFormat format, bool srgb,
		Span<const std::byte> pixels);
}
