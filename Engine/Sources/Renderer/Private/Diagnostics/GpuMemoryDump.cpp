#include <ZnRenderer/Diagnostics/GpuMemoryDump.h>
#include <ZnJson/JsonSerializer.h>
#include <ZnRhi/RhiTypes.h>
#include <algorithm>
#include <cstdio>

// GPU メモリのダンプ(形式 "zen.gpu-memory" 版 1)。読み手はエディタの VRAM ビュー(ZenEditor.Diagnostics)と AI。
// 形式を変えたら version を上げ、Docs/Design/GpuMemoryView.md §4 と読み手(GpuMemoryDumpParser)を同時に直す。
// 欄の名前はバックエンドの用語を使わない(D3D12 の「既定プール」は general、RT 用のプールは renderTarget …)。
namespace zen
{
	namespace
	{
		constexpr uint32_t kFormatVersion{ 1 };

		[[nodiscard]] const char8_t* CategoryId(const rhi::VideoMemoryCategory category) noexcept
		{
			switch (category)
			{
			case rhi::VideoMemoryCategory::ReadOnlyTexture:    return u8"readOnlyTexture";
			case rhi::VideoMemoryCategory::GpuWrittenTexture:  return u8"gpuWrittenTexture";
			case rhi::VideoMemoryCategory::Buffer:             return u8"buffer";
			case rhi::VideoMemoryCategory::UploadReadback:     return u8"uploadReadback";
			case rhi::VideoMemoryCategory::AccelStructResult:  return u8"accelStruct";
			case rhi::VideoMemoryCategory::AccelStructScratch: return u8"accelStructScratch";
			case rhi::VideoMemoryCategory::Count:              break;
			}
			return u8"unknown";
		}

		[[nodiscard]] const char8_t* DimensionId(const rhi::TextureDimension dimension) noexcept
		{
			switch (dimension)
			{
			case rhi::TextureDimension::Texture1D: return u8"1d";
			case rhi::TextureDimension::Texture2D: return u8"2d";
			case rhi::TextureDimension::Texture3D: return u8"3d";
			}
			return u8"unknown";
		}

		void Field(JsonWriter& writer, const char8_t* name, const uint64_t value)
		{
			writer.BeginField(name);
			writer.WriteUInt64(value);
			writer.EndField();
		}

		void Field(JsonWriter& writer, const char8_t* name, const StringView value)
		{
			writer.BeginField(name);
			writer.WriteString(value);
			writer.EndField();
		}

		void Field(JsonWriter& writer, const char8_t* name, const bool value)
		{
			writer.BeginField(name);
			writer.WriteBool(value);
			writer.EndField();
		}

		void WriteTransient(JsonWriter& writer, const RenderGraphResourcePool::MemoryStats& transient)
		{
			writer.BeginField(u8"transient");
			writer.BeginObject();
			Field(writer, u8"framesUntilHeapRelease", static_cast<uint64_t>(transient.framesUntilHeapRelease));
			Field(writer, u8"framesUntilEviction", static_cast<uint64_t>(transient.framesUntilEviction));

			writer.BeginField(u8"heaps");
			writer.BeginArray();
			for (const RenderGraphResourcePool::HeapMemoryStats& heap : transient.heaps)
			{
				writer.BeginObject();
				Field(writer, u8"index", static_cast<uint64_t>(heap.heapIndex));
				Field(writer, u8"sizeBytes", heap.sizeBytes);
				Field(writer, u8"peakUsedBytes", heap.peakUsedBytes);
				Field(writer, u8"liveAllocations", static_cast<uint64_t>(heap.liveAllocations));
				Field(writer, u8"idleFrames", static_cast<uint64_t>(heap.idleFrames));
				writer.EndObject();
			}
			writer.EndArray();
			writer.EndField();

			// 直近に終わったフレームの取得(論理リソース 1 回 = 1 件)。同じヒープの中で重なるので、合計は実メモリではない。
			writer.BeginField(u8"textures");
			writer.BeginArray();
			for (const RenderGraphResourcePool::TransientTextureMemoryStats& texture : transient.textures)
			{
				writer.BeginObject();
				Field(writer, u8"name", texture.name.ToView());
				Field(writer, u8"heapIndex", static_cast<uint64_t>(texture.heapIndex));
				Field(writer, u8"offsetBytes", texture.offsetInBytes);
				Field(writer, u8"sizeBytes", texture.sizeBytes);
				writer.EndObject();
			}
			writer.EndArray();
			writer.EndField();

			// Placed テクスチャの見出しのキャッシュ(使われなくなっても framesUntilEviction までは残る。名前は作ったときのもの)。
			writer.BeginField(u8"placedTextureCache");
			writer.BeginArray();
			for (const RenderGraphResourcePool::PlacedTextureMemoryStats& texture : transient.placedTextures)
			{
				writer.BeginObject();
				Field(writer, u8"name", texture.name.ToView());
				Field(writer, u8"heapIndex", static_cast<uint64_t>(texture.heapIndex));
				Field(writer, u8"offsetBytes", texture.offsetInBytes);
				Field(writer, u8"sizeBytes", texture.sizeBytes);
				Field(writer, u8"framesSinceUse", static_cast<uint64_t>(texture.framesSinceUse));
				writer.EndObject();
			}
			writer.EndArray();
			writer.EndField();

			// バッファはエイリアシングしない。ここに出るバッファは RHI の buffers にも(同じ名前で)含まれる = 足すと二重計上。
			writer.BeginField(u8"buffers");
			writer.BeginArray();
			for (const RenderGraphResourcePool::BufferMemoryStats& buffer : transient.buffers)
			{
				writer.BeginObject();
				Field(writer, u8"name", buffer.name.ToView());
				Field(writer, u8"sizeBytes", buffer.sizeBytes);
				Field(writer, u8"inUse", buffer.inUse);
				Field(writer, u8"framesSinceUse", static_cast<uint64_t>(buffer.framesSinceUse));
				writer.EndObject();
			}
			writer.EndArray();
			writer.EndField();

			writer.EndObject();
			writer.EndField();
		}
	}

	String BuildGpuMemoryDumpJson(const GpuMemoryDumpInput& input)
	{
		if (input.breakdown == nullptr)
		{
			return String{};
		}
		const rhi::VideoMemoryBreakdown& breakdown{ *input.breakdown };
		JsonWriter writer{};
		writer.BeginObject();
		Field(writer, u8"format", StringView{ u8"zen.gpu-memory" });
		Field(writer, u8"version", static_cast<uint64_t>(kFormatVersion));
		char capturedAt[32]{};
		std::snprintf(capturedAt, sizeof(capturedAt), "%04d-%02u-%02uT%02u:%02u:%02u",
			input.capturedAt.year, input.capturedAt.month, input.capturedAt.day,
			input.capturedAt.hour, input.capturedAt.minute, input.capturedAt.second);
		Field(writer, u8"capturedAt", StringView{ reinterpret_cast<const char8_t*>(capturedAt) });
		Field(writer, u8"frameIndex", input.frameIndex);
		Field(writer, u8"backend", input.backend.ToView());

		// OS から見たこのプロセスの使用量と予算(内訳に出ない分 = スワップチェーン・PSO・ディスクリプタ等も含む)。
		writer.BeginField(u8"os");
		writer.BeginObject();
		Field(writer, u8"budgetBytes", breakdown.status.budgetBytes);
		Field(writer, u8"usageBytes", breakdown.status.usageBytes);
		writer.EndObject();
		writer.EndField();

		// 用途別の割当量(リソースごとの確保サイズの合計)。
		writer.BeginField(u8"categories");
		writer.BeginArray();
		for (size_t index{ 0 }; index < static_cast<size_t>(rhi::VideoMemoryCategory::Count); ++index)
		{
			const auto category{ static_cast<rhi::VideoMemoryCategory>(index) };
			writer.BeginObject();
			Field(writer, u8"id", StringView{ CategoryId(category) });
			Field(writer, u8"label", StringView{ rhi::GetVideoMemoryCategoryName(category) });
			Field(writer, u8"allocatedBytes", breakdown.categories[index].allocatedBytes);
			Field(writer, u8"count", static_cast<uint64_t>(breakdown.categories[index].count));
			writer.EndObject();
		}
		writer.EndArray();
		writer.EndField();

		// ヒープ・ブロックの量(実際に確保した大きさ)。割当量との差はブロック内の空き。
		const rhi::VideoMemoryHeapStats& heaps{ breakdown.heaps };
		writer.BeginField(u8"blocks");
		writer.BeginObject();
		Field(writer, u8"generalBlockBytes", heaps.defaultPoolBlockBytes);
		Field(writer, u8"generalAllocatedBytes", heaps.defaultPoolAllocatedBytes);
		Field(writer, u8"renderTargetBlockBytes", heaps.gpuWrittenPoolBlockBytes);
		Field(writer, u8"renderTargetAllocatedBytes", heaps.gpuWrittenPoolAllocatedBytes);
		Field(writer, u8"uploadReadbackBlockBytes", heaps.uploadReadbackBlockBytes);
		Field(writer, u8"aliasingHeapBytes", heaps.aliasingHeapBytes);
		Field(writer, u8"aliasingHeapCount", static_cast<uint64_t>(heaps.aliasingHeapCount));
		Field(writer, u8"tileHeapBytes", heaps.tileHeapBytes);
		Field(writer, u8"tileHeapCount", static_cast<uint64_t>(heaps.tileHeapCount));
		Field(writer, u8"reservedTextureCount", static_cast<uint64_t>(heaps.reservedTextureCount));
		Field(writer, u8"placedTextureCount", static_cast<uint64_t>(heaps.placedTextureCount));
		Field(writer, u8"externalTextureCount", static_cast<uint64_t>(heaps.externalTextureCount));
		writer.EndObject();
		writer.EndField();

		// 確保した量の合計と、OS の使用量との差(内訳に出ない分)。
		const uint64_t accountedBytes{ heaps.defaultPoolBlockBytes + heaps.gpuWrittenPoolBlockBytes + heaps.uploadReadbackBlockBytes
			+ heaps.aliasingHeapBytes + heaps.tileHeapBytes };
		writer.BeginField(u8"summary");
		writer.BeginObject();
		Field(writer, u8"accountedBytes", accountedBytes);
		Field(writer, u8"unaccountedBytes",
			breakdown.status.usageBytes > accountedBytes ? breakdown.status.usageBytes - accountedBytes : uint64_t{ 0 });
		Field(writer, u8"readOnlyTextureSavingDropOneMipBytes", breakdown.readOnlyTextureSavingDropOneMip);
		Field(writer, u8"readOnlyTextureSavingDropTwoMipsBytes", breakdown.readOnlyTextureSavingDropTwoMips);
		writer.EndObject();
		writer.EndField();

		// テクスチャ(割当量の大きい順。予約テクスチャ = ストリーミングのタイルは tileHeap 側で数え、ここには出ない)。
		writer.BeginField(u8"textures");
		writer.BeginArray();
		for (const rhi::VideoMemoryTextureEntry& texture : breakdown.topTextures)
		{
			writer.BeginObject();
			Field(writer, u8"name", texture.name.ToView());
			Field(writer, u8"category", StringView{ CategoryId(texture.category) });
			Field(writer, u8"sizeBytes", texture.allocatedBytes);
			Field(writer, u8"width", static_cast<uint64_t>(texture.width));
			Field(writer, u8"height", static_cast<uint64_t>(texture.height));
			Field(writer, u8"depthOrArraySize", static_cast<uint64_t>(texture.depthOrArraySize));
			Field(writer, u8"mips", static_cast<uint64_t>(texture.numMipLevels));
			Field(writer, u8"format", StringView{ rhi::GetTextureFormatName(texture.format) });
			Field(writer, u8"dimension", StringView{ DimensionId(texture.dimension) });
			Field(writer, u8"savingDropOneMipBytes", texture.savingDropOneMip);
			writer.EndObject();
		}
		writer.EndArray();
		writer.EndField();

		// バッファ・加速構造(割当量の大きい順)。
		writer.BeginField(u8"buffers");
		writer.BeginArray();
		for (const rhi::VideoMemoryBufferEntry& buffer : breakdown.topBuffers)
		{
			writer.BeginObject();
			Field(writer, u8"name", buffer.name.ToView());
			Field(writer, u8"category", StringView{ CategoryId(buffer.category) });
			Field(writer, u8"sizeBytes", buffer.allocatedBytes);
			writer.EndObject();
		}
		writer.EndArray();
		writer.EndField();

		if (input.transient != nullptr)
		{
			WriteTransient(writer, *input.transient);
		}

		if (input.streaming != nullptr)
		{
			const TextureStreamer::Stats& streaming{ *input.streaming };
			writer.BeginField(u8"streaming");
			writer.BeginObject();
			Field(writer, u8"streamedTextures", static_cast<uint64_t>(streaming.streamedTextures));
			Field(writer, u8"requestedTextures", static_cast<uint64_t>(streaming.requestedTextures));
			Field(writer, u8"committedBytes", streaming.committedBytes);
			Field(writer, u8"residentBytes", streaming.residentBytes);
			Field(writer, u8"tileHeapBytes", streaming.tileHeapBytes);
			Field(writer, u8"tileHeapCount", static_cast<uint64_t>(streaming.tileHeapCount));
			Field(writer, u8"pendingReleases", static_cast<uint64_t>(streaming.pendingReleases));
			writer.EndObject();
			writer.EndField();
		}

		writer.EndObject();
		const JsonResult result{ writer.Finish() };
		return result ? result.text : String{};
	}
}
