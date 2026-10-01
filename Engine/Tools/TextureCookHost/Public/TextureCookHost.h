#pragma once
// Zen-TextureCookHost.dll の C ABI。エディタが読んだソースピクセル(メモリ上)を受け取り、
// mip 生成 + ブロック圧縮(BC1/3/5/7/6H・Intel ISPC)して runtime 用 cooked .znasset を書く。
// エディタ(C#)は TextureCooker.cs から P/Invoke し、CLI(Zen-TextureCooker.exe)は薄いラッパとして同じ関数を呼ぶ。
//
// 契約:
//  - 圧縮の意味づけ(Compression/sRGB/AddressMode/MipGen)は呼び出し側(C# TextureAsset)が決めて値で渡す。
//    本 DLL はアセット payload を読まない(AssetSystemV2: source は C# 閉域)。
//  - スレッド契約: 各関数は**再入可能**。呼び出しごとの状態しか持たず、別テクスチャなら複数スレッドから
//    同時に呼べる。1 回の呼び出し内部でもブロック行を複数スレッドへ分割して圧縮する(threadCount)。
//    同じ出力パスへ同時に書くのは呼び出し側の責任で避けること。
//  - 出力バイト列は分割数に依存しない(ブロック単位の決定的エンコード)。
#include <stdint.h>

#if defined(ZEN_TEXTURECOOKHOST_EXPORTS)
	#define ZEN_TEXTURECOOKHOST_API __declspec(dllexport)
#elif defined(_WIN32)
	#define ZEN_TEXTURECOOKHOST_API __declspec(dllimport)
#else
	#define ZEN_TEXTURECOOKHOST_API
#endif

#ifdef __cplusplus
extern "C"
{
#endif

	/** ログ行の受け口。level: 0=info / 1=warn / 2=error。line は UTF-8・改行なし。呼び出しスレッド = cook スレッド。 */
	typedef void (*ZenTexLogFn)(void* user, int level, const char* line);

	/** ソースピクセル形式(C# TextureSourceFormat / 旧 CLI --srcformat と 1 対 1)。 */
	enum ZenTextureSourceFormat
	{
		ZenTextureSourceFormat_Rgba8 = 0,
		ZenTextureSourceFormat_G8 = 1,
		ZenTextureSourceFormat_G16 = 2,
		ZenTextureSourceFormat_Rgba16 = 3,
		ZenTextureSourceFormat_Rgba16F = 4,
		ZenTextureSourceFormat_Rgba32F = 5,
	};

	/** 意味圧縮(C# TextureCompression / 旧 CLI --compression)。 */
	enum ZenTextureCompression
	{
		ZenTextureCompression_BaseColor = 0,
		ZenTextureCompression_NormalMap = 1,
		ZenTextureCompression_PackedMask = 2,
		ZenTextureCompression_Hdr = 3,
		ZenTextureCompression_Uncompressed = 4,
		ZenTextureCompression_Grayscale = 5, // 単チャンネル(R)→ BC4
	};

	/** mip 生成方式(旧 CLI --mipgen none|average|coverage)。 */
	enum ZenTextureMipGen
	{
		ZenTextureMipGen_None = 0,
		ZenTextureMipGen_Average = 1,
		ZenTextureMipGen_Coverage = 2,
	};

	/** 2D テクスチャ cook の記述。将来の追加は末尾へ(size で互換判定)。 */
	typedef struct ZenTexture2DCookDesc
	{
		uint32_t size;                 // sizeof(ZenTexture2DCookDesc)
		uint32_t width;                // ソース幅(px)。0 不可
		uint32_t height;               // ソース高さ(px)。0 不可
		uint32_t sourceFormat;         // ZenTextureSourceFormat
		uint32_t compression;          // ZenTextureCompression
		uint32_t mipGen;               // ZenTextureMipGen
		uint32_t addressMode;          // 0=wrap / 1=clamp / 2=mirror(product の wire 値へ透過)
		uint32_t srgb;                 // 0/1(呼び出し側が Compression から導出済み)
		uint32_t forceRgba8;           // 1 = 無圧縮 RGBA8 へ強制(旧 CLI --format rgba8。テスト用)
		float alphaCoverageThreshold;  // mipGen=Coverage のしきい値(0..1)
		uint32_t threadCount;          // 圧縮の並列数。0 = 自動(論理コア数)/ 1 = 直列
		uint8_t assetGuid[16];         // 出力ヘッダの guid(low u64 LE, high u64 LE = zen::Guid の memcpy)
		float compressionQuality;      // BC7 の符号化強度(0 = 最速 .. 1 = 既定の品質)。旧サイズの呼び出し側 = 1
		uint32_t maxSize;              // 0 = 無制限。それ以外は長辺がこの値以下になるまで半分にしてから焼く
		uint32_t flipGreenChannel;     // 1 = G を反転(255 - G)してから焼く(OpenGL 流 ⇔ DirectX 流の法線マップ)。LDR 経路のみ・HDR は対象外
	} ZenTexture2DCookDesc;

	/**
	* 2D テクスチャを cook する。pixels = width*height*bpp(sourceFormat)以上のソースピクセル。
	* 戻り値 = 旧 exe と同じ終了コード: 0 成功 / 1 引数不正 / 4 ピクセル不足・mip 生成失敗 / 5 書き出し失敗 / 6 幅高さ不明。
	* log は null 可(その場合 stdout/stderr へ出す)。
	*/
	ZEN_TEXTURECOOKHOST_API int ZenCookTexture2D(
		const ZenTexture2DCookDesc* desc, const void* pixels, uint64_t pixelBytes,
		const char* outputPath, ZenTexLogFn log, void* logUser);

	/**
	* equirect(RGBA32F・密パック)→ 6 面 RGBA16F + mips のキューブ product を書く。
	* faceSize 0 = 自動。uncompressed 1 = RGBA16F のまま、0 = BC6H(UF16)。
	* 戻り値: 0 成功 / 1 引数不正 / 5 書き出し失敗 / 8 変換失敗。
	*/
	ZEN_TEXTURECOOKHOST_API int ZenCookTextureCube(
		const float* equirectRgba32f, uint32_t width, uint32_t height, uint32_t faceSize,
		uint32_t uncompressed, uint32_t threadCount, const uint8_t assetGuid[16],
		const char* outputPath, ZenTexLogFn log, void* logUser);

#ifdef __cplusplus
}
#endif
