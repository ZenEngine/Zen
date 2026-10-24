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
// GPU が書いた間接引数での描画・ディスパッチ(DrawIndirect / DrawIndexedIndirect / DispatchMeshIndirect(mesh のみ・task + mesh)/
// DispatchIndirect、各 1 コマンドと 3 コマンド)のテストは agfx の src/agfx/agfx_tests/tests/indirect_common.{h,cpp} /
// test_draw_indirect*.cpp / test_draw_indexed_indirect*.cpp / test_draw_mesh_indirect*.cpp / test_draw_task_mesh_indirect*.cpp /
// test_dispatch_indirect.cpp と data/tests/golden を基に移植した。
// Copyright 2026 Amélie Heinrich
// MIT License — 再頒布時は上記著作権表示と許諾文の保持が必要。全文: Engine/Sources/RhiTests/Golden/LICENSE
//
// 手順(全種共通): count を 0 に戻す → producer コンピュート(1 グループ × 3 スレッド、commandCount で自分で打ち切る)が
// InterlockedAdd で取ったスロットへ間接引数を書く → UAV → IndirectArgs のバリア → 間接実行(maxCount = 3、count バッファで打ち切り)。
//
// 注意: drawID(コマンドごとのルート定数)は **検証していない**。Zen の間接シグネチャはルート定数を注入しないので、
// 列番号(元テストの drawID 相当)は間接引数の中に埋めて運ぶ(Draw = 頂点数 6(列+1)、DrawIndexed = startIndex と index 値、
// DispatchMesh = グループ数 X)。Draw で startVertex を使わないのは、D3D の SV_VertexID が StartVertexLocation を含まないため。
// このテストが確かめるのは「GPU が書いた引数の往復」と「count バッファによる打ち切り」と
// (task + mesh 版は)「task → mesh の payload 越境」まで。
namespace zen::test
{
	namespace
	{
		constexpr uint32_t kSize{ 128 };
		constexpr uint32_t kMaxCommands{ 3 };
		// 3 コマンド × 最大 20 B(DrawIndexed)を 16 B 境界へ切り上げた大きさ。
		constexpr uint64_t kArgsBytes{ 64 };
		constexpr uint64_t kCountBytes{ 16 };

		enum class IndirectKind : uint8_t
		{
			Draw,
			DrawIndexed,
			DrawMesh,
			DrawTaskMesh,
			Dispatch,
		};

		// Indirect.slang の cbuffer IndirectPush と一致。
		struct IndirectPush
		{
			uint32_t argsUav{ 0 };
			uint32_t countUav{ 0 };
			uint32_t commandCount{ 0 };
			uint32_t verticesSrv{ 0 };
			uint32_t destinationUav{ 0 };
			uint32_t width{ kSize };
			uint32_t height{ kSize };
			uint32_t pad0{ 0 };
		};
		static_assert(sizeof(IndirectPush) == 32);

		/** 間接引数 1 コマンドの dword 数(D3D12 の DRAW / DRAW_INDEXED / DISPATCH_MESH / DISPATCH 引数)。 */
		[[nodiscard]] uint32_t ArgsStrideDwords(IndirectKind kind)
		{
			switch (kind)
			{
			case IndirectKind::Draw:
				return 4;
			case IndirectKind::DrawIndexed:
				return 5;
			case IndirectKind::DrawMesh:
			case IndirectKind::DrawTaskMesh:
			case IndirectKind::Dispatch:
				return 3;
			}
			return 3;
		}

		/**
		* 実行前に args へ入れておく値。producer が書かなかったスロットが実行されると golden からずれるものにする
		* (count の打ち切りが効かない・producer が書いていない、のどちらも画像に出る)。
		*/
		[[nodiscard]] std::vector<uint32_t> PrefillArgs(IndirectKind kind)
		{
			std::vector<uint32_t> words(static_cast<size_t>(kArgsBytes / 4), 0u);
			const uint32_t stride{ ArgsStrideDwords(kind) };
			for (uint32_t slot{ 0 }; slot < kMaxCommands; ++slot)
			{
				uint32_t* w{ words.data() + static_cast<size_t>(slot) * stride };
				switch (kind)
				{
				case IndirectKind::Draw:
					// 列 0..2 をすべて描く Draw(18 頂点)。
					w[0] = 18; w[1] = 1; w[2] = 0; w[3] = 0;
					break;
				case IndirectKind::DrawIndexed:
					w[0] = 6; w[1] = 1; w[2] = 12; w[3] = 0; w[4] = 0;
					break;
				case IndirectKind::DrawMesh:
				case IndirectKind::DrawTaskMesh:
					// 列 0..1 を描く 2 グループ。
					w[0] = 2; w[1] = 1; w[2] = 1;
					break;
				case IndirectKind::Dispatch:
					// 左上 8x8 だけを書く 1 グループ。
					w[0] = 1; w[1] = 1; w[2] = 1;
					break;
				}
			}
			return words;
		}

		[[nodiscard]] std::vector<uint32_t> ToWords(const std::vector<std::byte>& bytes)
		{
			std::vector<uint32_t> words(bytes.size() / 4);
			std::memcpy(words.data(), bytes.data(), words.size() * 4);
			return words;
		}

		/** インデックス描画の頂点(float2 pos + float2 pad = 16 B)。列 c の角 0 = 左下, 1 = 右下, 2 = 右上, 3 = 左上。 */
		struct ColumnVertex
		{
			float pos[2]{};
			float pad[2]{};
		};
		static_assert(sizeof(ColumnVertex) == 16);

		struct IndirectCase
		{
			IndirectKind kind;
			uint32_t commandCount;
			const char* golden;
		};

		struct IndirectResult
		{
			TestImage image{};
			std::vector<uint32_t> args{};
			uint32_t count{ 0 };
		};
	}

	class GoldenIndirectTest : public GoldenRhiTest, public ::testing::WithParamInterface<IndirectCase>
	{
	public:
		[[nodiscard]] IndirectResult RenderIndirect(IndirectKind kind, uint32_t commandCount)
		{
			const LinearColor clear{ 0.0f, 0.0f, 0.0f, 1.0f };
			const bool isDispatch{ kind == IndirectKind::Dispatch };

			// 対象。dispatch 版はコンピュートが全画素を書くので、事前にマゼンタで埋めて「書かれなかった画素」を golden との差で出す。
			rhi::TextureHandle target{};
			if (isDispatch)
			{
				rhi::TextureCreateDesc desc{};
				desc.width = kSize;
				desc.height = kSize;
				desc.format = rhi::TextureFormat::R8G8B8A8_Unorm;
				desc.usage = rhi::TextureUsage::UnorderedAccess | rhi::TextureUsage::CopySource | rhi::TextureUsage::CopyDestination;
				desc.debugName = u8"IndirectDispatchTarget";
				target = Device().CreateTexture(desc);
				std::vector<uint8_t> magenta(static_cast<size_t>(kSize) * kSize * 4);
				for (size_t i{ 0 }; i < magenta.size(); i += 4)
				{
					magenta[i + 0] = 255;
					magenta[i + 1] = 0;
					magenta[i + 2] = 255;
					magenta[i + 3] = 255;
				}
				UploadTexture(target, magenta.data(), 0, 0, rhi::PipelineAccess::Undefined, rhi::PipelineAccess::UavCompute);
			}
			else
			{
				target = CreateTarget(kSize, kSize, rhi::TextureFormat::R8G8B8A8_Unorm, clear, rhi::TextureUsage::None, u8"IndirectTarget");
			}

			// args / count。count は毎回 0 から(producer は InterlockedAdd するだけ)。
			const std::vector<uint32_t> prefill{ PrefillArgs(kind) };
			const uint32_t zeros[kCountBytes / 4]{};
			const rhi::BufferHandle prefillUpload{ CreateUploadBuffer(prefill.data(), kArgsBytes, rhi::BufferUsage::CopySrc, u8"IndirectArgsPrefill") };
			const rhi::BufferHandle zeroUpload{ CreateUploadBuffer(zeros, kCountBytes, rhi::BufferUsage::CopySrc, u8"IndirectCountZero") };
			const rhi::BufferUsage gpuUsage{ rhi::BufferUsage::UnorderedAccess | rhi::BufferUsage::Indirect | rhi::BufferUsage::CopySrc | rhi::BufferUsage::CopyDst };
			const rhi::BufferHandle args{ Device().CreateBuffer({ .sizeInBytes = kArgsBytes, .usage = gpuUsage,
				.memory = rhi::MemoryAccess::GpuOnly, .debugName = u8"IndirectArgs" }) };
			const rhi::BufferHandle count{ Device().CreateBuffer({ .sizeInBytes = kCountBytes, .usage = gpuUsage,
				.memory = rhi::MemoryAccess::GpuOnly, .debugName = u8"IndirectCount" }) };

			// インデックス描画のホスト側の表(列 c: 頂点 4c..4c+3、インデックス c*4 + {0,1,2, 0,2,3})。
			rhi::BufferHandle vertexBuffer{};
			rhi::BufferHandle indexBuffer{};
			constexpr uint32_t kIndexCount{ kMaxCommands * 6 };
			if (kind == IndirectKind::DrawIndexed)
			{
				ColumnVertex vertices[kMaxCommands * 4]{};
				uint32_t indices[kIndexCount]{};
				for (uint32_t c{ 0 }; c < kMaxCommands; ++c)
				{
					const float x0{ -0.85f + 0.6f * static_cast<float>(c) };
					const float x1{ x0 + 0.5f };
					vertices[c * 4 + 0] = { .pos = { x0, -0.5f } };
					vertices[c * 4 + 1] = { .pos = { x1, -0.5f } };
					vertices[c * 4 + 2] = { .pos = { x1, 0.5f } };
					vertices[c * 4 + 3] = { .pos = { x0, 0.5f } };
					const uint32_t corners[6]{ 0, 1, 2, 0, 2, 3 };
					for (uint32_t i{ 0 }; i < 6; ++i)
					{
						indices[c * 6 + i] = c * 4 + corners[i];
					}
				}
				vertexBuffer = CreateUploadBuffer(vertices, sizeof(vertices), rhi::BufferUsage::ShaderResource, u8"IndirectColumnVertices");
				indexBuffer = CreateUploadBuffer(indices, sizeof(indices), rhi::BufferUsage::Index, u8"IndirectColumnIndices");
			}

			// producer と consumer。
			Span<const std::byte> producerShader{};
			switch (kind)
			{
			case IndirectKind::Draw:
				producerShader = AsBytes(shaders::g_CsIndirectProduceDraw);
				break;
			case IndirectKind::DrawIndexed:
				producerShader = AsBytes(shaders::g_CsIndirectProduceDrawIndexed);
				break;
			case IndirectKind::DrawMesh:
			case IndirectKind::DrawTaskMesh:
				producerShader = AsBytes(shaders::g_CsIndirectProduceDrawMesh);
				break;
			case IndirectKind::Dispatch:
				producerShader = AsBytes(shaders::g_CsIndirectProduceDispatch);
				break;
			}
			const rhi::PipelineHandle producer{ Device().CreateComputePipeline({ .computeShader = producerShader, .debugName = u8"IndirectProducerPSO" }) };

			rhi::PipelineHandle consumer{};
			switch (kind)
			{
			case IndirectKind::Draw:
				consumer = CreateColorPipeline(AsBytes(shaders::g_VsIndirectColumn), AsBytes(shaders::g_PsIndirectColumn), "IndirectDrawPSO");
				break;
			case IndirectKind::DrawIndexed:
				consumer = CreateColorPipeline(AsBytes(shaders::g_VsIndirectColumnIndexed), AsBytes(shaders::g_PsIndirectColumn), "IndirectDrawIndexedPSO");
				break;
			case IndirectKind::DrawMesh:
			case IndirectKind::DrawTaskMesh:
			{
				rhi::MeshPipelineDesc desc{};
				if (kind == IndirectKind::DrawTaskMesh)
				{
					desc.amplificationShader = AsBytes(shaders::g_AsIndirectColumn);
					desc.meshShader = AsBytes(shaders::g_MsIndirectColumnPayload);
				}
				else
				{
					desc.meshShader = AsBytes(shaders::g_MsIndirectColumn);
				}
				desc.pixelShader = AsBytes(shaders::g_PsIndirectColumnMesh);
				desc.raster.cullMode = rhi::CullMode::None;
				desc.numColorTargets = 1;
				desc.colorFormats[0] = rhi::TextureFormat::R8G8B8A8_Unorm;
				desc.debugName = u8"IndirectMeshPSO";
				consumer = Device().CreateMeshPipeline(desc);
				break;
			}
			case IndirectKind::Dispatch:
				consumer = Device().CreateComputePipeline({ .computeShader = AsBytes(shaders::g_CsIndirectColumn), .debugName = u8"IndirectDispatchPSO" });
				break;
			}

			IndirectPush push{};
			push.argsUav = Device().GetUavIndex(args);
			push.countUav = Device().GetUavIndex(count);
			push.commandCount = commandCount;
			push.verticesSrv = vertexBuffer.IsValid() ? Device().GetSrvIndex(vertexBuffer) : 0u;
			push.destinationUav = isDispatch ? Device().GetUavIndex(target) : 0u;

			SubmitAndWait(rhi::CommandQueueType::Graphics, [&](rhi::CommandContext& ctx)
				{
					// 1) args を既知の値で埋め、count を 0 に戻す。
					ctx.CopyBuffer(args, 0, prefillUpload, 0, kArgsBytes);
					ctx.CopyBuffer(count, 0, zeroUpload, 0, kCountBytes);
					ctx.Barrier(rhi::PipelineAccess::CopyDst, rhi::PipelineAccess::UavCompute);

					// 2) producer(1 グループ × 3 スレッド)。
					ctx.SetPipeline(producer);
					ctx.SetPushConstants(push);
					ctx.Dispatch(1);
					ctx.Barrier(rhi::PipelineAccess::UavCompute, rhi::PipelineAccess::IndirectArgs);

					// 3) 間接実行。
					if (isDispatch)
					{
						ctx.SetPipeline(consumer);
						ctx.SetPushConstants(push);
						ctx.DispatchIndirect(args, 0);
						ctx.TextureLayoutBarrier({ .texture = target, .before = rhi::PipelineAccess::UavCompute, .after = rhi::PipelineAccess::CopySrc });
					}
					else
					{
						ctx.TextureLayoutBarrier({ .texture = target, .before = rhi::PipelineAccess::Undefined, .after = rhi::PipelineAccess::Rtv });
						rhi::RenderingInfo info{};
						info.numColorAttachments = 1;
						info.colorAttachments[0] = { .texture = target, .action = rhi::RenderTargetAction::Clear_Store, .clearColor = clear };
						ctx.BeginRendering(info);
						ctx.SetPipeline(consumer);
						ctx.SetPushConstants(push);
						switch (kind)
						{
						case IndirectKind::Draw:
							ctx.DrawIndirect(args, 0, kMaxCommands, count, 0);
							break;
						case IndirectKind::DrawIndexed:
							ctx.SetIndexBuffer(Device().GetGpuAddress(indexBuffer), kIndexCount * sizeof(uint32_t), rhi::IndexFormat::Uint32);
							ctx.DrawIndexedIndirect(args, 0, kMaxCommands, count, 0);
							break;
						case IndirectKind::DrawMesh:
						case IndirectKind::DrawTaskMesh:
							// DispatchMeshIndirect は count バッファを取らない。producer が未使用スロットへ 0 グループを書く。
							ctx.DispatchMeshIndirect(args, 0, kMaxCommands);
							break;
						case IndirectKind::Dispatch:
							break;
						}
						ctx.EndRendering();
						ctx.TextureLayoutBarrier({ .texture = target, .before = rhi::PipelineAccess::Rtv, .after = rhi::PipelineAccess::CopySrc });
					}
					ctx.Barrier(rhi::PipelineAccess::IndirectArgs, rhi::PipelineAccess::CopySrc);
				});

			IndirectResult result{};
			result.image = ReadbackRgba8(target);
			result.args = ToWords(ReadbackBuffer(args, kArgsBytes));
			result.count = ToWords(ReadbackBuffer(count, 4))[0];

			Device().DestroyPipeline(consumer);
			Device().DestroyPipeline(producer);
			if (indexBuffer.IsValid())
			{
				Device().DestroyBuffer(indexBuffer);
			}
			if (vertexBuffer.IsValid())
			{
				Device().DestroyBuffer(vertexBuffer);
			}
			Device().DestroyBuffer(count);
			Device().DestroyBuffer(args);
			Device().DestroyBuffer(zeroUpload);
			Device().DestroyBuffer(prefillUpload);
			Device().DestroyTexture(target);
			return result;
		}
	};

	// 期待する間接引数(producer が書いた後)。追記順は非決定なので、Draw / DrawIndexed は先頭 commandCount 個を
	// 開始位置で並べ替えて比べる。残りのスロットは事前に埋めた値のまま(producer が commandCount を越えて書いていない)。
	TEST_P(GoldenIndirectTest, Render)
	{
		const IndirectCase& param{ GetParam() };
		const IndirectResult result{ RenderIndirect(param.kind, param.commandCount) };
		const std::vector<uint32_t> prefill{ PrefillArgs(param.kind) };
		const uint32_t stride{ ArgsStrideDwords(param.kind) };
		ASSERT_EQ(result.args.size(), prefill.size());

		switch (param.kind)
		{
		case IndirectKind::Draw:
		case IndirectKind::DrawIndexed:
		{
			EXPECT_EQ(result.count, param.commandCount) << "count = producer が追記したコマンド数";
			// Draw は列を頂点数(6(列+1)、開始 0)で、DrawIndexed は開始インデックス(6 × 列、6 個)で運ぶ。
			const bool isDraw{ param.kind == IndirectKind::Draw };
			std::vector<uint32_t> columnKeys{};
			for (uint32_t slot{ 0 }; slot < param.commandCount; ++slot)
			{
				const uint32_t* w{ result.args.data() + static_cast<size_t>(slot) * stride };
				EXPECT_EQ(w[1], 1u) << "slot " << slot;
				EXPECT_EQ(w[3], 0u) << "slot " << slot;
				if (isDraw)
				{
					EXPECT_EQ(w[2], 0u) << "slot " << slot;
					columnKeys.push_back(w[0]);
				}
				else
				{
					EXPECT_EQ(w[0], 6u) << "slot " << slot;
					EXPECT_EQ(w[4], 0u) << "slot " << slot;
					columnKeys.push_back(w[2]);
				}
			}
			std::sort(columnKeys.begin(), columnKeys.end());
			for (uint32_t i{ 0 }; i < param.commandCount; ++i)
			{
				EXPECT_EQ(columnKeys[i], isDraw ? 6u * (i + 1) : 6u * i) << (isDraw ? "頂点数" : "開始インデックス") << "(列 " << i << ")";
			}
			for (size_t i{ static_cast<size_t>(param.commandCount) * stride }; i < static_cast<size_t>(kMaxCommands) * stride; ++i)
			{
				EXPECT_EQ(result.args[i], prefill[i]) << "producer が commandCount を越えて書いた(dword " << i << ")";
			}
			break;
		}
		case IndirectKind::DrawMesh:
		case IndirectKind::DrawTaskMesh:
			EXPECT_EQ(result.count, param.commandCount) << "count = producer が出したコマンド数";
			for (uint32_t slot{ 0 }; slot < kMaxCommands; ++slot)
			{
				const uint32_t* w{ result.args.data() + static_cast<size_t>(slot) * stride };
				EXPECT_EQ(w[0], slot < param.commandCount ? slot + 1 : 0u) << "slot " << slot << " のグループ数 X(= 列 + 1、未使用は 0)";
				EXPECT_EQ(w[1], 1u) << "slot " << slot;
				EXPECT_EQ(w[2], 1u) << "slot " << slot;
			}
			break;
		case IndirectKind::Dispatch:
			EXPECT_EQ(result.count, param.commandCount);
			EXPECT_EQ(result.args[0], (kSize + 7) / 8);
			EXPECT_EQ(result.args[1], (kSize + 7) / 8);
			EXPECT_EQ(result.args[2], 1u);
			break;
		}

		EXPECT_TRUE(MatchesGolden(result.image, param.golden));
	}

	INSTANTIATE_TEST_SUITE_P(Commands, GoldenIndirectTest, ::testing::Values(
		// 1 コマンド: 赤い列 1 本。打ち切りが live count を越えれば列が増え(事前値 = 青の列等)、届かなければ真っ黒。
		IndirectCase{ IndirectKind::Draw, 1, "draw_indirect.png" },
		// 3 コマンド: 赤緑青。列番号は頂点数で運ぶ(drawID は未検証)。
		IndirectCase{ IndirectKind::Draw, 3, "draw_indirect_multi.png" },
		IndirectCase{ IndirectKind::DrawIndexed, 1, "draw_indexed_indirect.png" },
		// 位置は GPU が書いた startIndex 経由でホストの表から、色は index 値 / 4(元テストの色 = drawID は未検証)。
		IndirectCase{ IndirectKind::DrawIndexed, 3, "draw_indexed_indirect_multi.png" },
		IndirectCase{ IndirectKind::DrawMesh, 1, "draw_mesh_indirect.png" },
		// コマンド i = (i + 1) グループ → 列 0..i を同色で重ね塗り(drawID の mesh ステージ到達は未検証)。
		IndirectCase{ IndirectKind::DrawMesh, 3, "draw_mesh_indirect_multi.png" },
		IndirectCase{ IndirectKind::DrawTaskMesh, 1, "draw_task_mesh_indirect.png" },
		// task が列を payload で mesh へ渡す。payload が渡らなければ全部列 0 の赤になる。
		IndirectCase{ IndirectKind::DrawTaskMesh, 3, "draw_task_mesh_indirect_multi.png" },
		// producer が対象サイズからグループ数 (16, 16, 1) を書く。足りなければ事前のマゼンタが残る。
		IndirectCase{ IndirectKind::Dispatch, 1, "dispatch_indirect.png" }),
		[](const ::testing::TestParamInfo<IndirectCase>& info) { return GoldenCaseName(info.param.golden); });
}
// @thirdparty End - agfx
