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
#include <vector>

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
		/**
		* テクスチャの 1 サブリソースを CPU へ読み戻し、行ピッチを詰めたバイト列で返す(3D は深度スライスを順に並べる)。
		* 呼び出し前にテクスチャが CopySrc レイアウトへ遷移済みであること。
		*/
		[[nodiscard]] std::vector<uint8_t> ReadbackTextureBytes(rhi::TextureHandle texture, uint32_t arraySlice = 0, uint32_t mipLevel = 0)
		{
			const rhi::TextureDesc& desc{ _device->GetTextureDesc(texture) };
			const rhi::TextureUploadLayout layout{ _device->GetTextureUploadLayout(texture, mipLevel) };
			const rhi::TextureMipExtent extent{ rhi::GetTextureMipExtent(desc, mipLevel) };

			const rhi::BufferHandle readback{ _device->CreateBuffer({
				.sizeInBytes = layout.totalBytes,
				.usage = rhi::BufferUsage::CopyDst,
				.memory = rhi::MemoryAccess::Readback,
				.debugName = u8"TestReadbackBytes" }) };
			SubmitAndWait(rhi::CommandQueueType::Graphics, [&](rhi::CommandContext& context)
				{
					context.CopyTextureToBuffer(readback, 0, texture, mipLevel, arraySlice);
				});

			const size_t rowSize{ static_cast<size_t>(layout.rowSizeInBytes) };
			std::vector<uint8_t> bytes(rowSize * layout.numRows * extent.depth);
			const uint8_t* mapped{ static_cast<const uint8_t*>(_device->GetMappedAddress(readback)) };
			for (uint32_t z{ 0 }; z < extent.depth; ++z)
			{
				for (uint32_t row{ 0 }; row < layout.numRows; ++row)
				{
					std::memcpy(
						bytes.data() + (static_cast<size_t>(z) * layout.numRows + row) * rowSize,
						mapped + z * layout.depthPitchInBytes + static_cast<size_t>(row) * layout.rowPitchInBytes,
						rowSize);
				}
			}
			_device->DestroyBuffer(readback);
			return bytes;
		}

		/** RGBA16F / RGBA32F のテクスチャを RGBA32F 画像として読み戻す(CopySrc 遷移済みであること)。 */
		[[nodiscard]] TestImageF ReadbackFloat4(rhi::TextureHandle texture, uint32_t arraySlice = 0, uint32_t mipLevel = 0)
		{
			const rhi::TextureDesc& desc{ _device->GetTextureDesc(texture) };
			const rhi::TextureMipExtent extent{ rhi::GetTextureMipExtent(desc, mipLevel) };
			const std::vector<uint8_t> bytes{ ReadbackTextureBytes(texture, arraySlice, mipLevel) };

			TestImageF image{ .width = extent.width, .height = extent.height * extent.depth };
			image.rgba.resize(static_cast<size_t>(image.width) * image.height * 4);
			if (desc.format == rhi::TextureFormat::R32G32B32A32_Float)
			{
				std::memcpy(image.rgba.data(), bytes.data(), image.rgba.size() * sizeof(float));
			}
			else
			{
				EXPECT_EQ(desc.format, rhi::TextureFormat::R16G16B16A16_Float);
				for (size_t i{ 0 }; i < image.rgba.size(); ++i)
				{
					uint16_t half{ 0 };
					std::memcpy(&half, bytes.data() + i * 2, sizeof(half));
					image.rgba[i] = HalfToFloat(half);
				}
			}
			return image;
		}

		/** バッファの先頭 sizeInBytes を CPU へ読み戻す(バッファは CopySrc 可能で、書き込みは完了済みであること)。 */
		[[nodiscard]] std::vector<std::byte> ReadbackBuffer(rhi::BufferHandle buffer, uint64_t sizeInBytes, uint64_t offsetInBytes = 0)
		{
			const rhi::BufferHandle readback{ _device->CreateBuffer({
				.sizeInBytes = sizeInBytes,
				.usage = rhi::BufferUsage::CopyDst,
				.memory = rhi::MemoryAccess::Readback,
				.debugName = u8"TestReadbackBuffer" }) };
			SubmitAndWait(rhi::CommandQueueType::Graphics, [&](rhi::CommandContext& context)
				{
					context.CopyBuffer(readback, 0, buffer, offsetInBytes, sizeInBytes);
				});
			std::vector<std::byte> bytes(static_cast<size_t>(sizeInBytes));
			std::memcpy(bytes.data(), _device->GetMappedAddress(readback), bytes.size());
			_device->DestroyBuffer(readback);
			return bytes;
		}

		/** CPU から書けるバッファ(Upload)を作り、data を書き込む。 */
		[[nodiscard]] rhi::BufferHandle CreateUploadBuffer(const void* data, uint64_t sizeInBytes, rhi::BufferUsage usage, const char8_t* name)
		{
			const rhi::BufferHandle buffer{ _device->CreateBuffer({
				.sizeInBytes = sizeInBytes,
				.usage = usage,
				.memory = rhi::MemoryAccess::Upload,
				.debugName = name }) };
			if (data)
			{
				std::memcpy(_device->GetMappedAddress(buffer), data, static_cast<size_t>(sizeInBytes));
			}
			return buffer;
		}

		/**
		* 詰めた画素列(行パディングなし。3D は深度スライスを順に並べる)をテクスチャの 1 サブリソースへ書く。
		* テクスチャのレイアウトは before → CopyDst → after と遷移する。
		*/
		void UploadTexture(rhi::TextureHandle texture, const void* pixels, uint32_t arraySlice, uint32_t mipLevel,
			rhi::PipelineAccess before, rhi::PipelineAccess after)
		{
			const rhi::TextureDesc& desc{ _device->GetTextureDesc(texture) };
			const rhi::TextureUploadLayout layout{ _device->GetTextureUploadLayout(texture, mipLevel) };
			const rhi::TextureMipExtent extent{ rhi::GetTextureMipExtent(desc, mipLevel) };
			const rhi::BufferHandle staging{ CreateUploadBuffer(nullptr, layout.totalBytes, rhi::BufferUsage::CopySrc, u8"TestUploadStaging") };
			uint8_t* mapped{ static_cast<uint8_t*>(_device->GetMappedAddress(staging)) };
			const size_t rowSize{ static_cast<size_t>(layout.rowSizeInBytes) };
			const uint8_t* source{ static_cast<const uint8_t*>(pixels) };
			for (uint32_t z{ 0 }; z < extent.depth; ++z)
			{
				for (uint32_t row{ 0 }; row < layout.numRows; ++row)
				{
					std::memcpy(
						mapped + z * layout.depthPitchInBytes + static_cast<size_t>(row) * layout.rowPitchInBytes,
						source + (static_cast<size_t>(z) * layout.numRows + row) * rowSize,
						rowSize);
				}
			}
			const rhi::TextureSubresourceRange subresource{
				.baseMip = static_cast<uint8_t>(mipLevel), .mipCount = 1,
				.firstSlice = static_cast<uint16_t>(arraySlice), .sliceCount = 1 };
			SubmitAndWait(rhi::CommandQueueType::Graphics, [&](rhi::CommandContext& context)
				{
					context.TextureLayoutBarrier({ .texture = texture, .before = before, .after = rhi::PipelineAccess::CopyDst, .subresources = subresource });
					context.CopyBufferToTexture(texture, mipLevel, arraySlice, staging, 0);
					context.TextureLayoutBarrier({ .texture = texture, .before = rhi::PipelineAccess::CopyDst, .after = after, .subresources = subresource });
				});
			_device->DestroyBuffer(staging);
		}

		/** IEEE 754 binary16 → float(テストのリードバック解釈用)。 */
		[[nodiscard]] static float HalfToFloat(uint16_t half)
		{
			const uint32_t sign{ static_cast<uint32_t>(half & 0x8000u) << 16 };
			const uint32_t exponent{ (half >> 10) & 0x1Fu };
			const uint32_t mantissa{ half & 0x3FFu };
			uint32_t bits{ 0 };
			if (exponent == 0)
			{
				if (mantissa == 0)
				{
					bits = sign;
				}
				else
				{
					// 非正規化数: 仮数を正規化して指数を合わせる。
					uint32_t e{ 0 };
					uint32_t m{ mantissa };
					while ((m & 0x400u) == 0)
					{
						m <<= 1;
						++e;
					}
					bits = sign | ((127u - 15u + 1u - e) << 23) | ((m & 0x3FFu) << 13);
				}
			}
			else if (exponent == 0x1F)
			{
				bits = sign | 0x7F800000u | (mantissa << 13);
			}
			else
			{
				bits = sign | ((exponent + 127u - 15u) << 23) | (mantissa << 13);
			}
			float value{ 0.0f };
			std::memcpy(&value, &bits, sizeof(value));
			return value;
		}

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
