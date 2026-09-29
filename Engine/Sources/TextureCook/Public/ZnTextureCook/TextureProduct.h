#pragma once
#include <ZnAsset/AssetTypeNames.h> // 正典型名 / 導出 ID
#include <ZnAsset/ProductBlob.h>
#include <ZnCore/Reflection/TypeInfo.h>
#include <ZnCore/Misc/Guid.h>
#include <ZnCore/Containers/Span.h>
#include <cstddef>
#include <cstdint>

namespace zen
{
	// asset 型 ID は正典型名から導出する(ZnAsset/AssetTypeNames.h)。AssetTypeIds::kTexture2D / AssetTypeIds::kTextureCube。

	/** ピクセル形式(rhi::TextureFormat とは独立=直列化安定コード。product の format 欄の意味)。 */
	enum class TextureProductFormat : uint32_t
	{
		Rgba8Unorm = 0,
		Bc7Unorm = 1,
		Bc1Unorm = 2, // RGB(+1bit alpha)。既定・不透明色
		Bc3Unorm = 3, // RGBA。既定・アルファ付き
		Bc5Unorm = 4, // RG 2ch。法線(Z はシェーダで再構成)
		Rgba16Float = 5, // HDR 無圧縮(キューブの Compression=Uncompressed)
		Bc6HUfloat = 6,  // HDR 圧縮(キューブ既定。ispc_texcomp の BC6H UF16)
		Bc4Unorm = 7,    // R 1ch。単チャンネル役割(高さ/AO/Roughness 単体/マスク)。G/B は 0 で読める
	};

	/**
	* テクスチャ product の wire 宣言(AssetSystemV2 §5。この POD 宣言 = レイアウトの単一真実)。
	* 書き手は native cooker(WriteTextureProduct=BuildFlatProductBlob。span 無しのフラット product)、読み手は ResTexture
	* (ProductView::Open 直読み)。ピクセル本体は blob に埋めず bulk チャンク参照。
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

		/**
		* ピクセル本体の先頭 bulk チャンク。mip ごとに 1 チャンク: チャンク pixelChunk + i = mip i
		* (mip 単位でディスクから読めるように。テクスチャストリーミングが要る mip だけを後から読む。
		* Docs/Design/VideoMemoryBudget.md §8)。チャンク数 = mipCount。
		*/
		ZNPROPERTY(Field = 6)
		uint32_t pixelChunk{ 0 };

		/**
		* アドレスモード(TextureAddress の数値。0=Wrap/1=Clamp/2=Mirror)。アセット既定値で、
		* マテリアル側の per-sample override(MaterialProductTexture::addressOverride)が Inherit の
		* ときにブリッジ層(MaterialBindingCache)がこれを採用する。0=Wrap が従来挙動。
		*/
		ZNPROPERTY(Field = 7)
		uint8_t addressMode{ 0 };

		/** mip ごとのチャンク数(= mipCount。レイアウトの版上げを兼ねる: 旧形式 = 全 mip 1 チャンクは Open 失敗 → 再 cook)。 */
		ZNPROPERTY(Field = 8)
		uint32_t mipChunkCount{ 0 };
	};

	/**
	* 2D テクスチャ 1 mip の密パックバイト数(cooked の連結規約: BC は 4x4 ブロック行・4 未満も 1 ブロック)。
	* 書き手(WriteTextureProduct の mip 分割)と読み手(ResTexture)の共通の物差し。
	*/
	[[nodiscard]] size_t TextureProductMipByteSize(TextureProductFormat format, uint32_t width, uint32_t height) noexcept;

	/**
	* テクスチャ product .znasset を書き出す(native cooker 用)。メタは product blob('ZPRB')、
	* ピクセル本体は bulk。ResTexture は ProductView<TextureProduct> で直読みする(中間構造体なし)。
	*/
	[[nodiscard]] bool WriteTextureProduct(
		const char8_t* path, const Guid& assetGuid,
		uint32_t width, uint32_t height, uint32_t mipCount, TextureProductFormat format, bool srgb,
		uint8_t addressMode, Span<const std::byte> pixels);

	/**
	* キューブテクスチャ product の wire 宣言。equirect(.hdr/.exr)ソースを cook が 6 面へ変換した結果。
	* ピクセル bulk のレイアウト: face-major(+X,-X,+Y,-Y,+Z,-Z)× 各 face の mip 0..mipCount-1 連結
	* (= D3D12 のサブリソース順 arraySlice 外側・mip 内側と一致。アップロード側がそのまま回せる)。
	*/
	ZNSTRUCT(Product)
	struct TextureCubeProduct final
	{
		/** face 1 辺のピクセル数(正方形)。 */
		ZNPROPERTY(Field = 1)
		uint32_t faceSize{ 0 };

		ZNPROPERTY(Field = 2)
		uint32_t mipCount{ 0 };

		/** TextureProductFormat の数値(Rgba16Float 等)。 */
		ZNPROPERTY(Field = 3)
		uint32_t format{ 0 };

		/** ピクセル本体(face-major 連結)の bulk チャンク。 */
		ZNPROPERTY(Field = 4)
		uint32_t pixelChunk{ 0 };
	};

	/** キューブテクスチャ product .znasset を書き出す(native cooker 用)。読み手は ResTextureCube。 */
	[[nodiscard]] bool WriteTextureCubeProduct(
		const char8_t* path, const Guid& assetGuid,
		uint32_t faceSize, uint32_t mipCount, TextureProductFormat format,
		Span<const std::byte> pixels);
}
