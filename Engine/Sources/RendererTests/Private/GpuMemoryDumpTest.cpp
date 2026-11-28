#include <ZnRenderer/Diagnostics/GpuMemoryDump.h>
#include <ZnRenderer/RenderSystem.h>
#include "TestCVars.h"
#include <ZnRenderCore/RenderGraph/RenderGraphPool.h>
#include <ZnJson/JsonDocument.h>
#include <ZnCore/Misc/Paths.h>
#include <ZnRhi/Rhi.h>
#include <gtest/gtest.h>

#include <cstdint>
#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <iterator>
#include <memory>
#include <string>
#include <string_view>
#include <vector>

// GPU メモリのダンプ(Docs/Design/GpuMemoryView.md §4。読み手 = エディタの VRAM ビューと AI)の形式と中身。
// 実デバイスで名前付きのテクスチャ・バッファを作り、RenderGraph の一時テクスチャを置いて、ダンプを JSON として読み返す。
namespace zen::test
{
	namespace
	{
		[[nodiscard]] const JsonValue FindByName(const JsonValue& array, const StringView name)
		{
			for (size_t i = 0; i < array.Size(); ++i)
			{
				if (array[i][u8"name"].AsString() == name)
				{
					return array[i];
				}
			}
			return JsonValue{ array[u8"__missing__"] };
		}

		[[nodiscard]] std::unique_ptr<rhi::Device> CreateTestDevice()
		{
			return rhi::CreateDevice(
				rhi::DeviceDesc{ .validationLevel = rhi::ValidationLevel::DebugLayer, .rootSignature = zen::MakeGlobalRootSignatureDesc() });
		}
	}

	TEST(GpuMemoryDump, ListsNamedResourcesTransientHeapsAndTotals)
	{
		std::unique_ptr<rhi::Device> device{ CreateTestDevice() };
		if (!device)
		{
			GTEST_SKIP() << "RHI デバイスを生成できません。";
		}
		RenderSystem system{ std::move(device) };
		rhi::Device& gpu{ system.GetDevice() };

		// 名前付きの常駐リソース(読み取り専用テクスチャ 1 枚・GPU 専用バッファ 1 本)。
		rhi::TextureCreateDesc textureDesc{};
		textureDesc.width = 512;
		textureDesc.height = 256;
		textureDesc.format = rhi::TextureFormat::R8G8B8A8_Unorm;
		textureDesc.usage = rhi::TextureUsage::ShaderResource | rhi::TextureUsage::CopyDestination;
		textureDesc.debugName = u8"GpuMemoryDumpTestTexture";
		const rhi::TextureHandle texture{ gpu.CreateTexture(textureDesc) };
		ASSERT_TRUE(texture.IsValid());
		const rhi::BufferHandle buffer{ gpu.CreateBuffer(rhi::BufferDesc{ .sizeInBytes = 3u << 20,
			.usage = rhi::BufferUsage::ShaderResource, .memory = rhi::MemoryAccess::GpuOnly, .debugName = u8"GpuMemoryDumpTestBuffer" }) };
		ASSERT_TRUE(buffer.IsValid());

		// RenderGraph の一時テクスチャ(RenderSystem が持つプール)。2 枚を同時に置いてフレームを閉じる。
		RenderGraphResourcePool& pool{ system.GetTransientResourcePool() };
		rhi::TextureDesc transientDesc{};
		transientDesc.width = 1024;
		transientDesc.height = 1024;
		transientDesc.format = rhi::TextureFormat::R8G8B8A8_Unorm;
		transientDesc.usage = rhi::TextureUsage::RenderTarget | rhi::TextureUsage::ShaderResource;
		const RenderGraphResourcePool::TransientTexture first{ pool.AcquireTexture(transientDesc, u8"GpuMemoryDumpTestTransientA") };
		const RenderGraphResourcePool::TransientTexture second{ pool.AcquireTexture(transientDesc, u8"GpuMemoryDumpTestTransientB") };
		pool.ReleaseTexture(first.allocationId, rhi::PipelineAccess::Rtv);
		pool.ReleaseTexture(second.allocationId, rhi::PipelineAccess::Rtv);
		pool.EndFrame();

		const rhi::VideoMemoryBreakdown breakdown{ gpu.CollectVideoMemoryBreakdown(UINT32_MAX) };
		const RenderGraphResourcePool::MemoryStats transient{ pool.CollectMemoryStats() };
		const TextureStreamer::Stats streaming{ system.GetRenderTextureSystem().GetStreamer().GetStats() };
		const std::vector<TextureStreamer::TextureInfo> streamedTextures{ system.GetRenderTextureSystem().GetStreamer().CollectTextureInfos() };
		GpuMemoryDumpInput input{};
		input.breakdown = &breakdown;
		input.transient = &transient;
		input.streaming = &streaming;
		input.streamedTextures = streamedTextures;
		input.frameIndex = 7;
		input.capturedAt = DateTime{ .year = 2026, .month = 10, .day = 8, .hour = 1, .minute = 2, .second = 3 };
		input.backend = String{ rhi::kBackendName };
		const String json{ BuildGpuMemoryDumpJson(input) };
		ASSERT_GT(json.Len(), 0u) << "JSON を組み立てられない";

		JsonDocument document{};
		ASSERT_TRUE(document.Parse(json.ToView())) << AsChar(document.GetError().data());
		const JsonValue root{ document.Root() };
		EXPECT_EQ(root[u8"format"].AsString(), StringView{ u8"zen.gpu-memory" });
		EXPECT_EQ(root[u8"version"].AsInt64(), 2);
		EXPECT_EQ(root[u8"frameIndex"].AsInt64(), 7);
		EXPECT_EQ(root[u8"capturedAt"].AsString(), StringView{ u8"2026-10-08T01:02:03" });
		EXPECT_EQ(root[u8"categories"].Size(), static_cast<size_t>(rhi::VideoMemoryCategory::Count));

		// 名前付きの常駐リソースが全件の一覧に載り、サイズが確保量(≥ 要求量)になっている。
		const JsonValue textureEntry{ FindByName(root[u8"textures"], StringView{ u8"GpuMemoryDumpTestTexture" }) };
		ASSERT_TRUE(textureEntry.IsValid()) << "名前付きのテクスチャがダンプに無い";
		EXPECT_EQ(textureEntry[u8"category"].AsString(), StringView{ u8"readOnlyTexture" });
		EXPECT_GE(textureEntry[u8"sizeBytes"].AsInt64(), int64_t{ 512 * 256 * 4 });
		EXPECT_EQ(textureEntry[u8"width"].AsInt64(), 512);
		EXPECT_EQ(textureEntry[u8"format"].AsString(), StringView{ rhi::GetTextureFormatName(rhi::TextureFormat::R8G8B8A8_Unorm) });
		const JsonValue bufferEntry{ FindByName(root[u8"buffers"], StringView{ u8"GpuMemoryDumpTestBuffer" }) };
		ASSERT_TRUE(bufferEntry.IsValid()) << "名前付きのバッファがダンプに無い";
		EXPECT_EQ(bufferEntry[u8"category"].AsString(), StringView{ u8"buffer" });
		EXPECT_GE(bufferEntry[u8"sizeBytes"].AsInt64(), int64_t{ 3 } << 20);

		// 一覧の合計 = 用途別の割当量(全件を書いている = 上位だけで打ち切っていない)。
		int64_t textureSum{ 0 };
		for (size_t i = 0; i < root[u8"textures"].Size(); ++i)
		{
			textureSum += root[u8"textures"][i][u8"sizeBytes"].AsInt64();
		}
		int64_t categoryTextureSum{ 0 };
		for (size_t i = 0; i < root[u8"categories"].Size(); ++i)
		{
			const StringView id{ root[u8"categories"][i][u8"id"].AsString() };
			if (id == StringView{ u8"readOnlyTexture" } || id == StringView{ u8"gpuWrittenTexture" })
			{
				categoryTextureSum += root[u8"categories"][i][u8"allocatedBytes"].AsInt64();
			}
		}
		// 予約テクスチャ(ストリーミング)は一覧に出ず割当量にだけ入る。このテストは作っていないので一致する。
		EXPECT_EQ(textureSum, categoryTextureSum) << "テクスチャの一覧が全件になっていない";

		// RenderGraph の一時ヒープ: 大きさ ≥ ピーク = 同時に置いた 2 枚、取得した 2 枚の名前が載る。
		const JsonValue transientRoot{ root[u8"transient"] };
		ASSERT_TRUE(transientRoot.IsValid());
		ASSERT_GE(transientRoot[u8"heaps"].Size(), 1u);
		const JsonValue heap{ transientRoot[u8"heaps"][0] };
		EXPECT_EQ(heap[u8"peakUsedBytes"].AsInt64(), static_cast<int64_t>(first.sizeInBytes + second.sizeInBytes));
		EXPECT_GE(heap[u8"sizeBytes"].AsInt64(), heap[u8"peakUsedBytes"].AsInt64());
		EXPECT_TRUE(FindByName(transientRoot[u8"textures"], StringView{ u8"GpuMemoryDumpTestTransientA" }).IsValid());
		EXPECT_TRUE(FindByName(transientRoot[u8"textures"], StringView{ u8"GpuMemoryDumpTestTransientB" }).IsValid());

		// 確保した量の合計は、エイリアス用ヒープを含み、OS の使用量との差を「内訳外」として出す。
		const JsonValue blocks{ root[u8"blocks"] };
		EXPECT_GE(blocks[u8"aliasingHeapBytes"].AsInt64(), heap[u8"sizeBytes"].AsInt64());
		EXPECT_GE(blocks[u8"generalBlockBytes"].AsInt64(), blocks[u8"generalAllocatedBytes"].AsInt64());
		const JsonValue summary{ root[u8"summary"] };
		EXPECT_GE(summary[u8"accountedBytes"].AsInt64(), blocks[u8"aliasingHeapBytes"].AsInt64());
		EXPECT_TRUE(root[u8"streaming"].IsValid());
		EXPECT_EQ(root[u8"streaming"][u8"textures"].Size(), 0u) << "ストリーミング中のテクスチャを作っていないのに一覧にある";

		gpu.DestroyBuffer(buffer);
		gpu.DestroyTexture(texture);
	}

	// 撮影条件(capture)と、ストリーミング中のテクスチャの資産の id・目標・常駐要求の欄。JSON の組み立ては入力の構造体だけで
	// 決まるので、デバイス無しで確かめる(GPU の無い環境でも落ちる)。
	TEST(GpuMemoryDump, WritesCaptureConditionsAndStreamedTextureTargets)
	{
		// 既定から設定した CVar は載り、触っていない CVar は載らない。戻すと載らなくなる。
		const auto findCVar = [](const GpuMemoryDumpCapture& capture, const StringView name) -> const GpuMemoryDumpCVar*
			{
				for (const GpuMemoryDumpCVar& cvar : capture.changedCVars)
				{
					if (cvar.name.ToView() == name)
					{
						return &cvar;
					}
				}
				return nullptr;
			};
		// 同じ exe の先のテストがコンソールで設定していると最初から載っている(設定元は戻らない)ので、設定の前後の違いで見る。
		const auto stateOf = [&](const GpuMemoryDumpCapture& capture, const StringView name) -> std::u8string
			{
				const GpuMemoryDumpCVar* const cvar{ findCVar(capture, name) };
				return cvar != nullptr ? std::u8string{ cvar->value.c_str() } + u8"/" + cvar->setBy.c_str() : std::u8string{ u8"(無い)" };
			};
		const GpuMemoryDumpCapture before{ CollectGpuMemoryDumpCapture() };
		GpuMemoryDumpCapture capture{};
		{
			ScopedCVars cvars{};
			ASSERT_TRUE(cvars.Set(u8"r.Streaming.PoolSizeMB", u8"768"));
			capture = CollectGpuMemoryDumpCapture();
		}
		const GpuMemoryDumpCVar* const pool{ findCVar(capture, StringView{ u8"r.Streaming.PoolSizeMB" }) };
		ASSERT_NE(pool, nullptr) << "設定した CVar が撮影条件に無い";
		EXPECT_EQ(pool->setBy.ToView(), StringView{ u8"console" });
		EXPECT_EQ(std::strtod(reinterpret_cast<const char*>(pool->value.c_str()), nullptr), 768.0);
		// 触っていない CVar は設定の前後で変わらない。戻すと元の状態(載っていなかったなら載らない)。
		EXPECT_EQ(stateOf(capture, StringView{ u8"r.Streaming.DropDelayFrames" }), stateOf(before, StringView{ u8"r.Streaming.DropDelayFrames" }));
		EXPECT_EQ(stateOf(CollectGpuMemoryDumpCapture(), StringView{ u8"r.Streaming.PoolSizeMB" }), stateOf(before, StringView{ u8"r.Streaming.PoolSizeMB" }))
			<< "戻した CVar の状態が元に戻っていない";
		for (size_t i{ 1 }; i < capture.changedCVars.size(); ++i)
		{
			EXPECT_LT(std::u8string_view{ capture.changedCVars[i - 1].name.c_str() }, std::u8string_view{ capture.changedCVars[i].name.c_str() })
				<< "名前順になっていない";
		}

		const rhi::VideoMemoryBreakdown breakdown{};
		TextureStreamer::Stats streaming{};
		streaming.enabled = false;
		streaming.poolLimitBytes = 768ull << 20;
		streaming.forceTopMip = -1;
		streaming.unsettledTextures = 3;
		streaming.pendingTails = 2;
		streaming.inFlightMips = 1;
		streaming.budgetLimitedTextures = 5;
		streaming.budgetShortfallBytes = 320ull << 16;
		TextureStreamer::TextureInfo held{};
		held.name = String{ u8"Held" };
		held.assetId = Guid{ 0x46451ab61912f430ull, 0xa6ecfda68f6764bbull };
		held.mipCount = 11;
		held.tailMip = 4;
		held.residentMip = 0;
		held.wantedMip = 0xFF;
		held.targetMip = 0;
		held.requiredMip = 0;
		held.fullBytes = 86ull << 16;
		held.residentBytes = 86ull << 16;
		held.wantedBytes = 1ull << 16;
		held.targetBytes = 86ull << 16;
		TextureStreamer::TextureInfo procedural{};
		procedural.name = String{ u8"Procedural" };
		procedural.tailMip = 4;
		procedural.residentMip = 4;
		procedural.targetMip = 4;
		const TextureStreamer::TextureInfo textures[]{ held, procedural };
		const TextureStreamer::ViewInfo views[]{ TextureStreamer::ViewInfo{ .width = 1520, .height = 856, .outputWidth = 1920,
			.outputHeight = 1080, .cameraX = 1.5f, .cameraY = -2.0f, .cameraZ = 300.0f, .projectionScaleY = 1.25f, .orthographic = false } };
		GpuMemoryDumpInput input{};
		input.breakdown = &breakdown;
		input.streaming = &streaming;
		input.streamedTextures = textures;
		input.views = views;
		input.capture = &capture;
		const String json{ BuildGpuMemoryDumpJson(input) };
		JsonDocument document{};
		ASSERT_TRUE(document.Parse(json.ToView())) << AsChar(document.GetError().data());
		const JsonValue root{ document.Root() };

		const JsonValue captureNode{ root[u8"capture"] };
		ASSERT_EQ(captureNode[u8"views"].Size(), 1u);
		const JsonValue view{ captureNode[u8"views"][0] };
		EXPECT_EQ(view[u8"width"].AsInt64(), 1520);
		EXPECT_EQ(view[u8"height"].AsInt64(), 856);
		EXPECT_EQ(view[u8"outputWidth"].AsInt64(), 1920);
		EXPECT_EQ(view[u8"outputHeight"].AsInt64(), 1080);
		EXPECT_DOUBLE_EQ(view[u8"cameraX"].AsDouble(), 1.5);
		EXPECT_DOUBLE_EQ(view[u8"cameraY"].AsDouble(), -2.0);
		EXPECT_DOUBLE_EQ(view[u8"cameraZ"].AsDouble(), 300.0);
		EXPECT_DOUBLE_EQ(view[u8"projectionScaleY"].AsDouble(), 1.25);
		EXPECT_FALSE(view[u8"orthographic"].AsBool(true));
		const JsonValue cvarNode{ FindByName(captureNode[u8"changedCVars"], StringView{ u8"r.Streaming.PoolSizeMB" }) };
		ASSERT_TRUE(cvarNode.IsValid());
		EXPECT_EQ(cvarNode[u8"setBy"].AsString(), StringView{ u8"console" });
		EXPECT_FALSE(captureNode[u8"cvarWritesDeferred"].AsBool(true));

		const JsonValue streamingNode{ root[u8"streaming"] };
		EXPECT_FALSE(streamingNode[u8"enabled"].AsBool(true));
		EXPECT_EQ(streamingNode[u8"poolLimitBytes"].AsInt64(), int64_t{ 768 } << 20);
		EXPECT_EQ(streamingNode[u8"forceTopMip"].AsInt64(), -1);
		EXPECT_EQ(streamingNode[u8"unsettledTextures"].AsInt64(), 3);
		EXPECT_EQ(streamingNode[u8"pendingTails"].AsInt64(), 2);
		EXPECT_EQ(streamingNode[u8"inFlightMips"].AsInt64(), 1);
		EXPECT_EQ(streamingNode[u8"budgetLimitedTextures"].AsInt64(), 5);
		EXPECT_EQ(streamingNode[u8"budgetShortfallBytes"].AsInt64(), int64_t{ 320 } << 16);

		// 資産の id は Guid::ToString の表記(上位・下位の順)。資産由来でなければ空文字列。常駐要求が無ければ requiredMip の欄が無い。
		const JsonValue heldNode{ FindByName(streamingNode[u8"textures"], StringView{ u8"Held" }) };
		ASSERT_TRUE(heldNode.IsValid());
		EXPECT_EQ(heldNode[u8"assetId"].AsString(), StringView{ u8"a6ecfda6-8f67-64bb-4645-1ab61912f430" });
		EXPECT_FALSE(heldNode[u8"demanded"].AsBool(true));
		EXPECT_EQ(heldNode[u8"wantedBytes"].AsInt64(), int64_t{ 1 } << 16);
		EXPECT_EQ(heldNode[u8"targetMip"].AsInt64(), 0);
		EXPECT_EQ(heldNode[u8"targetBytes"].AsInt64(), int64_t{ 86 } << 16);
		ASSERT_TRUE(heldNode[u8"requiredMip"].IsValid());
		EXPECT_EQ(heldNode[u8"requiredMip"].AsInt64(), 0);
		const JsonValue proceduralNode{ FindByName(streamingNode[u8"textures"], StringView{ u8"Procedural" }) };
		ASSERT_TRUE(proceduralNode.IsValid());
		EXPECT_EQ(proceduralNode[u8"assetId"].AsString(), StringView{});
		EXPECT_FALSE(proceduralNode[u8"requiredMip"].IsValid()) << "常駐要求が無いのに requiredMip がある";
	}

	// ストリーミング中のテクスチャ(予約テクスチャ)は最上位の textures には出ず、streaming.textures に 1 枚ずつ載る
	// (全 mip の量・今置いている量・常駐 mip・要求 mip)。合計は streaming.residentBytes と一致する。
	TEST(GpuMemoryDump, ListsStreamedTexturesWithFullAndResidentBytes)
	{
		std::unique_ptr<rhi::Device> device{ CreateTestDevice() };
		if (!device)
		{
			GTEST_SKIP() << "RHI デバイスを生成できません。";
		}
		RenderSystem system{ std::move(device) };
		rhi::Device& gpu{ system.GetDevice() };
		TextureStreamer& streamer{ system.GetRenderTextureSystem().GetStreamer() };

		// 1024² RGBA8・11 段(mip 0..3 が個別タイル、残りが mip tail)。
		constexpr uint32_t kSize{ 1024 };
		constexpr uint32_t kMips{ 11 };
		std::vector<std::byte> pixels{};
		for (uint32_t mip{ 0 }, size{ kSize }; mip < kMips; ++mip, size = size > 1 ? size / 2 : 1)
		{
			pixels.resize(pixels.size() + static_cast<size_t>(size) * size * 4u, std::byte{ 0x40 });
		}
		const TextureStreamer::Created created{ streamer.TryCreate(TextureStreamer::CreateDesc{ .width = kSize, .height = kSize,
			.mipCount = kMips, .format = rhi::TextureFormat::R8G8B8A8_Unorm, .pixels = pixels, .debugName = u8"GpuMemoryDumpTestStreamed" }) };
		ASSERT_TRUE(created.texture.IsValid()) << "予約テクスチャを作れない";

		const auto dump = [&](JsonDocument& document) -> bool
			{
				const rhi::VideoMemoryBreakdown breakdown{ gpu.CollectVideoMemoryBreakdown(UINT32_MAX) };
				const TextureStreamer::Stats streaming{ streamer.GetStats() };
				const std::vector<TextureStreamer::TextureInfo> streamedTextures{ streamer.CollectTextureInfos() };
				GpuMemoryDumpInput input{};
				input.breakdown = &breakdown;
				input.streaming = &streaming;
				input.streamedTextures = streamedTextures;
				input.backend = String{ rhi::kBackendName };
				const String json{ BuildGpuMemoryDumpJson(input) };
				return json.Len() > 0 && document.Parse(json.ToView());
			};

		// 作った直後 = mip tail だけ。要求なし(demanded = false、wantedMip は mip tail の先頭)。
		{
			JsonDocument document{};
			ASSERT_TRUE(dump(document));
			const JsonValue root{ document.Root() };
			EXPECT_FALSE(FindByName(root[u8"textures"], StringView{ u8"GpuMemoryDumpTestStreamed" }).IsValid())
				<< "予約テクスチャが最上位の textures に出ている(タイルヒープと二重になる)";
			const JsonValue entry{ FindByName(root[u8"streaming"][u8"textures"], StringView{ u8"GpuMemoryDumpTestStreamed" }) };
			ASSERT_TRUE(entry.IsValid()) << "ストリーミング中のテクスチャが streaming.textures に無い";
			EXPECT_EQ(entry[u8"width"].AsInt64(), int64_t{ kSize });
			EXPECT_EQ(entry[u8"height"].AsInt64(), int64_t{ kSize });
			EXPECT_EQ(entry[u8"mips"].AsInt64(), int64_t{ kMips });
			EXPECT_EQ(entry[u8"format"].AsString(), StringView{ rhi::GetTextureFormatName(rhi::TextureFormat::R8G8B8A8_Unorm) });
			EXPECT_EQ(entry[u8"tailMip"].AsInt64(), 4);
			EXPECT_EQ(entry[u8"residentMip"].AsInt64(), 4);
			EXPECT_EQ(entry[u8"wantedMip"].AsInt64(), 4);
			EXPECT_FALSE(entry[u8"demanded"].AsBool());
			EXPECT_GT(entry[u8"residentBytes"].AsInt64(), 0);
			EXPECT_EQ(entry[u8"fullBytes"].AsInt64(),
				entry[u8"residentBytes"].AsInt64() + int64_t{ 85 } * static_cast<int64_t>(rhi::ReservedTileSizeInBytes));
			EXPECT_EQ(entry[u8"residentBytes"].AsInt64(), root[u8"streaming"][u8"residentBytes"].AsInt64());
		}

		// mip tail より粗い mip の要求(画面上で 1 px 相当)= 要求はあるが、wantedMip は mip tail の先頭で頭打ち。
		streamer.RequestByScreenSize(created.srvIndex, 1.0f);
		system.BeginRenderFrame();
		system.EndRenderFrame();
		{
			JsonDocument document{};
			ASSERT_TRUE(dump(document));
			const JsonValue entry{ FindByName(document.Root()[u8"streaming"][u8"textures"], StringView{ u8"GpuMemoryDumpTestStreamed" }) };
			ASSERT_TRUE(entry.IsValid());
			EXPECT_TRUE(entry[u8"demanded"].AsBool()) << "要求したのに demanded になっていない";
			EXPECT_EQ(entry[u8"wantedMip"].AsInt64(), 4) << "mip tail より粗い要求が頭打ちになっていない";
			EXPECT_EQ(entry[u8"residentMip"].AsInt64(), 4);
		}

		// mip 0 まで読み込む(描画フレームを回す)と、今置いている量 = 全 mip の量になる。
		for (int32_t frame{ 0 }; frame < 64 && streamer.GetTextureState(created.srvIndex).residentTopMip > 0; ++frame)
		{
			streamer.RequestByScreenSize(created.srvIndex, static_cast<float>(kSize));
			system.BeginRenderFrame();
			system.EndRenderFrame();
		}
		ASSERT_EQ(streamer.GetTextureState(created.srvIndex).residentTopMip, 0u);
		{
			JsonDocument document{};
			ASSERT_TRUE(dump(document));
			const JsonValue root{ document.Root() };
			const JsonValue entry{ FindByName(root[u8"streaming"][u8"textures"], StringView{ u8"GpuMemoryDumpTestStreamed" }) };
			ASSERT_TRUE(entry.IsValid());
			EXPECT_EQ(entry[u8"residentMip"].AsInt64(), 0);
			EXPECT_EQ(entry[u8"wantedMip"].AsInt64(), 0);
			EXPECT_TRUE(entry[u8"demanded"].AsBool());
			EXPECT_EQ(entry[u8"residentBytes"].AsInt64(), entry[u8"fullBytes"].AsInt64());
			EXPECT_LE(entry[u8"residentBytes"].AsInt64(), root[u8"blocks"][u8"tileHeapBytes"].AsInt64());
		}

		streamer.Release(created.texture);
	}

	// 実際の入口(gpu.memdump が呼ぶ RequestGpuMemoryDump → EndRenderFrame)でファイルが書かれ、
	// 個別の一覧が上位で打ち切られていない(作った名前付きバッファが全部載る)こと。
	TEST(GpuMemoryDump, RequestWritesFileAtEndOfRenderFrame)
	{
		std::unique_ptr<rhi::Device> device{ CreateTestDevice() };
		if (!device)
		{
			GTEST_SKIP() << "RHI デバイスを生成できません。";
		}
		RenderSystem system{ std::move(device) };
		rhi::Device& gpu{ system.GetDevice() };

		// 表示の「その他」や上位 N 件に収まらない数の名前付きバッファ。
		constexpr uint32_t kBufferCount{ 80 };
		std::vector<rhi::BufferHandle> buffers{};
		std::vector<String> bufferNames{};
		for (uint32_t i{ 0 }; i < kBufferCount; ++i)
		{
			const std::string name{ "GpuMemoryDumpE2EBuffer" + std::to_string(i) };
			bufferNames.push_back(String{ reinterpret_cast<const char8_t*>(name.c_str()) });
			buffers.push_back(gpu.CreateBuffer(rhi::BufferDesc{ .sizeInBytes = 64u << 10,
				.usage = rhi::BufferUsage::ShaderResource, .memory = rhi::MemoryAccess::GpuOnly, .debugName = bufferNames.back().GetData() }));
			ASSERT_TRUE(buffers.back().IsValid());
		}

		const String fileName{ u8"RendererTests_GpuMemoryDumpE2E" };
		const Path outPath{ PathOps::Combine(PathOps::Combine(Paths::ProjectSavedDirectory(), u8"GpuMemory"), u8"RendererTests_GpuMemoryDumpE2E.json") };
		const std::filesystem::path outFile{ std::u8string_view{ outPath.ToView().GetData(), outPath.ToView().Len() } };
		std::error_code ignored{};
		std::filesystem::remove(outFile, ignored); // 前回の残り(このテスト専用の名前)

		system.BeginRenderFrame();
		RenderGraphResourcePool& pool{ system.GetTransientResourcePool() };
		rhi::TextureDesc transientDesc{};
		transientDesc.width = 512;
		transientDesc.height = 512;
		transientDesc.format = rhi::TextureFormat::R8G8B8A8_Unorm;
		transientDesc.usage = rhi::TextureUsage::RenderTarget | rhi::TextureUsage::ShaderResource;
		const RenderGraphResourcePool::TransientTexture transient{ pool.AcquireTexture(transientDesc, u8"GpuMemoryDumpE2ETransient") };
		pool.ReleaseTexture(transient.allocationId, rhi::PipelineAccess::Rtv);
		system.RequestGpuMemoryDump(fileName.ToView());
		EXPECT_FALSE(std::filesystem::exists(outFile)) << "要求しただけで書いている(フレームの終わりで書く契約)";
		const uint64_t frameIndex{ system.RenderFrameIndex() };
		system.EndRenderFrame();

		ASSERT_TRUE(std::filesystem::exists(outFile)) << "EndRenderFrame でダンプが書かれていない";
		std::ifstream stream{ outFile, std::ios::binary };
		const std::string text{ std::istreambuf_iterator<char>{ stream }, std::istreambuf_iterator<char>{} };
		stream.close();
		std::filesystem::remove(outFile, ignored);

		JsonDocument document{};
		ASSERT_TRUE(document.Parse(StringView{ reinterpret_cast<const char8_t*>(text.data()), text.size() })) << AsChar(document.GetError().data());
		const JsonValue root{ document.Root() };
		EXPECT_EQ(root[u8"format"].AsString(), StringView{ u8"zen.gpu-memory" });
		EXPECT_EQ(root[u8"frameIndex"].AsInt64(), static_cast<int64_t>(frameIndex));
		EXPECT_EQ(root[u8"backend"].AsString(), StringView{ rhi::kBackendName });
		for (const String& name : bufferNames)
		{
			EXPECT_TRUE(FindByName(root[u8"buffers"], name.ToView()).IsValid()) << AsChar(name.GetData()) << " がダンプに無い(一覧が打ち切られている)";
		}
		// 一時ヒープのピーク・取得は「いま終わったフレーム」の値(プールの EndFrame の後に書いている)。
		const JsonValue transientRoot{ root[u8"transient"] };
		ASSERT_GE(transientRoot[u8"heaps"].Size(), 1u);
		EXPECT_EQ(transientRoot[u8"heaps"][0][u8"peakUsedBytes"].AsInt64(), static_cast<int64_t>(transient.sizeInBytes));
		EXPECT_TRUE(FindByName(transientRoot[u8"textures"], StringView{ u8"GpuMemoryDumpE2ETransient" }).IsValid());

		// 要求は 1 回きり(次のフレームでは書かない)。
		system.BeginRenderFrame();
		system.EndRenderFrame();
		EXPECT_FALSE(std::filesystem::exists(outFile)) << "1 回の要求で 2 回書いている";

		for (const rhi::BufferHandle buffer : buffers)
		{
			gpu.DestroyBuffer(buffer);
		}
	}
}
