#include "RhiTestFixture.h"
#include "../Shaders/Generated/TestShaders.h"
#include <cstdint>
#include <ZnRhi/RhiTypes.h>
#include <ZnRhi/RhiFwd.h>
#include "TestImage.h"
#include <cstring>
#include <iterator>

namespace zen::test
{
	namespace
	{
		// Compute.slangのcbuffer Pushと一致。
		struct ComputePush
		{
			uint32_t uavIndex{ 0 };
			uint32_t srvIndex{ 0 };
			uint32_t width{ 0 };
			uint32_t height{ 0 };
			uint32_t arrayLayer{ 0 };
			uint32_t addValue{ 0 };
		};

		[[nodiscard]] rhi::TextureHandle CreateUavTexture(rhi::Device& device, uint32_t size, const char* name)
		{
			rhi::TextureCreateDesc desc{};
			desc.width = size;
			desc.height = size;
			desc.format = rhi::TextureFormat::R8G8B8A8_Unorm;
			desc.usage = rhi::TextureUsage::UnorderedAccess | rhi::TextureUsage::CopySource;
			desc.debugName = reinterpret_cast<const char8_t*>(name);
			return device.CreateTexture(desc);
		}
	}

	// compute → bindless UAVテクスチャへグラデーション書き込み。
	TEST_F(RhiTest, ComputeWriteTexture)
	{
		constexpr uint32_t kSize{ 64 };
		const rhi::TextureHandle target{ CreateUavTexture(Device(), kSize, "CsWrite") };
		const rhi::PipelineHandle pso{ Device().CreateComputePipeline({ .computeShader = AsBytes(shaders::g_CsWrite2D), .debugName = u8"CsWrite2DPSO" }) };
		ComputePush push{}; push.uavIndex = Device().GetUavIndex(target); push.width = kSize; push.height = kSize;

		SubmitAndWait(rhi::CommandQueueType::Graphics, [&](rhi::CommandContext& ctx)
			{
				ctx.TextureLayoutBarrier({ .texture = target, .before = rhi::PipelineAccess::Undefined, .after = rhi::PipelineAccess::UavCompute });
				ctx.SetPipeline(pso);
				ctx.SetPushConstants(push);
				ctx.Dispatch((kSize + 7) / 8, (kSize + 7) / 8, 1);
				ctx.TextureLayoutBarrier({ .texture = target, .before = rhi::PipelineAccess::UavCompute, .after = rhi::PipelineAccess::CopySrc });
			});

		const TestImage image{ ReadbackRgba8(target) };
		EXPECT_LT(image.PixelAt(0, 0)[0], 8u);
		EXPECT_GT(image.PixelAt(kSize - 1, 0)[0], 240u);
		EXPECT_GT(image.PixelAt(0, kSize - 1)[1], 240u);
		SaveArtifact(image, "compute_write.png");

		Device().DestroyTexture(target);
		Device().DestroyPipeline(pso);
	}

	// compute → SRVを読んで色反転しUAVへ(SRV load + UAV write)。
	TEST_F(RhiTest, ComputeTextureLoad)
	{
		constexpr uint32_t kSize{ 32 };

		// ソース(赤)を作りアップロード。
		rhi::TextureCreateDesc srcDesc{};
		srcDesc.width = kSize; srcDesc.height = kSize;
		srcDesc.format = rhi::TextureFormat::R8G8B8A8_Unorm;
		srcDesc.usage = rhi::TextureUsage::ShaderResource | rhi::TextureUsage::CopyDestination;
		srcDesc.debugName = u8"CsLoadSrc";
		const rhi::TextureHandle src{ Device().CreateTexture(srcDesc) };

		const rhi::TextureUploadLayout layout{ Device().GetTextureUploadLayout(src, 0) };
		const rhi::BufferHandle staging{ Device().CreateBuffer({ .sizeInBytes = layout.totalBytes,
			.usage = rhi::BufferUsage::CopySrc, .memory = rhi::MemoryAccess::Upload, .debugName = u8"CsLoadStaging" }) };
		uint8_t* mapped{ static_cast<uint8_t*>(Device().GetMappedAddress(staging)) };
		for (uint32_t y{ 0 }; y < kSize; ++y)
			for (uint32_t x{ 0 }; x < kSize; ++x)
			{
				uint8_t* px{ mapped + y * layout.rowPitchInBytes + x * 4 };
				px[0] = 255; px[1] = 0; px[2] = 0; px[3] = 255;
			}

		const rhi::TextureHandle dst{ CreateUavTexture(Device(), kSize, "CsLoadDst") };
		const rhi::PipelineHandle pso{ Device().CreateComputePipeline({ .computeShader = AsBytes(shaders::g_CsTextureLoad), .debugName = u8"CsLoadPSO" }) };
		ComputePush push{}; push.uavIndex = Device().GetUavIndex(dst); push.srvIndex = Device().GetSrvIndex(src); push.width = kSize; push.height = kSize;

		SubmitAndWait(rhi::CommandQueueType::Graphics, [&](rhi::CommandContext& ctx)
			{
				ctx.TextureLayoutBarrier({ .texture = src, .before = rhi::PipelineAccess::Undefined, .after = rhi::PipelineAccess::CopyDst });
				ctx.CopyBufferToTexture(src, 0, 0, staging, 0);
				ctx.TextureLayoutBarrier({ .texture = src, .before = rhi::PipelineAccess::CopyDst, .after = rhi::PipelineAccess::SrvCompute });
				ctx.TextureLayoutBarrier({ .texture = dst, .before = rhi::PipelineAccess::Undefined, .after = rhi::PipelineAccess::UavCompute });
				ctx.SetPipeline(pso);
				ctx.SetPushConstants(push);
				ctx.Dispatch((kSize + 7) / 8, (kSize + 7) / 8, 1);
				ctx.TextureLayoutBarrier({ .texture = dst, .before = rhi::PipelineAccess::UavCompute, .after = rhi::PipelineAccess::CopySrc });
			});

		const TestImage image{ ReadbackRgba8(dst) };
		// 赤(255,0,0)を反転 → (0,255,255) シアン。
		const uint8_t* p{ image.PixelAt(kSize / 2, kSize / 2) };
		EXPECT_EQ(p[0], 0u);
		EXPECT_EQ(p[1], 255u);
		EXPECT_EQ(p[2], 255u);
		SaveArtifact(image, "compute_load.png");

		Device().DestroyBuffer(staging);
		Device().DestroyTexture(src);
		Device().DestroyTexture(dst);
		Device().DestroyPipeline(pso);
	}

	// RWByteAddressBufferへの並列InterlockedAdd(アトミック検証)。
	TEST_F(RhiTest, ComputeBufferAtomics)
	{
		constexpr uint32_t kCount{ 1024 };
		constexpr uint32_t kAdd{ 3 };

		const rhi::BufferHandle buffer{ Device().CreateBuffer({ .sizeInBytes = 16,
			.usage = rhi::BufferUsage::UnorderedAccess | rhi::BufferUsage::CopySrc | rhi::BufferUsage::CopyDst, .memory = rhi::MemoryAccess::GpuOnly, .debugName = u8"Atomics" }) };
		const rhi::BufferHandle readback{ Device().CreateBuffer({ .sizeInBytes = 16,
			.usage = rhi::BufferUsage::CopyDst, .memory = rhi::MemoryAccess::Readback, .debugName = u8"AtomicsRb" }) };
		const rhi::BufferHandle zero{ Device().CreateBuffer({ .sizeInBytes = 16,
			.usage = rhi::BufferUsage::CopySrc, .memory = rhi::MemoryAccess::Upload, .debugName = u8"AtomicsZero" }) };
		std::memset(Device().GetMappedAddress(zero), 0, 16);

		const rhi::PipelineHandle pso{ Device().CreateComputePipeline({ .computeShader = AsBytes(shaders::g_CsAtomics), .debugName = u8"CsAtomicsPSO" }) };
		ComputePush push{}; push.uavIndex = Device().GetUavIndex(buffer); push.width = kCount; push.addValue = kAdd;

		SubmitAndWait(rhi::CommandQueueType::Graphics, [&](rhi::CommandContext& ctx)
			{
				ctx.CopyBuffer(buffer, 0, zero, 0, 16); // 0クリア
				ctx.Barrier(rhi::PipelineAccess::CopyDst, rhi::PipelineAccess::UavCompute);
				ctx.SetPipeline(pso);
				ctx.SetPushConstants(push);
				ctx.Dispatch((kCount + 63) / 64, 1, 1);
				ctx.Barrier(rhi::PipelineAccess::UavCompute, rhi::PipelineAccess::CopySrc);
				ctx.CopyBuffer(readback, 0, buffer, 0, 16);
			});

		const uint32_t result{ *static_cast<const uint32_t*>(Device().GetMappedAddress(readback)) };
		EXPECT_EQ(result, kCount * kAdd);

		Device().DestroyBuffer(buffer);
		Device().DestroyBuffer(readback);
		Device().DestroyBuffer(zero);
		Device().DestroyPipeline(pso);
	}

	// 64bitアトミック(InterlockedMax64)検証。SWラスタが depth<<32|payload の合成に使う前提機能。
	// 非対応GPUではスキップ(DXRテストと同型)。上位/下位32bit両方を使う値でmaxし、真の64bitを確認する。
	TEST_F(RhiTest, ComputeBufferAtomicMax64)
	{
		if (!Device().SupportsInt64Atomics())
		{
			GTEST_SKIP() << "64bit アトミック非対応の GPU。";
		}
		constexpr uint32_t kCount{ 1024 };

		const rhi::BufferHandle buffer{ Device().CreateBuffer({ .sizeInBytes = 16,
			.usage = rhi::BufferUsage::UnorderedAccess | rhi::BufferUsage::CopySrc | rhi::BufferUsage::CopyDst, .memory = rhi::MemoryAccess::GpuOnly, .debugName = u8"AtomicMax64" }) };
		const rhi::BufferHandle readback{ Device().CreateBuffer({ .sizeInBytes = 16,
			.usage = rhi::BufferUsage::CopyDst, .memory = rhi::MemoryAccess::Readback, .debugName = u8"AtomicMax64Rb" }) };
		const rhi::BufferHandle zero{ Device().CreateBuffer({ .sizeInBytes = 16,
			.usage = rhi::BufferUsage::CopySrc, .memory = rhi::MemoryAccess::Upload, .debugName = u8"AtomicMax64Zero" }) };
		std::memset(Device().GetMappedAddress(zero), 0, 16);

		const rhi::PipelineHandle pso{ Device().CreateComputePipeline({ .computeShader = AsBytes(shaders::g_CsAtomicMax64), .debugName = u8"CsAtomicMax64PSO" }) };
		ComputePush push{}; push.uavIndex = Device().GetUavIndex(buffer); push.width = kCount;

		SubmitAndWait(rhi::CommandQueueType::Graphics, [&](rhi::CommandContext& ctx)
			{
				ctx.CopyBuffer(buffer, 0, zero, 0, 16); // 0クリア
				ctx.Barrier(rhi::PipelineAccess::CopyDst, rhi::PipelineAccess::UavCompute);
				ctx.SetPipeline(pso);
				ctx.SetPushConstants(push);
				ctx.Dispatch((kCount + 63) / 64, 1, 1);
				ctx.Barrier(rhi::PipelineAccess::UavCompute, rhi::PipelineAccess::CopySrc);
				ctx.CopyBuffer(readback, 0, buffer, 0, 16);
			});

		// 各スレッドが ((uint64)tid<<32)|tid を max → 結果は tid 最大値 (kCount-1) が上位/下位両方に。
		const uint64_t result{ *static_cast<const uint64_t*>(Device().GetMappedAddress(readback)) };
		const uint32_t expected{ kCount - 1 };
		EXPECT_EQ(static_cast<uint32_t>(result & 0xFFFFFFFFu), expected) << "下位32bit(payload相当)";
		EXPECT_EQ(static_cast<uint32_t>(result >> 32), expected) << "上位32bit(depth相当。32bitアトミックなら壊れる)";

		Device().DestroyBuffer(buffer);
		Device().DestroyBuffer(readback);
		Device().DestroyBuffer(zero);
		Device().DestroyPipeline(pso);
	}

	// HLSL round() が実機 GPU で **round-to-nearest-even** であること(D3D 仕様)と、floor(v+0.5) が
	// .5 ちょうどで常に切り上げ = HW ラスタライザの固定小数点変換と食い違うことを実測で確定する。
	// SW ラスタ(VisBufferRasterMath.slang の ProjectClip)の丸め規則選定の根拠テスト。
	TEST_F(RhiTest, ComputeRoundIsNearestEven)
	{
		// .5 ちょうどのケースを正負・偶奇・大きめの値で網羅(全て float で正確に表現可能)。
		constexpr float kInputs[]{ 0.5f, 1.5f, 2.5f, 3.5f, 4.5f, 5.5f, -0.5f, -1.5f, -2.5f, 32.5f, 43.5f, 232.5f, 1299.5f, 1300.0f, 0.49999997f, 2.5000005f };
		constexpr uint32_t kCount{ static_cast<uint32_t>(std::size(kInputs)) };
		// nearest-even の期待値。
		constexpr float kRoundNe[]{ 0.0f, 2.0f, 2.0f, 4.0f, 4.0f, 6.0f, -0.0f, -2.0f, -2.0f, 32.0f, 44.0f, 232.0f, 1300.0f, 1300.0f, 0.0f, 3.0f };
		// floor(v+0.5)(.5 は常に切り上げ)の期待値。注: 0.49999997f(=0.5 の 1ulp 下)は v+0.5 の
		// float 加算自体が 1.0 へ丸まるため floor 結果は 1 = **0.5 未満の値まで切り上がる**(floor+0.5 の
		// 不公平さの実測例。round() は加算を挟まないので正しく 0 を返す)。
		constexpr float kFloorHalf[]{ 1.0f, 2.0f, 3.0f, 4.0f, 5.0f, 6.0f, 0.0f, -1.0f, -2.0f, 33.0f, 44.0f, 233.0f, 1300.0f, 1300.0f, 1.0f, 3.0f };

		const uint32_t sizeBytes{ kCount * 3 * 4 };
		const rhi::BufferHandle buffer{ Device().CreateBuffer({ .sizeInBytes = sizeBytes,
			.usage = rhi::BufferUsage::UnorderedAccess | rhi::BufferUsage::CopySrc | rhi::BufferUsage::CopyDst, .memory = rhi::MemoryAccess::GpuOnly, .debugName = u8"RoundProbe" }) };
		const rhi::BufferHandle readback{ Device().CreateBuffer({ .sizeInBytes = sizeBytes,
			.usage = rhi::BufferUsage::CopyDst, .memory = rhi::MemoryAccess::Readback, .debugName = u8"RoundProbeRb" }) };
		const rhi::BufferHandle upload{ Device().CreateBuffer({ .sizeInBytes = sizeBytes,
			.usage = rhi::BufferUsage::CopySrc, .memory = rhi::MemoryAccess::Upload, .debugName = u8"RoundProbeUp" }) };
		std::memset(Device().GetMappedAddress(upload), 0, sizeBytes);
		std::memcpy(Device().GetMappedAddress(upload), kInputs, sizeof(kInputs));

		const rhi::PipelineHandle pso{ Device().CreateComputePipeline({ .computeShader = AsBytes(shaders::g_CsRoundProbe), .debugName = u8"CsRoundProbePSO" }) };
		ComputePush push{}; push.uavIndex = Device().GetUavIndex(buffer); push.width = kCount;

		SubmitAndWait(rhi::CommandQueueType::Graphics, [&](rhi::CommandContext& ctx)
			{
				ctx.CopyBuffer(buffer, 0, upload, 0, sizeBytes);
				ctx.Barrier(rhi::PipelineAccess::CopyDst, rhi::PipelineAccess::UavCompute);
				ctx.SetPipeline(pso);
				ctx.SetPushConstants(push);
				ctx.Dispatch(1, 1, 1);
				ctx.Barrier(rhi::PipelineAccess::UavCompute, rhi::PipelineAccess::CopySrc);
				ctx.CopyBuffer(readback, 0, buffer, 0, sizeBytes);
			});

		const float* results{ static_cast<const float*>(Device().GetMappedAddress(readback)) };
		for (uint32_t i = 0; i < kCount; ++i)
		{
			EXPECT_EQ(results[kCount + i], kRoundNe[i]) << "GPU round(" << kInputs[i] << ") が nearest-even でない";
			EXPECT_EQ(results[2 * kCount + i], kFloorHalf[i]) << "GPU floor(" << kInputs[i] << "+0.5) が期待と不一致";
		}

		Device().DestroyBuffer(buffer);
		Device().DestroyBuffer(readback);
		Device().DestroyBuffer(upload);
		Device().DestroyPipeline(pso);
	}

	// 2回ディスパッチをバリアで挟んで累積(マルチディスパッチ + UAVバリア)。
	TEST_F(RhiTest, ComputeMultiDispatch)
	{
		constexpr uint32_t kCount{ 256 };
		constexpr uint32_t kAdd{ 5 };

		const rhi::BufferHandle buffer{ Device().CreateBuffer({ .sizeInBytes = 16,
			.usage = rhi::BufferUsage::UnorderedAccess | rhi::BufferUsage::CopySrc | rhi::BufferUsage::CopyDst, .memory = rhi::MemoryAccess::GpuOnly, .debugName = u8"Multi" }) };
		const rhi::BufferHandle readback{ Device().CreateBuffer({ .sizeInBytes = 16,
			.usage = rhi::BufferUsage::CopyDst, .memory = rhi::MemoryAccess::Readback, .debugName = u8"MultiRb" }) };
		const rhi::BufferHandle zero{ Device().CreateBuffer({ .sizeInBytes = 16,
			.usage = rhi::BufferUsage::CopySrc, .memory = rhi::MemoryAccess::Upload, .debugName = u8"MultiZero" }) };
		std::memset(Device().GetMappedAddress(zero), 0, 16);

		const rhi::PipelineHandle pso{ Device().CreateComputePipeline({ .computeShader = AsBytes(shaders::g_CsAtomics), .debugName = u8"CsMultiPSO" }) };
		ComputePush push{}; push.uavIndex = Device().GetUavIndex(buffer); push.width = kCount; push.addValue = kAdd;

		SubmitAndWait(rhi::CommandQueueType::Graphics, [&](rhi::CommandContext& ctx)
			{
				ctx.CopyBuffer(buffer, 0, zero, 0, 16);
				ctx.Barrier(rhi::PipelineAccess::CopyDst, rhi::PipelineAccess::UavCompute);
				ctx.SetPipeline(pso);
				ctx.SetPushConstants(push);
				ctx.Dispatch((kCount + 63) / 64, 1, 1);
				ctx.Barrier(rhi::PipelineAccess::UavCompute, rhi::PipelineAccess::UavCompute); // 1回目→2回目の依存
				ctx.Dispatch((kCount + 63) / 64, 1, 1);
				ctx.Barrier(rhi::PipelineAccess::UavCompute, rhi::PipelineAccess::CopySrc);
				ctx.CopyBuffer(readback, 0, buffer, 0, 16);
			});

		const uint32_t result{ *static_cast<const uint32_t*>(Device().GetMappedAddress(readback)) };
		EXPECT_EQ(result, kCount * kAdd * 2);

		Device().DestroyBuffer(buffer);
		Device().DestroyBuffer(readback);
		Device().DestroyBuffer(zero);
		Device().DestroyPipeline(pso);
	}

	// 2D配列テクスチャの各レイヤーへcompute書き込み → レイヤー1を読み戻し。
	TEST_F(RhiTest, ComputeWriteTextureArray)
	{
		constexpr uint32_t kSize{ 32 };

		rhi::TextureCreateDesc desc{};
		desc.width = kSize; desc.height = kSize; desc.depthOrArraySize = 2;
		desc.format = rhi::TextureFormat::R8G8B8A8_Unorm;
		desc.usage = rhi::TextureUsage::UnorderedAccess | rhi::TextureUsage::CopySource;
		desc.debugName = u8"CsArray";
		const rhi::TextureHandle target{ Device().CreateTexture(desc) };
		const rhi::PipelineHandle pso{ Device().CreateComputePipeline({ .computeShader = AsBytes(shaders::g_CsWrite2DArray), .debugName = u8"CsArrayPSO" }) };

		SubmitAndWait(rhi::CommandQueueType::Graphics, [&](rhi::CommandContext& ctx)
			{
				ctx.TextureLayoutBarrier({ .texture = target, .before = rhi::PipelineAccess::Undefined, .after = rhi::PipelineAccess::UavCompute });
				ctx.SetPipeline(pso);
				for (uint32_t layer{ 0 }; layer < 2; ++layer)
				{
					ComputePush push{}; push.uavIndex = Device().GetUavIndex(target); push.width = kSize; push.height = kSize; push.arrayLayer = layer;
					ctx.SetPushConstants(push);
					ctx.Dispatch((kSize + 7) / 8, (kSize + 7) / 8, 1);
				}
				ctx.TextureLayoutBarrier({ .texture = target, .before = rhi::PipelineAccess::UavCompute, .after = rhi::PipelineAccess::CopySrc });
			});

		// レイヤー0=赤, レイヤー1=緑。
		const TestImage layer1{ ReadbackRgba8(target, 1) };
		const uint8_t* p{ layer1.PixelAt(kSize / 2, kSize / 2) };
		EXPECT_LT(p[0], 8u);
		EXPECT_GT(p[1], 240u);

		Device().DestroyTexture(target);
		Device().DestroyPipeline(pso);
	}
}
