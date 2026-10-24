#include <ZnRenderer/MaterialSystem.h>
#include <ZnRenderer/GpuMaterial.h>
#include <ZnRenderCore/RenderGraph/RenderGraph.h>
#include <ZnRenderCore/RenderGraph/RenderGraphDebugSnapshot.h>
#include <ZnRenderCore/RenderGraph/RenderGraphPool.h>
#include <ZnRenderCore/ShaderConstantSlot.h>
#include <ZnRhi/Rhi.h>
#include <gtest/gtest.h>
#include <cstdint>
#include <cstring>
#include <memory>

namespace zen::test
{
	namespace
	{
		/**
		* MaterialSystem と RenderGraph の順序契約:
		*   追記した Flush(CopyDst 書き)と、同一グラフで bindless 直読みするパスの間に CopyDst→SRV の
		*   遷移がグラフ本体(エピローグではなく)で出ること。読み手が DeclareMaterialBufferRead を
		*   呼ばない draw list 系のためには MaterialUploadPublish が copy 直後に遷移を確定させる。
		*/
		class MaterialSystemGraphTest : public ::testing::Test
		{
		protected:
			void SetUp() override
			{
				_device = rhi::CreateDevice(rhi::DeviceDesc{ .validationLevel = rhi::ValidationLevel::Disabled, .rootSignature = zen::MakeGlobalRootSignatureDesc() });
				if (!_device)
				{
					GTEST_SKIP() << "RHI デバイスを生成できません。";
				}
				_pool = std::make_unique<RenderGraphResourcePool>(*_device);
				_materials = std::make_unique<MaterialSystem>(*_device);
			}

			void TearDown() override
			{
				if (!_device) return;
				_device->WaitIdle();
				_materials.reset();
				_pool.reset();
				_device.reset();
			}

			[[nodiscard]] static const RenderGraphDebugSnapshot::Pass* FindPass(const RenderGraphDebugSnapshot& snap, const char8_t* name)
			{
				for (const RenderGraphDebugSnapshot::Pass& pass : snap.passes)
				{
					if (std::strcmp(reinterpret_cast<const char*>(pass.name.data()), reinterpret_cast<const char*>(name)) == 0)
					{
						return &pass;
					}
				}
				return nullptr;
			}

			/** 読み手パス(bindless 直読みの代役)。declare=true なら DeclareMaterialBufferRead を呼ぶ。 */
			void AddReader(RenderGraph& graph, const char8_t* name, const bool declare)
			{
				const MaterialBufferRef ref{ _materials->GraphRef(graph) };
				struct ReaderData final { uint32_t srv{ 0 }; };
				graph.AddComputePass<ReaderData>(name,
					[&](ComputePassBuilder& builder, ReaderData& data)
					{
						data.srv = declare ? DeclareMaterialBufferRead(builder, ref) : ref.srvIndex;
						builder.SideEffect();
					},
					[](const RenderGraphRegistry&, const ReaderData&, rhi::CommandContext&) {});
			}

			std::unique_ptr<rhi::Device> _device{};
			std::unique_ptr<RenderGraphResourcePool> _pool{};
			std::unique_ptr<MaterialSystem> _materials{};
		};
	}

	TEST_F(MaterialSystemGraphTest, FlushPublishesCopyDstToSrvBeforeReaders)
	{
		(void)_materials->Register(GpuMaterial{});

		RenderGraph graph{ *_device, *_pool };
		_materials->Flush(graph);
		AddReader(graph, u8"UndeclaredReader", /*declare*/ false); // draw list 系の代役
		AddReader(graph, u8"DeclaredReader", /*declare*/ true);
		graph.Compile();

		RenderGraphDebugSnapshot snap{};
		graph.BuildDebugSnapshot(snap);
		EXPECT_EQ(snap.validationErrors, 0u);

		const RenderGraphDebugSnapshot::Pass* const upload{ FindPass(snap, u8"MaterialUpload") };
		const RenderGraphDebugSnapshot::Pass* const publish{ FindPass(snap, u8"MaterialUploadPublish") };
		const RenderGraphDebugSnapshot::Pass* const declared{ FindPass(snap, u8"DeclaredReader") };
		ASSERT_NE(upload, nullptr);
		ASSERT_NE(publish, nullptr);
		ASSERT_NE(declared, nullptr);
		EXPECT_FALSE(upload->culled);
		EXPECT_FALSE(publish->culled);
		// publish が copy 直後に CopyDst→SRV のグローバルバリアを持つ(= 後続の未宣言読み手より前に確定)。
		EXPECT_EQ(publish->barrierCount, 1u);
		// 宣言済み読み手は publish が済ませているので追加バリア不要。
		EXPECT_EQ(declared->barrierCount, 0u);
		// 同一グラフで import は 1 回だけ(二重 import は追跡状態が割れる)。
		uint32_t materialBuffers{ 0 };
		for (const RenderGraphDebugSnapshot::Buffer& buffer : snap.buffers)
		{
			if (std::strcmp(reinterpret_cast<const char*>(buffer.name.data()), "MaterialSystemBuffer") == 0)
			{
				++materialBuffers;
				EXPECT_TRUE(buffer.imported);
			}
		}
		EXPECT_EQ(materialBuffers, 1u);
		// 有効な SRV index が出ている。
		EXPECT_NE(_materials->BufferSrvIndex(), rhi::InvalidBindlessIndex);
	}

	TEST_F(MaterialSystemGraphTest, NoAppendFlushAddsNoPassesAndDeclaredReadIsBarrierFree)
	{
		// 追記無しのグラフ: Flush はパスを積まない。読み手が TrackedHandle を import しても
		// 定常アクセス(import 現在状態 = 宣言マスク)なのでバリアは 0(順序フックだけ)。
		(void)_materials->Register(GpuMaterial{});
		{
			RenderGraph graph{ *_device, *_pool };
			_materials->Flush(graph);
			graph.Compile();
			graph.Execute();
		}
		RenderGraph graph{ *_device, *_pool };
		_materials->Flush(graph); // 差分ゼロ = no-op
		AddReader(graph, u8"DeclaredReader", /*declare*/ true);
		graph.Compile();
		RenderGraphDebugSnapshot snap{};
		graph.BuildDebugSnapshot(snap);
		EXPECT_EQ(snap.validationErrors, 0u);
		EXPECT_EQ(FindPass(snap, u8"MaterialUpload"), nullptr);
		EXPECT_EQ(FindPass(snap, u8"MaterialUploadPublish"), nullptr);
		const RenderGraphDebugSnapshot::Pass* const declared{ FindPass(snap, u8"DeclaredReader") };
		ASSERT_NE(declared, nullptr);
		EXPECT_EQ(declared->barrierCount, 0u);
	}

	TEST_F(MaterialSystemGraphTest, GrowthRegeneratesBufferAndRetracks)
	{
		(void)_materials->Register(GpuMaterial{});
		{
			RenderGraph graph{ *_device, *_pool };
			_materials->Flush(graph);
			graph.Compile();
			graph.Execute();
		}
		const uint32_t srvBefore{ _materials->BufferSrvIndex() };
		// 初期容量(1024B)を超えるまで追記 → 再生成+全量コピー。
		for (int i = 0; i < 64; ++i)
		{
			(void)_materials->Register(GpuMaterial{});
		}
		RenderGraph graph{ *_device, *_pool };
		_materials->Flush(graph);
		AddReader(graph, u8"DeclaredReader", /*declare*/ true);
		graph.Compile();
		RenderGraphDebugSnapshot snap{};
		graph.BuildDebugSnapshot(snap);
		EXPECT_EQ(snap.validationErrors, 0u);
		const RenderGraphDebugSnapshot::Pass* const publish{ FindPass(snap, u8"MaterialUploadPublish") };
		ASSERT_NE(publish, nullptr);
		EXPECT_EQ(publish->barrierCount, 1u);
		EXPECT_NE(_materials->BufferSrvIndex(), srvBefore); // 再生成で index は変わる(消費者は record 時 pull の規約)
		graph.Execute();
		_device->WaitIdle();
	}
}
