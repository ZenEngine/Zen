#pragma once
#include "TestImage.h"
#include <ZnRhi/Rhi.h>
#include <ZnCore/Math/Color.h>
#include <ZnCore/Misc/Paths.h>
#include <ZnFileSystem/IFileProvider.h>
#include <gtest/gtest.h>
#include <cstring>
#include <memory>
#include <string>

namespace zen::test
{
	/**
	* RHIテスト共通のフィクスチャ。
	* デバイスを生成し(機能フロア未達のハードウェアではテストをSKIP)、
	* テクスチャのリードバック等のヘルパーを提供する。
	*/
	class RhiTest : public ::testing::Test
	{
	public:
		void SetUp() override
		{
			_device = rhi::CreateDevice(rhi::DeviceDesc{ .validationLevel = rhi::ValidationLevel::Full });
			if (!_device)
			{
				GTEST_SKIP() << "RHIデバイスを生成できません(SM6.6/ResourceBindingTier3/EnhancedBarriers未対応)";
			}
		}

		[[nodiscard]] rhi::Device& Device() { return *_device; }

		template<typename T>
		[[nodiscard]] static std::span<const std::byte> AsBytes(const T& array)
		{
			return std::span<const std::byte>{ reinterpret_cast<const std::byte*>(array), sizeof(array) };
		}

		/** RGBA8のカラーターゲットを作成する(最適化クリア値をclearColorに合わせる)。 */
		[[nodiscard]] rhi::TextureHandle CreateColorTarget(uint32_t size, const LinearColor& clearColor, const char* name)
		{
			rhi::TextureCreateDesc desc{};
			desc.width = size;
			desc.height = size;
			desc.format = rhi::TextureFormat::R8G8B8A8_Unorm;
			desc.usage = rhi::TextureUsage::RenderTarget | rhi::TextureUsage::CopySource;
			desc.clearColor[0] = clearColor.GetR();
			desc.clearColor[1] = clearColor.GetG();
			desc.clearColor[2] = clearColor.GetB();
			desc.clearColor[3] = clearColor.GetA();
			desc.debugName = reinterpret_cast<const char8_t*>(name);
			return _device->CreateTexture(desc);
		}

		static void SaveArtifact(const TestImage& image, const char* fileName)
		{
			const Path outputDirectory{ PathOps::Combine(Paths::SavedDirectory(), u8"RhiTests") };
			IFileProvider::GetPhysicalProvider().MakeDirectoryTree(outputDirectory);
			const Path path{ PathOps::Combine(outputDirectory, reinterpret_cast<const char8_t*>(fileName)) };
			const char* pathChars{ reinterpret_cast<const char*>(path.c_str()) };
			EXPECT_TRUE(SavePng(image, pathChars)) << pathChars;
		}

		/** 単一RGBA8カラーターゲット用の基本的なグラフィックスPSO。 */
		[[nodiscard]] rhi::PipelineHandle CreateColorPipeline(
			std::span<const std::byte> vertexShader,
			std::span<const std::byte> pixelShader,
			const char* name)
		{
			rhi::GraphicsPipelineDesc desc{};
			desc.vertexShader = vertexShader;
			desc.pixelShader = pixelShader;
			desc.topology = rhi::PrimitiveTopology::TriangleList;
			desc.raster.cullMode = rhi::CullMode::None;
			desc.numColorTargets = 1;
			desc.colorFormats[0] = rhi::TextureFormat::R8G8B8A8_Unorm;
			desc.debugName = reinterpret_cast<const char8_t*>(name);
			return _device->CreateGraphicsPipeline(desc);
		}

		/** 単一のコマンドコンテキストを記録・サブミットし、CPUで完了を待つ。 */
		template<typename RecordFn>
		void SubmitAndWait(rhi::CommandQueueType queueType, RecordFn&& record)
		{
			rhi::CommandContext* context{ _device->AcquireContext(queueType) };
			record(*context);
			rhi::CommandContext* contexts[]{ context };
			const rhi::SyncPoint syncPoint{ _device->GetQueue(queueType).Submit(contexts) };
			_device->WaitCpu(syncPoint);
		}

		/**
		* CopySource可能なテクスチャをRGBA8(R8G8B8A8_Unorm想定)としてCPUへ読み戻す。
		* 呼び出し前にテクスチャがCopySrcレイアウトへ遷移済みであること。
		*/
		[[nodiscard]] TestImage ReadbackRgba8(rhi::TextureHandle texture, uint32_t arraySlice = 0)
		{
			const rhi::TextureDesc& desc{ _device->GetTextureDesc(texture) };
			const rhi::TextureUploadLayout layout{ _device->GetTextureUploadLayout(texture, 0) };

			const rhi::BufferDesc readbackDesc
			{
				.sizeInBytes = layout.totalBytes,
				.usage = rhi::BufferUsage::CopyDst,
				.memory = rhi::MemoryAccess::Readback,
				.debugName = u8"TestReadback"
			};
			const rhi::BufferHandle readback{ _device->CreateBuffer(readbackDesc) };

			SubmitAndWait(rhi::CommandQueueType::Graphics, [&](rhi::CommandContext& context)
				{
					context.CopyTextureToBuffer(readback, 0, texture, 0, arraySlice);
				});

			TestImage image{};
			image.width = desc.width;
			image.height = desc.height;
			image.rgba.resize(static_cast<size_t>(desc.width) * desc.height * 4);

			// 行ピッチ(256アライン)を畳んで詰める。
			const uint8_t* mapped{ static_cast<const uint8_t*>(_device->GetMappedAddress(readback)) };
			for (uint32_t y{ 0 }; y < desc.height; ++y)
			{
				std::memcpy(
					image.rgba.data() + static_cast<size_t>(y) * desc.width * 4,
					mapped + static_cast<size_t>(y) * layout.rowPitchInBytes,
					static_cast<size_t>(desc.width) * 4);
			}

			_device->DestroyBuffer(readback);
			return image;
		}

	private:
		std::unique_ptr<rhi::Device> _device{};
	};
}
