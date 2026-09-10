#include <ZnRenderCore/ShaderConstantSlot.h>
#include "Common/Bc6hCompressPass.h"
#include <ZnRenderCore/RenderGraph/RenderGraphHandle.h>
#include <ZnRenderCore/RenderGraph/RenderGraphRegistry.h>
#include <ZnRenderer/PsoCache.h>
#include <ZnRenderer/ShaderLibrary.h>
#include <ZnRenderCore/PassConstants.h>
#include <ZnRenderCore/RenderGraph/RenderGraph.h>
#include <ZnRenderCore/RenderGraph/RenderGraphPool.h>
#include <ZnRhi/Rhi.h>
#include <ZnCore/Strings/String.h>
#include <Passes/Bc6hCompress.CsBc6hCompress.g.h>
#include <Passes/Bc6hDump.CsBc6hDump.g.h> // gBc6hDumpCB(ダンプは別ファイル = b2 の重複回避)
#include <cstdint>
#include <algorithm>
#include <gtest/gtest.h>

#include <cmath>
#include <cstring>
#include <memory>
#include <vector>

// リアルタイム BC6H 圧縮の往復品質を実 GPU で検証する:
// HDR パターンの RGBA16F キューブ → Bc6hCompressPass(圧縮 CS + バッファ経由コピー)→ BC6H キューブを
// ハードウェアデコード(SRV Load)でダンプ → CPU で MSLE / 相対誤差をソースと比較する。
// フォーマット取り違え(UF16 ブロックを SF16 として解釈等)は誤差が桁で爆発するため、このテストが
// エンコーダ移植と RHI フォーマット結線の両方を凍結する。
namespace zen::test
{
	namespace
	{
		class Bc6hCompressTest : public ::testing::Test
		{
		protected:
			void SetUp() override
			{
				_device = rhi::CreateDevice(rhi::DeviceDesc{ .validationLevel = rhi::ValidationLevel::Full, .rootSignature = zen::MakeGlobalRootSignatureDesc() });
				if (!_device)
				{
					GTEST_SKIP() << "RHI デバイスを生成できません。";
				}
				_device->ClearValidationMessages();
				_pool = std::make_unique<RenderGraphResourcePool>(*_device);
				_shaders = std::make_unique<ShaderLibrary>();
				_psoCache = std::make_unique<PsoCache>(*_device);
			}

			void TearDown() override
			{
				if (!_device)
				{
					return;
				}
				_device->WaitIdle();
				_psoCache.reset();
				for (const String& message : _device->DrainValidationMessages())
				{
					const char* text{ AsChar(message.c_str()) };
					if (std::strstr(text, "WARNING") != nullptr) { continue; }
					ADD_FAILURE() << text;
				}
			}

			std::unique_ptr<rhi::Device> _device{};
			std::unique_ptr<RenderGraphResourcePool> _pool{};
			std::unique_ptr<ShaderLibrary> _shaders{};
			std::unique_ptr<PsoCache> _psoCache{};
		};

		[[nodiscard]] uint16_t FloatToHalf(float value)
		{
			// テストデータ生成用の素朴な変換(正の通常数のみ扱う)。
			union { float f; uint32_t u; } bits{ value };
			const uint32_t sign{ (bits.u >> 16) & 0x8000 };
			const int32_t exponent{ static_cast<int32_t>((bits.u >> 23) & 0xFF) - 127 + 15 };
			const uint32_t mantissa{ (bits.u >> 13) & 0x3FF };
			if (exponent <= 0) { return static_cast<uint16_t>(sign); }
			if (exponent >= 31) { return static_cast<uint16_t>(sign | 0x7BFF); }
			return static_cast<uint16_t>(sign | (static_cast<uint32_t>(exponent) << 10) | mantissa);
		}

		struct float3_t { float x, y, z; };

		// HDR テストパターン(面/mip 毎に位相を変えた滑らか+高輝度スポット。0〜約 90 の範囲)。
		[[nodiscard]] float3_t PatternValueImpl(const uint32_t x, const uint32_t y, const uint32_t face, const uint32_t mip)
		{
			const float fx{ static_cast<float>(x) };
			const float fy{ static_cast<float>(y) };
			const float phase{ static_cast<float>(face) * 0.7f + static_cast<float>(mip) * 1.3f };
			float3_t v{};
			v.x = 0.05f + 2.0f * (0.5f + 0.5f * std::sin(fx * 0.37f + phase));
			v.y = 0.02f + 1.5f * (0.5f + 0.5f * std::cos(fy * 0.29f + phase));
			v.z = 0.10f + 0.8f * (0.5f + 0.5f * std::sin((fx + fy) * 0.21f));
			// 高輝度スポット(HDR レンジ確認用)。ブロック全体を一様に増幅する(ブロック内レンジは
			// 正弦の起伏のみ)。ブロック内に数百倍のレンジ差を作ると BC6H 原理の量子化誤差(16 レベル)で
			// 暗部の相対誤差が数倍になり、移植バグと区別できなくなる。
			if (((x / 4) + (y / 4) + face) % 5 == 0)
			{
				v.x = 20.0f + v.x * 10.0f;
				v.y = 18.0f + v.y * 10.0f;
				v.z = 15.0f + v.z * 10.0f;
			}
			return v;
		}
	}

	TEST_F(Bc6hCompressTest, CubeRoundTripKeepsHdrWithinTolerance)
	{
		constexpr uint32_t kSize{ 16 };
		constexpr uint32_t kMips{ 3 }; // 16 → 8 → 4(末端 = ちょうど 1 ブロック)

		// ---- ソースキューブ(RGBA16F・3 mips・6 面)をパターンで充填。 ----
		rhi::TextureCreateDesc srcDesc{};
		srcDesc.width = kSize;
		srcDesc.height = kSize;
		srcDesc.depthOrArraySize = 6;
		srcDesc.numMipLevels = kMips;
		srcDesc.format = rhi::TextureFormat::R16G16B16A16_Float;
		srcDesc.usage = rhi::TextureUsage::ShaderResource | rhi::TextureUsage::CopyDestination;
		srcDesc.debugName = u8"Bc6hTestSource";
		const rhi::TextureHandle source{ _device->CreateTexture(srcDesc) };

		rhi::TextureCreateDesc dstDesc{ srcDesc };
		dstDesc.format = rhi::TextureFormat::Bc6HRgb_Ufloat;
		dstDesc.usage = rhi::TextureUsage::ShaderResource | rhi::TextureUsage::CopyDestination;
		dstDesc.debugName = u8"Bc6hTestTarget";
		const rhi::TextureHandle target{ _device->CreateTexture(dstDesc) };

		// 全 mip×face をステージングからアップロード。
		std::vector<rhi::BufferHandle> stagings{};
		{
			rhi::CommandContext* context{ _device->AcquireContext(rhi::CommandQueueType::Graphics) };
			context->TextureLayoutBarrier({ .texture = source,
				.before = rhi::PipelineAccess::Undefined, .after = rhi::PipelineAccess::CopyDst });
			for (uint32_t mip{ 0 }; mip < kMips; ++mip)
			{
				const uint32_t mipSize{ kSize >> mip };
				const rhi::TextureUploadLayout layout{ _device->GetTextureUploadLayout(source, mip) };
				for (uint32_t face{ 0 }; face < 6; ++face)
				{
					const rhi::BufferHandle staging{ _device->CreateBuffer({ .sizeInBytes = layout.totalBytes,
						.usage = rhi::BufferUsage::CopySrc, .memory = rhi::MemoryAccess::Upload,
						.debugName = u8"Bc6hTestStaging" }) };
					uint8_t* mapped{ static_cast<uint8_t*>(_device->GetMappedAddress(staging)) };
					for (uint32_t y{ 0 }; y < mipSize; ++y)
					{
						uint16_t* row{ reinterpret_cast<uint16_t*>(mapped + y * layout.rowPitchInBytes) };
						for (uint32_t x{ 0 }; x < mipSize; ++x)
						{
							const float3_t v{ PatternValueImpl(x, y, face, mip) };
							row[x * 4 + 0] = FloatToHalf(v.x);
							row[x * 4 + 1] = FloatToHalf(v.y);
							row[x * 4 + 2] = FloatToHalf(v.z);
							row[x * 4 + 3] = FloatToHalf(1.0f);
						}
					}
					context->CopyBufferToTexture(source, mip, face, staging, 0);
					stagings.push_back(staging);
				}
			}
			context->TextureLayoutBarrier({ .texture = source,
				.before = rhi::PipelineAccess::CopyDst, .after = rhi::PipelineAccess::SrvCompute });
			rhi::CommandContext* contexts[]{ context };
			_device->WaitCpu(_device->GetQueue(rhi::CommandQueueType::Graphics).Submit(contexts));
		}

		// ---- 圧縮 → デコードダンプ(BC6H とソースの両方を同じ entry で raw バッファへ)。 ----
		rhi::ComputePipelineDesc dumpDesc{};
		dumpDesc.computeShader = _shaders->GetBytecode("Passes.Bc6hDump", "CsBc6hDump");
		dumpDesc.debugName = u8"Bc6hDumpPipeline";
		const rhi::PipelineHandle dumpPipeline{ _psoCache->GetOrCreate(dumpDesc) };

		// 検証対象: 全 mip の face0 + mip0 の face5(全面やると readback が冗長なだけ)。
		struct DumpTarget final
		{
			uint32_t mip;
			uint32_t face;
		};
		const DumpTarget dumpTargets[]{ { 0, 0 }, { 1, 0 }, { 2, 0 }, { 0, 5 } };
		constexpr uint32_t kDumpCount{ 4 };
		constexpr uint64_t kSlotBytes{ static_cast<uint64_t>(kSize) * kSize * 16 }; // 最大 mip サイズで確保

		const rhi::BufferHandle readback{ _device->CreateBuffer({ .sizeInBytes = kSlotBytes * kDumpCount * 2,
			.usage = rhi::BufferUsage::CopyDst, .memory = rhi::MemoryAccess::Readback,
			.debugName = u8"Bc6hTestReadback" }) };

		Bc6hCompressPass compress{ *_device, *_shaders, *_psoCache };
		RenderGraph graph{ *_device, *_pool };
		const RGTextureHandle srcHandle{ graph.ImportTexture(u8"Bc6hTestSource", source,
			_device->GetTextureDesc(source), rhi::PipelineAccess::SrvCompute, rhi::PipelineAccess::SrvCompute) };
		const RGTextureHandle dstHandle{
			compress.AddCubeCompressPasses(graph, srcHandle, target, kSize, kMips, /*highQuality*/ true) };

		const RGBufferHandle readbackHandle{ graph.ImportBuffer(u8"Bc6hTestReadback", readback,
			rhi::BufferDesc{ .sizeInBytes = kSlotBytes * kDumpCount * 2,
				.usage = rhi::BufferUsage::CopyDst, .memory = rhi::MemoryAccess::Readback },
			rhi::PipelineAccess::CopyDst, rhi::PipelineAccess::CopyDst) };

		for (uint32_t i{ 0 }; i < kDumpCount; ++i)
		{
			const uint32_t mip{ dumpTargets[i].mip };
			const uint32_t face{ dumpTargets[i].face };
			const uint32_t mipSize{ kSize >> mip };
			const uint64_t dumpBytes{ static_cast<uint64_t>(mipSize) * mipSize * 16 };

			// (a) ソース、(b) 圧縮済み(HW デコード)の順で同スロット対に書く。
			for (uint32_t which{ 0 }; which < 2; ++which)
			{
				const RGBufferHandle dump{ graph.CreateBuffer(u8"Bc6hTestDump",
					rhi::BufferDesc{ .sizeInBytes = dumpBytes,
						.usage = rhi::BufferUsage::UnorderedAccess | rhi::BufferUsage::CopySrc,
						.memory = rhi::MemoryAccess::GpuOnly }) };
				struct DumpPassData
				{
					RGTextureSRV texture{};
					RGBufferWriteAccess output{};
				};
				const RGTextureHandle textureHandle{ which == 0 ? srcHandle : dstHandle };
				const auto& pass{ graph.AddComputePass<DumpPassData>(u8"Bc6hTestDumpPass",
					[&](ComputePassBuilder& builder, DumpPassData& data)
					{
						data.texture = builder.Read(graph.CreateSRV(textureHandle,
							RGTextureSubresourceRange::Mip(static_cast<uint16_t>(mip)),
							rhi::TextureViewColorSpace::Default, rhi::TextureViewDimension::Texture2DArray));
						data.output = builder.Write(dump, rhi::PipelineAccess::UavCompute);
					},
					[device = _device.get(), dumpPipeline, mipSize, face](
						const RenderGraphRegistry& registry, const DumpPassData& data, rhi::CommandContext& ctx)
					{
						generated::targets::windows_dx12::gBc6hDumpCB constants{};
						constants.sourceSrv = registry.GetSrvIndex(data.texture);
						constants.outputUav = registry.GetUavIndex(data.output);
						constants.sizePerSide = mipSize;
						constants.face = face;
						ctx.SetPipeline(dumpPipeline);
						UploadPassConstants(*device, ctx, constants);
						ctx.Dispatch((mipSize + 7) / 8, (mipSize + 7) / 8, 1);
					}) };
				(void)pass;

				struct DumpCopyData
				{
					RGBufferReadAccess dump{};
				};
				graph.AddComputePass<DumpCopyData>(u8"Bc6hTestDumpCopy",
					[&](ComputePassBuilder& builder, DumpCopyData& data)
					{
						data.dump = builder.Read(dump, rhi::PipelineAccess::CopySrc);
						(void)builder.Write(readbackHandle, rhi::PipelineAccess::CopyDst);
					},
					[readback, dstOffset = (static_cast<uint64_t>(i) * 2 + which) * kSlotBytes, dumpBytes](
						const RenderGraphRegistry& registry, const DumpCopyData& data, rhi::CommandContext& ctx)
					{
						ctx.CopyBuffer(readback, dstOffset, registry.GetBuffer(data.dump), 0, dumpBytes);
					});
			}
		}

		graph.Compile();
		_device->WaitCpu(graph.Execute());

		// ---- CPU 比較: MSLE(圧縮器と同じ log 空間・輝度重み)と成分相対誤差。 ----
		const uint8_t* mapped{ static_cast<const uint8_t*>(_device->GetMappedAddress(readback)) };
		for (uint32_t i{ 0 }; i < kDumpCount; ++i)
		{
			const uint32_t mipSize{ kSize >> dumpTargets[i].mip };
			const auto* sourceTexels{ reinterpret_cast<const float*>(mapped + (static_cast<uint64_t>(i) * 2 + 0) * kSlotBytes) };
			const auto* decodedTexels{ reinterpret_cast<const float*>(mapped + (static_cast<uint64_t>(i) * 2 + 1) * kSlotBytes) };

			// 誤差はコーデックの設計と同じ **log 空間**で測る(HDR はトーンマップ後に見る前提の圧縮なので、
			// 暗部 texel の生の相対誤差は原理的に大きく、移植バグの判定に使えない)。
			double msleSum{ 0.0 };
			double maxLogError{ 0.0 };
			bool anyNonZero{ false };
			for (uint32_t texel{ 0 }; texel < mipSize * mipSize; ++texel)
			{
				for (uint32_t channel{ 0 }; channel < 3; ++channel)
				{
					const double src{ sourceTexels[texel * 4 + channel] };
					const double dec{ decodedTexels[texel * 4 + channel] };
					anyNonZero |= dec > 0.0;
					const double delta{ std::log2((dec + 1.0) / (src + 1.0)) };
					msleSum += delta * delta;
					maxLogError = (std::max)(maxLogError, std::abs(delta));
				}
			}
			const double msleAvg{ msleSum / (mipSize * mipSize * 3) };
			EXPECT_TRUE(anyNonZero) << "dump " << i << ": デコード結果が全ゼロ(圧縮 or コピー経路の破れ)";
			// フォーマット取り違え(UF16↔SF16)/texel 順/ビットパッキングの誤りは log 誤差が桁で爆発する
			// (壊れたブロックは maxLog 3〜10)ので、この閾値で移植バグは確実に落ちる。
			EXPECT_LT(msleAvg, 0.005) << "dump " << i << "(mip " << dumpTargets[i].mip << " face " << dumpTargets[i].face << ")";
			EXPECT_LT(maxLogError, 0.6) << "dump " << i << ": log 空間の最大誤差が大きすぎる(ブロック破損の疑い)";
		}

		for (const rhi::BufferHandle staging : stagings)
		{
			_device->DestroyBuffer(staging);
		}
		_device->DestroyBuffer(readback);
		_device->DestroyTexture(target);
		_device->DestroyTexture(source);
	}
}
