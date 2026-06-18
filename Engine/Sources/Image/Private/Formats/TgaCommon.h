#pragma once
#include <cstdint>
namespace zen
{
	enum class TgaImageType : uint8_t
	{
		NoData = 0x00,          ///< 画像データが存在しない
		IndexColor = 0x01,		///< インデックスカラー(8bit,非圧縮)
		Rgb = 0x02,             ///< フルカラー(24bit,非圧縮)
		Gray = 0x03,            ///< グレー(非圧縮)
		IndexColorRle = 0x09,   ///< RLEのインデックスカラー
		RgbRle = 0x0A,          ///< RLEのフルカラー
		GrayRle = 0x0B,         ///< RLEのグレーカラー
	};

	namespace TgaImageTypeUtils
	{
		inline constexpr bool IsColor(TgaImageType imageType)
		{
			if ((imageType == TgaImageType::IndexColor) ||
				(imageType == TgaImageType::Rgb) ||
				(imageType == TgaImageType::IndexColorRle) ||
				(imageType == TgaImageType::RgbRle))
			{
				return true;
			}

			return false;
		}

		inline constexpr bool IsColorMapped(TgaImageType imageType)
		{
			if ((imageType == TgaImageType::IndexColor) || (imageType == TgaImageType::IndexColorRle))
			{
				return true;
			}

			return false;
		}

		inline constexpr bool IsRleEncoded(TgaImageType imageType)
		{
			if ((imageType == TgaImageType::IndexColorRle) ||
				(imageType == TgaImageType::RgbRle) ||
				(imageType == TgaImageType::GrayRle))
			{
				return true;
			}

			return false;
		}
	}

#pragma pack(push,1)
	struct TgaHeader final
	{
		uint8_t idLength;				///< イメージIDに含まれるバイト数。ゼロの場合はイメージを含まない。
		uint8_t colorMapType;			///< カラーマップが含まれているかどうか。0 or 1
		uint8_t imageType;			    ///< 画像タイプ
		uint16_t colorMapIndex;			///< カラーマップエントリの最初のインデックス
		uint16_t colorMapLength;		///< カラーマップのエントリの合計数
		uint8_t colorMapEntrySize;		///< カラーマップのエントリ辺りのビット数
		uint16_t imageOriginX;			///< X方向原点
		uint16_t imageOriginY;			///< Y方向原点
		uint16_t imageWidth;			///< 画像の幅
		uint16_t imageHeight;			///< 画像の高さ
		uint8_t bitsPerPixel;			///< ピクセル当たりのビット数
		uint8_t descripter;				///< ディスクリプタ
	};
	static_assert(sizeof(TgaHeader) == 18);
#pragma pack(pop)

	struct TgaFooter final
	{
		uint32_t extensionAreaOffset;
		uint32_t developperDirectoryOffset;
		char signature[16];
		char dotcharacter;
		char zeroTerminator;
	};
}