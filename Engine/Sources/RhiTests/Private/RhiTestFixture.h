#pragma once
#include "TestImage.h"
#include <ZnCore/Containers/Span.h>
#include <ZnRhi/Rhi.h>
#include <ZnCore/Math/Color.h>
#include <ZnCore/Misc/Paths.h>
#include <ZnCore/Strings/String.h>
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
	// RhiTests は RenderCore(構成の正典 ShaderConstantSlot.h)に依存しないため、
	// テスト用の最小ルートシグネチャ構成をここで定義する(シェーダは s0/s2/s3 を使用)。
	inline constexpr rhi::StaticSamplerDesc TestStaticSamplers[]
	{
		{ .shaderRegister = 0, .filter = rhi::StaticSamplerFilter::Point,  .address = rhi::StaticSamplerAddress::Clamp },
		{ .shaderRegister = 2, .filter = rhi::StaticSamplerFilter::Linear, .address = rhi::StaticSamplerAddress::Clamp },
		{ .shaderRegister = 3, .filter = rhi::StaticSamplerFilter::Linear, .address = rhi::StaticSamplerAddress::Wrap },
	};

	[[nodiscard]] inline rhi::GlobalRootSignatureDesc TestRootSignatureDesc()
	{
		return rhi::GlobalRootSignatureDesc
		{
			.pushConstantDwords = 36,
			.rootCbvCount = 2,
			.staticSamplers = TestStaticSamplers
		};
	}

	class RhiTest : public ::testing::Test
	{
	public:
		void SetUp() override
		{
			_device = rhi::CreateDevice(rhi::DeviceDesc{
				.validationLevel = rhi::ValidationLevel::Full,
				.rootSignature = TestRootSignatureDesc() });
			if (!_device)
			{
				GTEST_SKIP() << "RHIデバイスを生成できません(SM6.6/ResourceBindingTier3/EnhancedBarriers未対応)";
			}
			_device->ClearValidationMessages();
		}

		void TearDown() override
		{
			if (!_device)
			{
				return;
			}

			_device->WaitIdle();
			const std::vector<String> validationMessages{ _device->DrainValidationMessages() };
			for (const String& message : validationMessages)
			{
				ADD_FAILURE() << AsChar(message.c_str());
			}
		}

		[[nodiscard]] rhi::Device& Device() { return *_device; }

		template<typename T>
		[[nodiscard]] static zen::Span<const std::byte> AsBytes(const T& array)
		{
			return zen::Span<const std::byte>{ reinterpret_cast<const std::byte*>(array), sizeof(array) };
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
			zen::Span<const std::byte> vertexShader,
			zen::Span<const std::byte> pixelShader,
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
		[[nodiscard]] TestImage ReadbackRgba8(rhi::TextureHandle texture, uint32_t arraySlice = 0, uint32_t mipLevel = 0)
		{
			const rhi::TextureDesc& desc{ _device->GetTextureDesc(texture) };
			const rhi::TextureUploadLayout layout{ _device->GetTextureUploadLayout(texture, mipLevel) };
			const uint32_t width{ desc.width >> mipLevel };
			const uint32_t height{ desc.height >> mipLevel };
			const uint32_t mipWidth{ width == 0 ? 1u : width };
			const uint32_t mipHeight{ height == 0 ? 1u : height };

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
					context.CopyTextureToBuffer(readback, 0, texture, mipLevel, arraySlice);
				});

			TestImage image{};
			image.width = mipWidth;
			image.height = mipHeight;
			image.rgba.resize(static_cast<size_t>(mipWidth) * mipHeight * 4);

			// 行ピッチ(256アライン)を畳んで詰める。
			const uint8_t* mapped{ static_cast<const uint8_t*>(_device->GetMappedAddress(readback)) };
			for (uint32_t y{ 0 }; y < mipHeight; ++y)
			{
				std::memcpy(
					image.rgba.data() + static_cast<size_t>(y) * mipWidth * 4,
					mapped + static_cast<size_t>(y) * layout.rowPitchInBytes,
					static_cast<size_t>(mipWidth) * 4);
			}

			_device->DestroyBuffer(readback);
			return image;
		}

	private:
		std::unique_ptr<rhi::Device> _device{};
	};
}
