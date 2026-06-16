#include <ZnCore/Misc/Paths.h>
#include <ZnFileSystem/FileHandle.h>
#include <ZnFileSystem/IFileProvider.h>
#include <ZnRenderCore/RenderGraph/RenderGraph.h>
#include <ZnRenderCore/RenderGraph/RenderGraphPool.h>
#include <ZnRhi/Rhi.h>
#include <gtest/gtest.h>

#include <cstddef>
#include <memory>
#include <span>
#include <string>
#include <vector>

namespace zen::test
{
	namespace
	{
		class RenderGraphTest : public ::testing::Test
		{
		protected:
			void SetUp() override
			{
				_device = rhi::CreateDevice(rhi::DeviceDesc{ .validationLevel = rhi::ValidationLevel::Disabled });
				if (!_device)
				{
					GTEST_SKIP() << "RHI device is not available.";
				}
				_pool = std::make_unique<RenderGraphResourcePool>(*_device);
			}

			[[nodiscard]] rhi::Device& Device() { return *_device; }
			[[nodiscard]] RenderGraphResourcePool& Pool() { return *_pool; }

			[[nodiscard]] static rhi::TextureDesc ColorDesc()
			{
				rhi::TextureDesc desc{};
				desc.width = 64;
				desc.height = 64;
				desc.format = rhi::TextureFormat::R8G8B8A8_Unorm;
				desc.usage = rhi::TextureUsage::RenderTarget | rhi::TextureUsage::ShaderResource | rhi::TextureUsage::CopySource;
				return desc;
			}

			[[nodiscard]] static rhi::BufferDesc BufferDesc()
			{
				return rhi::BufferDesc
				{
					.sizeInBytes = 256,
					.usage = rhi::BufferUsage::UnorderedAccess | rhi::BufferUsage::ShaderResource,
					.memory = rhi::MemoryAccess::GpuOnly,
					.debugName = u8"RenderGraphTestBuffer"
				};
			}

			[[nodiscard]] static rhi::TextureHandle ImportedTextureHandle(uint32_t index)
			{
				return rhi::TextureHandle{ .index = index, .generation = 1 };
			}

			[[nodiscard]] static rhi::BufferHandle ImportedBufferHandle(uint32_t index)
			{
				return rhi::BufferHandle{ .index = index, .generation = 1 };
			}

			[[nodiscard]] std::string Export(RenderGraph& graph, const char8_t* fileName)
			{
				IFileProvider& files{ IFileProvider::GetPhysicalProvider() };
				const Path outputDirectory{ PathOps::Combine(Paths::SavedDirectory(), u8"RenderCoreTests") };
				EXPECT_TRUE(files.MakeDirectoryTree(outputDirectory));
				const Path path{ PathOps::Combine(outputDirectory, fileName) };
				EXPECT_TRUE(graph.ExportJson(path.c_str()));

				std::unique_ptr<IFileHandle> file{ files.OpenRead(path) };
				EXPECT_TRUE(file != nullptr);
				if (!file)
				{
					return {};
				}

				const int64_t fileSize{ file->Size() };
				EXPECT_GT(fileSize, 0);
				std::vector<std::byte> bytes(static_cast<size_t>(fileSize));
				EXPECT_TRUE(file->ReadExactly(std::span<std::byte>{ bytes.data(), bytes.size() }));
				return std::string{ reinterpret_cast<const char*>(bytes.data()), bytes.size() };
			}

		private:
			std::unique_ptr<rhi::Device> _device{};
			std::unique_ptr<RenderGraphResourcePool> _pool{};
		};

		[[nodiscard]] bool Contains(const std::string& text, const char* pattern)
		{
			return text.find(pattern) != std::string::npos;
		}
	}

	TEST_F(RenderGraphTest, CompileCullsUnusedTransientWritePass)
	{
		RenderGraph graph{ Device(), Pool() };
		const RGBufferHandle scratch{ graph.CreateBuffer(u8"UnusedScratch", BufferDesc()) };

		graph.AddComputePass<int>(
			u8"UnusedWrite",
			[&](RenderGraphBuilder& builder, int& data)
			{
				data = 1;
				(void)builder.Write(scratch, rhi::PipelineAccess::UavCompute);
			},
			[](const RenderGraphRegistry&, const int&, rhi::CommandContext&) {});

		graph.Compile();
		const std::string json{ Export(graph, u8"cull_unused.json") };

		EXPECT_TRUE(Contains(json, "\"name\": \"UnusedWrite\""));
		EXPECT_TRUE(Contains(json, "\"culled\": true"));
		EXPECT_TRUE(Contains(json, "\"batches\": [\n  ]"));
	}

	TEST_F(RenderGraphTest, ImportedBackBufferWritesPresentEpilogueBarrier)
	{
		RenderGraph graph{ Device(), Pool() };
		const RGTextureHandle backBuffer{ graph.ImportTexture(
			u8"BackBuffer",
			ImportedTextureHandle(42),
			ColorDesc(),
			rhi::PipelineAccess::Undefined,
			rhi::PipelineAccess::Present) };

		graph.AddRasterPass<int>(
			u8"DrawBackBuffer",
			[&](RenderGraphBuilder& builder, int& data)
			{
				data = 7;
				(void)builder.UseColorTarget(backBuffer, rhi::RenderTargetAction::Clear_Store);
			},
			[](const RenderGraphRegistry&, const int&, rhi::CommandContext&) {});

		graph.Compile();
		const std::string json{ Export(graph, u8"present_epilogue.json") };

		EXPECT_TRUE(Contains(json, "\"name\": \"DrawBackBuffer\""));
		EXPECT_TRUE(Contains(json, "\"culled\": false"));
		EXPECT_TRUE(Contains(json, "\"scope\": \"epilogue\""));
		EXPECT_TRUE(Contains(json, "\"before\": \"Rtv\""));
		EXPECT_TRUE(Contains(json, "\"after\": \"Present\""));
	}

	TEST_F(RenderGraphTest, AsyncComputeReadAfterGraphicsWriteAddsQueueWait)
	{
		RenderGraph graph{ Device(), Pool() };
		RGTextureHandle texture{ graph.ImportTexture(
			u8"SharedTexture",
			ImportedTextureHandle(43),
			ColorDesc(),
			rhi::PipelineAccess::Undefined,
			rhi::PipelineAccess::Undefined) };
		const RGBufferHandle output{ graph.ImportBuffer(
			u8"ComputeOutput",
			ImportedBufferHandle(44),
			BufferDesc(),
			rhi::PipelineAccess::Undefined,
			rhi::PipelineAccess::UavCompute) };

		graph.AddRasterPass<int>(
			u8"GraphicsWrite",
			[&](RenderGraphBuilder& builder, int& data)
			{
				data = 1;
				texture = builder.UseColorTarget(texture, rhi::RenderTargetAction::Clear_Store);
			},
			[](const RenderGraphRegistry&, const int&, rhi::CommandContext&) {});

		graph.AddAsyncComputePass<int>(
			u8"ComputeRead",
			[&](RenderGraphBuilder& builder, int& data)
			{
				data = 2;
				(void)builder.Read(texture, rhi::PipelineAccess::SrvCompute);
				(void)builder.Write(output, rhi::PipelineAccess::UavCompute);
			},
			[](const RenderGraphRegistry&, const int&, rhi::CommandContext&) {});

		graph.Compile();
		const std::string json{ Export(graph, u8"async_compute_wait.json") };

		EXPECT_TRUE(Contains(json, "\"name\": \"GraphicsWrite\""));
		EXPECT_TRUE(Contains(json, "\"name\": \"ComputeRead\""));
		EXPECT_TRUE(Contains(json, "\"queue\": \"Graphics\", \"passes\": [\"P0\"], \"waitsOn\": []"));
		EXPECT_TRUE(Contains(json, "\"queue\": \"Compute\", \"passes\": [\"P1\"], \"waitsOn\": [\"batch0\"]"));
		EXPECT_TRUE(Contains(json, "\"scope\": \"handoff\", \"batch\": \"batch0\""));
		EXPECT_TRUE(Contains(json, "\"before\": \"Rtv\""));
		EXPECT_TRUE(Contains(json, "\"after\": \"SrvCompute\""));
	}
}
