#include <ZnRenderer/Diagnostics/GpuMemoryDump.h>
#include <ZnRenderer/RenderSystem.h>
#include <ZnRenderCore/RenderGraph/RenderGraphPool.h>
#include <ZnJson/JsonDocument.h>
#include <ZnCore/Misc/Paths.h>
#include <ZnRhi/Rhi.h>
#include <gtest/gtest.h>

#include <cstdint>
#include <filesystem>
#include <fstream>
#include <iterator>
#include <memory>
#include <string>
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
		GpuMemoryDumpInput input{};
		input.breakdown = &breakdown;
		input.transient = &transient;
		input.streaming = &streaming;
		input.frameIndex = 7;
		input.capturedAt = DateTime{ .year = 2026, .month = 10, .day = 8, .hour = 1, .minute = 2, .second = 3 };
		input.backend = String{ rhi::kBackendName };
		const String json{ BuildGpuMemoryDumpJson(input) };
		ASSERT_GT(json.Len(), 0u) << "JSON を組み立てられない";

		JsonDocument document{};
		ASSERT_TRUE(document.Parse(json.ToView())) << AsChar(document.GetError().data());
		const JsonValue root{ document.Root() };
		EXPECT_EQ(root[u8"format"].AsString(), StringView{ u8"zen.gpu-memory" });
		EXPECT_EQ(root[u8"version"].AsInt64(), 1);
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

		gpu.DestroyBuffer(buffer);
		gpu.DestroyTexture(texture);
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
