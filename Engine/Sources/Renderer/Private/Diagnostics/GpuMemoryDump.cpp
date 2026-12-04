#include <ZnRenderer/Diagnostics/GpuMemoryDump.h>
#include <ZnJson/JsonSerializer.h>
#include <ZnRhi/RhiTypes.h>
#include <ZnCore/Console/Console.h>
#include <algorithm>
#include <cstdio>
#include <string_view>

// GPU メモリのダンプ(形式 "zen.gpu-memory" 版 2。版 2 = streaming.textures を追加)。読み手はエディタの VRAM ビュー(ZenEditor.Diagnostics)と AI。
// 形式を変えたら version を上げ、Docs/Design/GpuMemoryView.md §4 と読み手(GpuMemoryDumpParser)を同時に直す。
// 欄の名前はバックエンドの用語を使わない(D3D12 の「既定プール」は general、RT 用のプールは renderTarget …)。
namespace zen
{
	namespace
	{
		constexpr uint32_t kFormatVersion{ 2 };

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

		void Field(JsonWriter& writer, const char8_t* name, const double value)
		{
			writer.BeginField(name);
			writer.WriteDouble(value);
			writer.EndField();
		}

		[[nodiscard]] const char8_t* SetById(const CVarSetBy setBy) noexcept
		{
			switch (setBy)
			{
			case CVarSetBy::Constructor:  return u8"constructor";
			case CVarSetBy::Config:       return u8"config";
			case CVarSetBy::UserSettings: return u8"userSettings";
			case CVarSetBy::CommandLine:  return u8"commandLine";
			case CVarSetBy::Console:      return u8"console";
			}
			return u8"unknown";
		}

		// 撮影条件: 見積もりに使ったビューと、既定から設定された CVar。
		void WriteCapture(JsonWriter& writer, const GpuMemoryDumpInput& input)
		{
			writer.BeginField(u8"capture");
			writer.BeginObject();
			writer.BeginField(u8"views");
			writer.BeginArray();
			for (const TextureStreamer::ViewInfo& view : input.views)
			{
				writer.BeginObject();
				Field(writer, u8"width", static_cast<uint64_t>(view.width));
				Field(writer, u8"height", static_cast<uint64_t>(view.height));
				Field(writer, u8"outputWidth", static_cast<uint64_t>(view.outputWidth));
				Field(writer, u8"outputHeight", static_cast<uint64_t>(view.outputHeight));
				Field(writer, u8"cameraX", static_cast<double>(view.cameraX));
				Field(writer, u8"cameraY", static_cast<double>(view.cameraY));
				Field(writer, u8"cameraZ", static_cast<double>(view.cameraZ));
				Field(writer, u8"projectionScaleY", static_cast<double>(view.projectionScaleY));
				Field(writer, u8"orthographic", view.orthographic);
				writer.EndObject();
			}
			writer.EndArray();
			writer.EndField();
			if (input.capture != nullptr)
			{
				writer.BeginField(u8"changedCVars");
				writer.BeginArray();
				for (const GpuMemoryDumpCVar& cvar : input.capture->changedCVars)
				{
					writer.BeginObject();
					Field(writer, u8"name", cvar.name.ToView());
					Field(writer, u8"value", cvar.value.ToView());
					Field(writer, u8"setBy", cvar.setBy.ToView());
					writer.EndObject();
				}
				writer.EndArray();
				writer.EndField();
				Field(writer, u8"cvarWritesDeferred", input.capture->cvarWritesDeferred);
			}
			writer.EndObject();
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

	GpuMemoryDumpCapture CollectGpuMemoryDumpCapture()
	{
		GpuMemoryDumpCapture capture{};
		const ConsoleRegistry& registry{ ConsoleRegistry::Get() };
		registry.ForEachCVar([&capture](const ICVar& cvar)
			{
				if (cvar.GetSetBy() == CVarSetBy::Constructor || cvar.IsHidden())
				{
					return;
				}
				capture.changedCVars.push_back(GpuMemoryDumpCVar{ .name = String{ cvar.GetName() }, .value = cvar.GetValueString(),
					.setBy = String{ SetById(cvar.GetSetBy()) } });
			});
		// 登録順は静的初期化の順 = ビルドで変わる。名前順にして 2 つのダンプを行で比べられるようにする。
		std::sort(capture.changedCVars.begin(), capture.changedCVars.end(), [](const GpuMemoryDumpCVar& a, const GpuMemoryDumpCVar& b)
			{
				return std::u8string_view{ a.name.GetData(), a.name.Len() } < std::u8string_view{ b.name.GetData(), b.name.Len() };
			});
		capture.cvarWritesDeferred = registry.DeferredWriteCount() > 0;
		return capture;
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
		WriteCapture(writer, input);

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
			// 決定に効く設定(撮影条件)と収束の指標(3 つとも 0 = 落ち着いている)。
			Field(writer, u8"enabled", streaming.enabled);
			Field(writer, u8"poolLimitBytes", streaming.poolLimitBytes);
			Field(writer, u8"effectivePoolLimitBytes", streaming.effectivePoolLimitBytes);
			writer.BeginField(u8"forceTopMip");
			writer.WriteInt64(streaming.forceTopMip);
			writer.EndField();
			// プール上限に収めるために目標を粗くした数と、それで諦めた量(0 = 要求が上限に収まっている)。
			Field(writer, u8"budgetLimitedTextures", static_cast<uint64_t>(streaming.budgetLimitedTextures));
			Field(writer, u8"budgetShortfallBytes", streaming.budgetShortfallBytes);
			// 目標より細かく常駐している量(residentBytes の内数)。keepCachedMips = true ならキャッシュ、false なら追い出し待ち。
			Field(writer, u8"cachedBytes", streaming.cachedBytes);
			Field(writer, u8"keepCachedMips", streaming.keepCachedMips);
			Field(writer, u8"unsettledTextures", static_cast<uint64_t>(streaming.unsettledTextures));
			Field(writer, u8"pendingTails", static_cast<uint64_t>(streaming.pendingTails));
			Field(writer, u8"inFlightMips", static_cast<uint64_t>(streaming.inFlightMips));

			// ストリーミング中のテクスチャ(今マップしている量の大きい順・全件)。置き場はタイルヒープなので、
			// residentBytes の合計は上の residentBytes と一致し、tileHeapBytes 以下になる(最上位の textures とは重ならない)。
			writer.BeginField(u8"textures");
			writer.BeginArray();
			for (const TextureStreamer::TextureInfo& texture : input.streamedTextures)
			{
				const bool demanded{ texture.wantedMip != 0xFF };
				writer.BeginObject();
				Field(writer, u8"name", texture.name.ToView());
				// 資産の identity(Guid::ToString の表記 = 上位 64 bit・下位 64 bit の順の 16 進。資産由来でなければ空文字列)。
				const String assetId{ texture.assetId.IsValid() ? texture.assetId.ToString() : String{} };
				Field(writer, u8"assetId", assetId.ToView());
				// bindless の SRV 番号(この実行の中だけで意味がある。デバッグビューの数値の書き出しと突き合わせる)。
				Field(writer, u8"srv", static_cast<uint64_t>(texture.srvIndex));
				Field(writer, u8"width", static_cast<uint64_t>(texture.width));
				Field(writer, u8"height", static_cast<uint64_t>(texture.height));
				Field(writer, u8"mips", static_cast<uint64_t>(texture.mipCount));
				Field(writer, u8"format", StringView{ rhi::GetTextureFormatName(texture.format) });
				Field(writer, u8"fullBytes", texture.fullBytes);
				Field(writer, u8"residentBytes", texture.residentBytes);
				Field(writer, u8"residentMip", static_cast<uint64_t>(texture.residentMip));
				Field(writer, u8"tailMip", static_cast<uint64_t>(texture.tailMip));
				// 要求が無い(どのビューからも見えていない)ときは demanded = false で、wantedMip は mip tail の先頭を書く。
				// 見積もりは mip tail より粗い mip も返すが、mip tail は常に常駐するので tailMip で頭打ちにする
				// (residentMip ≤ tailMip と同じ範囲に揃える = 読み手が大小を比べられる)。
				Field(writer, u8"demanded", demanded);
				Field(writer, u8"wantedMip", static_cast<uint64_t>(demanded ? (std::min)(texture.wantedMip, texture.tailMip) : texture.tailMip));
				Field(writer, u8"wantedBytes", texture.wantedBytes);
				// 決定の目標(見積もり + 常駐要求が守る mip + ポリシー)。residentBytes − targetBytes が正 = 追い出し待ち。
				Field(writer, u8"targetMip", static_cast<uint64_t>(texture.targetMip));
				Field(writer, u8"targetBytes", texture.targetBytes);
				if (texture.requiredMip != 0xFF)
				{
					Field(writer, u8"requiredMip", static_cast<uint64_t>(texture.requiredMip)); // 常駐要求があるときだけ
				}
				if (texture.requester.valid)
				{
					// r.Streaming.TrackRequesters = 1 のときだけ: 一番細かい要求を出したインスタンスと見積もりの入力。
					const TextureStreamer::RequesterInfo& requester{ texture.requester };
					writer.BeginField(u8"requester");
					writer.BeginObject();
					const String meshAssetId{ requester.meshAssetId.IsValid() ? requester.meshAssetId.ToString() : String{} };
					Field(writer, u8"meshAssetId", meshAssetId.ToView());
					Field(writer, u8"view", static_cast<uint64_t>(requester.viewIndex));
					Field(writer, u8"subMesh", static_cast<uint64_t>(requester.subMesh));
					Field(writer, u8"materialSlot", static_cast<uint64_t>(requester.materialSlot));
					Field(writer, u8"worldX", static_cast<double>(requester.worldX));
					Field(writer, u8"worldY", static_cast<double>(requester.worldY));
					Field(writer, u8"worldZ", static_cast<double>(requester.worldZ));
					Field(writer, u8"boxSizeX", static_cast<double>(requester.boxSizeX));
					Field(writer, u8"boxSizeY", static_cast<double>(requester.boxSizeY));
					Field(writer, u8"boxSizeZ", static_cast<double>(requester.boxSizeZ));
					Field(writer, u8"maxScale", static_cast<double>(requester.maxScale));
					Field(writer, u8"distance", static_cast<double>(requester.distance));
					Field(writer, u8"uvDensity", static_cast<double>(requester.uvDensity));
					Field(writer, u8"uvSetMask", static_cast<uint64_t>(requester.uvSetMask));
					Field(writer, u8"uvScale", static_cast<double>(requester.uvScale));
					Field(writer, u8"subMeshBox", requester.subMeshBox);
					Field(writer, u8"pixelsPerUvUnit", static_cast<double>(requester.pixelsPerUvUnit));
					Field(writer, u8"inFrustum", requester.inFrustum);
					Field(writer, u8"occluded", requester.occluded);
					Field(writer, u8"requestCount", static_cast<uint64_t>(requester.requestCount));
					Field(writer, u8"inFrustumCount", static_cast<uint64_t>(requester.inFrustumCount));
					writer.EndObject();
					writer.EndField();
				}
				writer.EndObject();
			}
			writer.EndArray();
			writer.EndField();
			writer.EndObject();
			writer.EndField();
		}

		writer.EndObject();
		const JsonResult result{ writer.Finish() };
		return result ? result.text : String{};
	}
}
