#pragma once
#include <ZnRhi/RhiTypes.h>
#include <ZnCore/Strings/String.h>
#include <cstdint>
#include <vector>

namespace zen::rhi
{
	/**
	* GPU メモリの用途別の内訳(Device::CollectVideoMemoryBreakdown)。
	*
	* 数字は 2 系統あり、混ぜて読まないこと:
	*  - **割当量**(categories / textures): リソースごとの確保サイズ。サブアロケートされたものはブロック内の区画。
	*  - **ヒープ量**(heaps): 実際に作ったヒープ・ブロックの大きさ。割当量との差はブロック内の空き(断片化)。
	* RenderGraph のエイリアス用ヒープに置いた Placed リソースは、同じメモリを時分割で共有するので
	* リソースを合計すると二重計上になる。これらは割当量に数えず、ヒープ量(aliasingHeapBytes)だけに出す。
	*
	* どちらも「確保した量」であって、**物理 VRAM に常駐している量ではない**(OS が退避していればシステムメモリにある)。
	* OS から見た使用量は status.usageBytes。
	*/
	enum class VideoMemoryCategory : uint8_t
	{
		ReadOnlyTexture,    // シェーダ読み取り専用のテクスチャ(ストリーミング対象になりうる)
		GpuWrittenTexture,  // RT / 深度 / UAV のテクスチャ(常駐優先度 High のプール)
		Buffer,             // GPU 専用バッファ
		UploadReadback,     // CPU から見えるバッファ(Upload / Readback)
		AccelStructResult,  // レイトレース加速構造の本体
		AccelStructScratch, // 加速構造のビルド用スクラッチ(再ビルドのため保持)
		Count
	};

	[[nodiscard]] constexpr const char8_t* GetVideoMemoryCategoryName(const VideoMemoryCategory category) noexcept
	{
		switch (category)
		{
		case VideoMemoryCategory::ReadOnlyTexture:    return u8"読み取り専用テクスチャ";
		case VideoMemoryCategory::GpuWrittenTexture:  return u8"RT/深度/UAV テクスチャ";
		case VideoMemoryCategory::Buffer:             return u8"バッファ";
		case VideoMemoryCategory::UploadReadback:     return u8"Upload/Readback バッファ";
		case VideoMemoryCategory::AccelStructResult:  return u8"加速構造(本体)";
		case VideoMemoryCategory::AccelStructScratch: return u8"加速構造(scratch)";
		case VideoMemoryCategory::Count:              break;
		}
		return u8"?";
	}

	struct VideoMemoryCategoryStats final
	{
		uint64_t allocatedBytes{ 0 };
		uint32_t count{ 0 };
	};

	/** テクスチャ 1 枚(上位 N 件の表示用)。 */
	struct VideoMemoryTextureEntry final
	{
		String name{};
		VideoMemoryCategory category{ VideoMemoryCategory::ReadOnlyTexture };
		uint32_t width{ 0 };
		uint32_t height{ 0 };
		uint16_t depthOrArraySize{ 1 };
		TextureDimension dimension{ TextureDimension::Texture2D };
		TextureFormat format{ TextureFormat::Undefined };
		uint8_t numMipLevels{ 1 };
		uint64_t allocatedBytes{ 0 };
		/**
		* 最も細かい mip を 1 段 / 2 段省いた場合の理論削減量[bytes](読み取り専用テクスチャのみ。それ以外と
		* 省けない(mip が足りない)ものは 0)。サイズは D3D12 の配置要件で測った差分で、
		* **画質上その mip が要らないことは意味しない**(要るかどうかは要求 mip の集計で判断する)。
		*/
		uint64_t savingDropOneMip{ 0 };
		uint64_t savingDropTwoMips{ 0 };
	};

	/** バッファ・加速構造 1 個(上位 N 件の表示用)。 */
	struct VideoMemoryBufferEntry final
	{
		String name{};
		VideoMemoryCategory category{ VideoMemoryCategory::Buffer };
		uint64_t allocatedBytes{ 0 };
	};

	struct VideoMemoryHeapStats final
	{
		/** D3D12MA 既定プール(DEFAULT)のブロック量。読み取り専用テクスチャ・バッファ・加速構造が混在する。 */
		uint64_t defaultPoolBlockBytes{ 0 };
		uint64_t defaultPoolAllocatedBytes{ 0 };
		/** RT/深度/UAV テクスチャ用プール(GpuWrittenTextures)のブロック量。 */
		uint64_t gpuWrittenPoolBlockBytes{ 0 };
		uint64_t gpuWrittenPoolAllocatedBytes{ 0 };
		/** Upload / Readback のブロック量(トランジェントリングを含む)。 */
		uint64_t uploadReadbackBlockBytes{ 0 };
		/** エイリアス用ヒープ(RenderGraph のトランジェント。CreateHeap)。 */
		uint64_t aliasingHeapBytes{ 0 };
		uint32_t aliasingHeapCount{ 0 };
		/** 予約テクスチャのタイル置き場(CreateTileHeap)。予約テクスチャの割当量 = マップ中のタイル数 × 64 KB。 */
		uint64_t tileHeapBytes{ 0 };
		uint32_t tileHeapCount{ 0 };
		uint32_t reservedTextureCount{ 0 };
		/** エイリアス用ヒープ上の Placed テクスチャ数(割当量には数えていない)。 */
		uint32_t placedTextureCount{ 0 };
		/** D3D12MA 外で作られたテクスチャ(スワップチェーン等。サイズ不明のため数だけ)。 */
		uint32_t externalTextureCount{ 0 };
	};

	struct VideoMemoryBreakdown final
	{
		VideoMemoryStatus status{};
		VideoMemoryCategoryStats categories[static_cast<size_t>(VideoMemoryCategory::Count)]{};
		VideoMemoryHeapStats heaps{};
		/** 割当量の大きい順(要求した件数まで)。 */
		std::vector<VideoMemoryTextureEntry> topTextures{};
		/** 割当量の大きいバッファ・加速構造(要求した件数まで)。 */
		std::vector<VideoMemoryBufferEntry> topBuffers{};
		/** 読み取り専用テクスチャ全体で、最も細かい mip を 1 段 / 2 段省いた場合の理論削減量の合計。 */
		uint64_t readOnlyTextureSavingDropOneMip{ 0 };
		uint64_t readOnlyTextureSavingDropTwoMips{ 0 };

		[[nodiscard]] const VideoMemoryCategoryStats& Category(const VideoMemoryCategory category) const noexcept
		{
			return categories[static_cast<size_t>(category)];
		}
	};
}
