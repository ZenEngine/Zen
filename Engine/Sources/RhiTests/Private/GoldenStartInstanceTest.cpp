#include "GoldenTestCommon.h"
#include "../Shaders/Generated/GoldenShaders.h"
#include <ZnCore/Math/Color.h>
#include <ZnRhi/Rhi.h>
#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <cstring>
#include <vector>

// @thirdparty Begin - agfx
// 複数コマンドの間接描画の場面と golden は agfx の src/agfx/agfx_tests/tests/indirect_common.{h,cpp} /
// test_draw_indirect_multi.cpp / test_draw_indexed_indirect_multi.cpp と data/tests/golden を基にした。
// Copyright 2026 Amélie Heinrich
// MIT License — 再頒布時は上記著作権表示と許諾文の保持が必要。全文: Engine/Sources/RhiTests/Golden/LICENSE
//
// 間接コマンドを startInstance で識別できるかの検証(SM 6.8 の SV_StartInstanceLocation)。
// Zen の間接シグネチャはコマンドごとの定数(drawID)を注入しないので、その代わりに「startInstance = コマンドの識別子」と
// する案がある。この案は SM 6.8 を要るので、ここでは
//   1) デバイスが SM 6.8 に対応しているか、
//   2) 直接 Draw の firstInstance が SV_StartInstanceLocation に届くか、
//   3) GPU が書いた間接引数(3 コマンド、count バッファで打ち切り)の startInstance が届き、各コマンドを区別できるか
// を確かめる。SV_InstanceID が 0 から数える(startInstance を含まない)ことも同時に見る(破れるとシェーダがマゼンタを出す)。
namespace zen::test
{
	namespace
	{
		constexpr uint32_t kSize{ 128 };
		constexpr uint32_t kCommands{ 3 };
		constexpr uint64_t kArgsBytes{ 64 }; // 3 × 20 B(DrawIndexed)を 16 B 境界へ
		constexpr uint64_t kCountBytes{ 16 };

		// StartInstance.slang の cbuffer StartInstancePush と一致。
		struct StartInstancePush
		{
			uint32_t argsUav{ 0 };
			uint32_t countUav{ 0 };
			uint32_t commandCount{ 0 };
			uint32_t pad0{ 0 };
		};
		static_assert(sizeof(StartInstancePush) == 16);

		enum class StartInstanceMode : uint8_t
		{
			DirectDraw,      // CPU から Draw(6, 1, 0, 列) を 3 回
			IndirectDraw,    // GPU が書いた D3D12_DRAW_ARGUMENTS × 3
			IndirectIndexed, // GPU が書いた D3D12_DRAW_INDEXED_ARGUMENTS × 3
		};

		struct StartInstanceCase
		{
			StartInstanceMode mode;
			const char* golden;
		};
	}

	class GoldenStartInstanceTest : public GoldenRhiTest, public ::testing::WithParamInterface<StartInstanceCase>
	{
	};

	TEST_F(GoldenRhiTest, DeviceSupportsShaderModel68)
	{
		D3D12_FEATURE_DATA_SHADER_MODEL shaderModel{ .HighestShaderModel = D3D_SHADER_MODEL_6_8 };
		ASSERT_TRUE(SUCCEEDED(Device().GetD3D12Device()->CheckFeatureSupport(D3D12_FEATURE_SHADER_MODEL, &shaderModel, sizeof(shaderModel))));
		EXPECT_GE(static_cast<uint32_t>(shaderModel.HighestShaderModel), static_cast<uint32_t>(D3D_SHADER_MODEL_6_8))
			<< "HighestShaderModel = 0x" << std::hex << static_cast<uint32_t>(shaderModel.HighestShaderModel);
	}

	TEST_P(GoldenStartInstanceTest, IdentifyCommandByStartInstance)
	{
		const StartInstanceCase& param{ GetParam() };
		const bool indexed{ param.mode == StartInstanceMode::IndirectIndexed };
		const LinearColor clear{ 0.0f, 0.0f, 0.0f, 1.0f };
		const rhi::TextureHandle target{ CreateTarget(kSize, kSize, rhi::TextureFormat::R8G8B8A8_Unorm, clear, rhi::TextureUsage::None, u8"StartInstanceTarget") };

		rhi::GraphicsPipelineDesc desc{};
		desc.vertexShader = indexed ? AsBytes(shaders::g_VsStartInstanceColumnIndexed) : AsBytes(shaders::g_VsStartInstanceColumn);
		desc.pixelShader = AsBytes(shaders::g_PsStartInstanceColumn);
		desc.raster.cullMode = rhi::CullMode::None;
		desc.numColorTargets = 1;
		desc.colorFormats[0] = rhi::TextureFormat::R8G8B8A8_Unorm;
		desc.debugName = u8"StartInstancePSO";
		const rhi::PipelineHandle pso{ Device().CreateGraphicsPipeline(desc) };
		ASSERT_TRUE(pso.IsValid()) << "SM 6.8 の頂点シェーダで PSO を作れない";

		const rhi::BufferUsage gpuUsage{ rhi::BufferUsage::UnorderedAccess | rhi::BufferUsage::Indirect | rhi::BufferUsage::CopySrc | rhi::BufferUsage::CopyDst };
		const rhi::BufferHandle args{ Device().CreateBuffer({ .sizeInBytes = kArgsBytes, .usage = gpuUsage, .debugName = u8"StartInstanceArgs" }) };
		const rhi::BufferHandle count{ Device().CreateBuffer({ .sizeInBytes = kCountBytes, .usage = gpuUsage, .debugName = u8"StartInstanceCount" }) };
		const uint32_t zeros[kArgsBytes / 4]{};
		const rhi::BufferHandle zeroUpload{ CreateUploadBuffer(zeros, kArgsBytes, rhi::BufferUsage::CopySrc, u8"StartInstanceZero") };
		const uint32_t indices[6]{ 0, 1, 2, 0, 2, 3 };
		const rhi::BufferHandle indexBuffer{ CreateUploadBuffer(indices, sizeof(indices), rhi::BufferUsage::Index, u8"StartInstanceIndices") };

		const rhi::PipelineHandle producer{ Device().CreateComputePipeline({
			.computeShader = indexed ? AsBytes(shaders::g_CsStartInstanceProduceDrawIndexed) : AsBytes(shaders::g_CsStartInstanceProduceDraw),
			.debugName = u8"StartInstanceProducerPSO" }) };
		const StartInstancePush push{ .argsUav = Device().GetUavIndex(args), .countUav = Device().GetUavIndex(count), .commandCount = kCommands };

		SubmitAndWait(rhi::CommandQueueType::Graphics, [&](rhi::CommandContext& ctx)
			{
				const bool indirect{ param.mode != StartInstanceMode::DirectDraw };
				if (indirect)
				{
					ctx.CopyBuffer(args, 0, zeroUpload, 0, kArgsBytes);
					ctx.CopyBuffer(count, 0, zeroUpload, 0, kCountBytes);
					ctx.Barrier(rhi::PipelineAccess::CopyDst, rhi::PipelineAccess::UavCompute);
					ctx.SetPipeline(producer);
					ctx.SetPushConstants(push);
					ctx.Dispatch(1);
					ctx.Barrier(rhi::PipelineAccess::UavCompute, rhi::PipelineAccess::IndirectArgs);
				}

				ctx.TextureLayoutBarrier({ .texture = target, .before = rhi::PipelineAccess::Undefined, .after = rhi::PipelineAccess::Rtv });
				rhi::RenderingInfo info{};
				info.numColorAttachments = 1;
				info.colorAttachments[0] = { .texture = target, .action = rhi::RenderTargetAction::Clear_Store, .clearColor = clear };
				ctx.BeginRendering(info);
				ctx.SetPipeline(pso);
				switch (param.mode)
				{
				case StartInstanceMode::DirectDraw:
					for (uint32_t column{ 0 }; column < kCommands; ++column)
					{
						ctx.Draw(6, 1, 0, column);
					}
					break;
				case StartInstanceMode::IndirectDraw:
					ctx.DrawIndirect(args, 0, kCommands, count, 0);
					break;
				case StartInstanceMode::IndirectIndexed:
					ctx.SetIndexBuffer(Device().GetGpuAddress(indexBuffer), sizeof(indices), rhi::IndexFormat::Uint32);
					ctx.DrawIndexedIndirect(args, 0, kCommands, count, 0);
					break;
				}
				ctx.EndRendering();
				ctx.TextureLayoutBarrier({ .texture = target, .before = rhi::PipelineAccess::Rtv, .after = rhi::PipelineAccess::CopySrc });
				if (indirect)
				{
					ctx.Barrier(rhi::PipelineAccess::IndirectArgs, rhi::PipelineAccess::CopySrc);
				}
			});

		const TestImage image{ ReadbackRgba8(target) };
		if (param.mode != StartInstanceMode::DirectDraw)
		{
			// GPU が書いた startInstance が列 0..2 を 1 回ずつ持つこと(追記順は非決定なので並べ替えて比べる)。
			const std::vector<std::byte> countBytes{ ReadbackBuffer(count, 4) };
			const std::vector<std::byte> argBytes{ ReadbackBuffer(args, kArgsBytes) };
			uint32_t written{ 0 };
			std::memcpy(&written, countBytes.data(), sizeof(written));
			EXPECT_EQ(written, kCommands);
			const uint32_t strideDwords{ indexed ? 5u : 4u };
			const uint32_t startInstanceDword{ indexed ? 4u : 3u };
			std::vector<uint32_t> starts{};
			for (uint32_t slot{ 0 }; slot < kCommands; ++slot)
			{
				uint32_t value{ 0 };
				std::memcpy(&value, argBytes.data() + (static_cast<size_t>(slot) * strideDwords + startInstanceDword) * 4, sizeof(value));
				starts.push_back(value);
			}
			std::sort(starts.begin(), starts.end());
			for (uint32_t i{ 0 }; i < kCommands; ++i)
			{
				EXPECT_EQ(starts[i], i) << "startInstance(列 " << i << ")";
			}
		}
		// 3 列が赤 / 緑 / 青で出る = 各コマンドが自分の startInstance を読めた(読めなければ全部が列 0 に重なる)。
		EXPECT_TRUE(MatchesGolden(image, param.golden));

		Device().DestroyPipeline(producer);
		Device().DestroyBuffer(indexBuffer);
		Device().DestroyBuffer(zeroUpload);
		Device().DestroyBuffer(count);
		Device().DestroyBuffer(args);
		Device().DestroyPipeline(pso);
		Device().DestroyTexture(target);
	}

	INSTANTIATE_TEST_SUITE_P(Modes, GoldenStartInstanceTest, ::testing::Values(
		StartInstanceCase{ StartInstanceMode::DirectDraw, "draw_indirect_multi.png" },
		StartInstanceCase{ StartInstanceMode::IndirectDraw, "draw_indirect_multi.png" },
		StartInstanceCase{ StartInstanceMode::IndirectIndexed, "draw_indexed_indirect_multi.png" }),
		[](const ::testing::TestParamInfo<StartInstanceCase>& info)
		{
			switch (info.param.mode)
			{
			case StartInstanceMode::DirectDraw: return std::string{ "DirectDraw" };
			case StartInstanceMode::IndirectDraw: return std::string{ "IndirectDraw" };
			case StartInstanceMode::IndirectIndexed: return std::string{ "IndirectIndexed" };
			}
			return std::string{ "Unknown" };
		});
}
// @thirdparty End - agfx
