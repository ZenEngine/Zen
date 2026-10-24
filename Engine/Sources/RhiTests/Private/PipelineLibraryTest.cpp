#include "RhiTestFixture.h"
#include "../Shaders/Generated/TestShaders.h"
#include "../Shaders/Generated/GoldenShaders.h"
#include <ZnRhi/PipelineLibraryStore.h>
#include <ZnRhi/PipelineDescHash.h>
#include <memory>

// PipelineLibrary(PSO バイナリの保存・再利用。Docs/Design/PipelineLibrary.md)。D3D12 だけ(Null は常に無効)。
#if defined(ZEN_RHI_D3D12)
namespace zen::test
{
	namespace
	{
		[[nodiscard]] std::unique_ptr<rhi::Device> CreateDeviceWithStore(rhi::PipelineLibraryStore* store,
			const rhi::ValidationLevel level = rhi::ValidationLevel::Disabled, const bool disable = false)
		{
			return rhi::CreateDevice(rhi::DeviceDesc{
				.validationLevel = level,
				.rootSignature = TestRootSignatureDesc(),
				.pipelineLibraryStore = store,
				.disablePipelineLibrary = disable });
		}

		[[nodiscard]] rhi::GraphicsPipelineDesc BaseGraphicsDesc()
		{
			rhi::GraphicsPipelineDesc desc{};
			desc.vertexShader = RhiTest::AsBytes(shaders::g_VsFullscreenGeom);
			desc.pixelShader = RhiTest::AsBytes(shaders::g_PsAlpha);
			desc.topology = rhi::PrimitiveTopology::TriangleList;
			desc.raster.cullMode = rhi::CullMode::None;
			desc.numColorTargets = 1;
			desc.colorFormats[0] = rhi::TextureFormat::R8G8B8A8_Unorm;
			desc.depthFormat = rhi::TextureFormat::D32_Float_S8_Uint;
			desc.depthStencil.depthTestEnable = true;
			desc.depthStencil.depthCompareOp = rhi::CompareOp::GreaterEqual;
			desc.debugName = u8"PipelineLibraryTest.Graphics";
			return desc;
		}

		[[nodiscard]] rhi::MeshPipelineDesc BaseMeshDesc()
		{
			rhi::MeshPipelineDesc desc{};
			desc.meshShader = RhiTest::AsBytes(shaders::g_MsMeshDrawTwoTriangles);
			desc.pixelShader = RhiTest::AsBytes(shaders::g_PsMeshDrawTriangle);
			desc.raster.cullMode = rhi::CullMode::None;
			desc.numColorTargets = 1;
			desc.colorFormats[0] = rhi::TextureFormat::R8G8B8A8_Unorm;
			desc.debugName = u8"PipelineLibraryTest.Mesh";
			return desc;
		}

		[[nodiscard]] rhi::ComputePipelineDesc ComputeDesc(const bool alternate = false)
		{
			return rhi::ComputePipelineDesc{
				.computeShader = alternate ? RhiTest::AsBytes(shaders::g_CsTextureLoad) : RhiTest::AsBytes(shaders::g_CsWrite2D),
				.debugName = u8"PipelineLibraryTest.Compute" };
		}

		/** 3 種類の PSO を 1 本ずつ作る(作れたら true)。ハンドルはデバイス破棄でまとめて解放されるので返さない。 */
		[[nodiscard]] bool CreateAllKinds(rhi::Device& device)
		{
			return device.CreateGraphicsPipeline(BaseGraphicsDesc()).IsValid()
				&& device.CreateMeshPipeline(BaseMeshDesc()).IsValid()
				&& device.CreateComputePipeline(ComputeDesc()).IsValid();
		}

		/** GPU が ID3D12PipelineLibrary に対応しているか(実装の結果ではなく D3D12 の機能問い合わせで独立に判定)。 */
		[[nodiscard]] bool HardwareSupportsPipelineLibrary(rhi::Device& device)
		{
			D3D12_FEATURE_DATA_SHADER_CACHE cache{};
			return SUCCEEDED(device.GetD3D12Device()->CheckFeatureSupport(D3D12_FEATURE_SHADER_CACHE, &cache, sizeof(cache)))
				&& (cache.SupportFlags & D3D12_SHADER_CACHE_SUPPORT_LIBRARY) != 0;
		}

		/**
		* デバイスを作れなければ SKIP。GPU が非対応なら SKIP。対応しているのにライブラリが有効でなければ**失敗**
		* (初期化や破損からの復旧を壊したときに SKIP へ逃げないように、対応有無は実装の結果と独立に見る)。
		*/
#define ZEN_REQUIRE_PIPELINE_LIBRARY(devicePtr) \
		if (!(devicePtr)) { GTEST_SKIP() << "RHIデバイスを生成できません"; } \
		if (!HardwareSupportsPipelineLibrary(*(devicePtr))) { GTEST_SKIP() << "この GPU は ID3D12PipelineLibrary に非対応"; } \
		ASSERT_TRUE((devicePtr)->GetPipelineLibraryStats().enabled) << "GPU は対応しているのに PipelineLibrary が有効になっていない"

		/** 既定 store の登録を、失敗で途中 return しても元に戻す(store の後に宣言 = store より先に戻る)。 */
		class ScopedDefaultStore final
		{
		public:
			explicit ScopedDefaultStore(rhi::PipelineLibraryStore* store) : _previous{ rhi::GetDefaultPipelineLibraryStore() }
			{
				rhi::SetDefaultPipelineLibraryStore(store);
			}
			~ScopedDefaultStore() { rhi::SetDefaultPipelineLibraryStore(_previous); }
			ScopedDefaultStore(const ScopedDefaultStore&) = delete;
			ScopedDefaultStore& operator=(const ScopedDefaultStore&) = delete;
		private:
			rhi::PipelineLibraryStore* _previous{ nullptr };
		};
	}

	// 3 種類すべて、別のデバイスでライブラリから当たる(どれか 1 種類のロードを壊すと落ちる)。
	TEST(PipelineLibrary, AllKindsLoadOnSecondDevice)
	{
		rhi::PipelineLibraryStore store{};
		{
			std::unique_ptr<rhi::Device> a{ CreateDeviceWithStore(&store) };
			ZEN_REQUIRE_PIPELINE_LIBRARY(a);
			ASSERT_TRUE(CreateAllKinds(*a));
			const rhi::PipelineLibraryStats stats{ a->GetPipelineLibraryStats() };
			EXPECT_EQ(stats.loaded, 0u) << "空の store から始めたのに当たった";
			EXPECT_EQ(stats.stored, 3u);
			a->WaitIdle();
		}
		EXPECT_FALSE(store.GetData().empty()) << "デバイス破棄で store へ書き戻されていない";

		std::unique_ptr<rhi::Device> b{ CreateDeviceWithStore(&store) };
		ASSERT_NE(b, nullptr);
		ASSERT_TRUE(CreateAllKinds(*b));
		const rhi::PipelineLibraryStats stats{ b->GetPipelineLibraryStats() };
		EXPECT_EQ(stats.loaded, 3u) << "graphics / mesh / compute のどれかがライブラリから当たらなかった";
		EXPECT_EQ(stats.stored, 0u);
	}

	// 同時に生きていた 2 つのデバイスの新規分が、どちらも残る(合流を壊すと落ちる)。
	TEST(PipelineLibrary, ConcurrentDevicesKeepBothAdditions)
	{
		rhi::PipelineLibraryStore store{};
		{
			std::unique_ptr<rhi::Device> a{ CreateDeviceWithStore(&store) };
			ZEN_REQUIRE_PIPELINE_LIBRARY(a);
			std::unique_ptr<rhi::Device> b{ CreateDeviceWithStore(&store) };
			ASSERT_NE(b, nullptr);
			ASSERT_TRUE(a->CreateComputePipeline(ComputeDesc(false)).IsValid()); // A に X
			ASSERT_TRUE(b->CreateComputePipeline(ComputeDesc(true)).IsValid());  // B に Y
			a->WaitIdle();
			a.reset(); // A が先に書き戻す(store の世代が進む)
			b->WaitIdle();
			b.reset(); // B は合流して書き戻す
		}
		std::unique_ptr<rhi::Device> c{ CreateDeviceWithStore(&store) };
		ASSERT_NE(c, nullptr);
		ASSERT_TRUE(c->CreateComputePipeline(ComputeDesc(false)).IsValid());
		ASSERT_TRUE(c->CreateComputePipeline(ComputeDesc(true)).IsValid());
		EXPECT_EQ(c->GetPipelineLibraryStats().loaded, 2u) << "A か B の新規分が store から消えた";
	}

	// 読んだ内容を捨てずに次へ渡す(A の X が、X を作らない B を経ても C で当たる)。
	TEST(PipelineLibrary, RetainsAcrossThreeDevices)
	{
		rhi::PipelineLibraryStore store{};
		{
			std::unique_ptr<rhi::Device> a{ CreateDeviceWithStore(&store) };
			ZEN_REQUIRE_PIPELINE_LIBRARY(a);
			ASSERT_TRUE(a->CreateComputePipeline(ComputeDesc(false)).IsValid());
			a->WaitIdle();
		}
		{
			std::unique_ptr<rhi::Device> b{ CreateDeviceWithStore(&store) };
			ASSERT_NE(b, nullptr);
			ASSERT_TRUE(b->CreateComputePipeline(ComputeDesc(true)).IsValid());
			b->WaitIdle();
		}
		std::unique_ptr<rhi::Device> c{ CreateDeviceWithStore(&store) };
		ASSERT_NE(c, nullptr);
		ASSERT_TRUE(c->CreateComputePipeline(ComputeDesc(false)).IsValid());
		ASSERT_TRUE(c->CreateComputePipeline(ComputeDesc(true)).IsValid());
		EXPECT_EQ(c->GetPipelineLibraryStats().loaded, 2u);
	}

	// 記述の 1 項目だけ違う PSO は別の名前になる(PipelineDescHash の入力漏れがあると stored が増えず落ちる)。
	// 記述にメンバを足したら、ここにも 1 行足す。
	TEST(PipelineLibrary, DistinguishesEveryDescField)
	{
		rhi::PipelineLibraryStore store{};
		std::unique_ptr<rhi::Device> device{ CreateDeviceWithStore(&store) };
		ZEN_REQUIRE_PIPELINE_LIBRARY(device);

		using Mutator = void (*)(rhi::GraphicsPipelineDesc&);
		const Mutator mutators[]
		{
			[](rhi::GraphicsPipelineDesc& d) { d.topology = rhi::PrimitiveTopology::TriangleStrip; },
			[](rhi::GraphicsPipelineDesc& d) { d.raster.cullMode = rhi::CullMode::Back; },
			[](rhi::GraphicsPipelineDesc& d) { d.raster.frontCounterClockwise = !d.raster.frontCounterClockwise; },
			[](rhi::GraphicsPipelineDesc& d) { d.raster.wireframe = true; },
			[](rhi::GraphicsPipelineDesc& d) { d.raster.depthClipEnable = false; },
			[](rhi::GraphicsPipelineDesc& d) { d.raster.depthBias = 4; },
			[](rhi::GraphicsPipelineDesc& d) { d.raster.depthBiasClamp = 0.5f; },
			[](rhi::GraphicsPipelineDesc& d) { d.raster.slopeScaledDepthBias = 1.5f; },
			[](rhi::GraphicsPipelineDesc& d) { d.depthStencil.depthTestEnable = false; },
			[](rhi::GraphicsPipelineDesc& d) { d.depthStencil.depthWriteEnable = true; },
			[](rhi::GraphicsPipelineDesc& d) { d.depthStencil.depthCompareOp = rhi::CompareOp::Less; },
			[](rhi::GraphicsPipelineDesc& d) { d.depthStencil.stencilTestEnable = true; },
			[](rhi::GraphicsPipelineDesc& d) { d.depthStencil.stencilTestEnable = true; d.depthStencil.stencilReadMask = 0x0F; },
			[](rhi::GraphicsPipelineDesc& d) { d.depthStencil.stencilTestEnable = true; d.depthStencil.stencilWriteMask = 0x0F; },
			[](rhi::GraphicsPipelineDesc& d) { d.depthStencil.stencilTestEnable = true; d.depthStencil.frontFace.compareOp = rhi::CompareOp::Equal; },
			[](rhi::GraphicsPipelineDesc& d) { d.depthStencil.stencilTestEnable = true; d.depthStencil.frontFace.failOp = rhi::StencilOp::Zero; },
			[](rhi::GraphicsPipelineDesc& d) { d.depthStencil.stencilTestEnable = true; d.depthStencil.frontFace.passOp = rhi::StencilOp::Replace; },
			[](rhi::GraphicsPipelineDesc& d) { d.depthStencil.stencilTestEnable = true; d.depthStencil.frontFace.depthFailOp = rhi::StencilOp::Invert; },
			[](rhi::GraphicsPipelineDesc& d) { d.depthStencil.stencilTestEnable = true; d.depthStencil.backFace.compareOp = rhi::CompareOp::Equal; },
			[](rhi::GraphicsPipelineDesc& d) { d.depthStencil.stencilTestEnable = true; d.depthStencil.backFace.failOp = rhi::StencilOp::Zero; },
			[](rhi::GraphicsPipelineDesc& d) { d.depthStencil.stencilTestEnable = true; d.depthStencil.backFace.passOp = rhi::StencilOp::Replace; },
			[](rhi::GraphicsPipelineDesc& d) { d.depthStencil.stencilTestEnable = true; d.depthStencil.backFace.depthFailOp = rhi::StencilOp::Invert; },
			[](rhi::GraphicsPipelineDesc& d) { d.blend[0].blendEnable = true; },
			[](rhi::GraphicsPipelineDesc& d) { d.blend[0].blendEnable = true; d.blend[0].srcColor = rhi::BlendFactor::SrcAlpha; },
			[](rhi::GraphicsPipelineDesc& d) { d.blend[0].blendEnable = true; d.blend[0].dstColor = rhi::BlendFactor::InvSrcAlpha; },
			[](rhi::GraphicsPipelineDesc& d) { d.blend[0].blendEnable = true; d.blend[0].colorOp = rhi::BlendOp::Subtract; },
			[](rhi::GraphicsPipelineDesc& d) { d.blend[0].blendEnable = true; d.blend[0].srcAlpha = rhi::BlendFactor::SrcAlpha; },
			[](rhi::GraphicsPipelineDesc& d) { d.blend[0].blendEnable = true; d.blend[0].dstAlpha = rhi::BlendFactor::InvSrcAlpha; },
			[](rhi::GraphicsPipelineDesc& d) { d.blend[0].blendEnable = true; d.blend[0].alphaOp = rhi::BlendOp::Subtract; },
			[](rhi::GraphicsPipelineDesc& d) { d.blend[0].writeMask = 0x7; },
			[](rhi::GraphicsPipelineDesc& d) { d.colorFormats[0] = rhi::TextureFormat::R16G16B16A16_Float; },
			[](rhi::GraphicsPipelineDesc& d) { d.colorSrgb[0] = true; },
			[](rhi::GraphicsPipelineDesc& d) { d.depthFormat = rhi::TextureFormat::D32_Float; },
			[](rhi::GraphicsPipelineDesc& d) { d.pixelShader = RhiTest::AsBytes(shaders::g_PsDiscard); },
		};

		const rhi::GraphicsPipelineDesc base{ BaseGraphicsDesc() };
		ASSERT_TRUE(device->CreateGraphicsPipeline(base).IsValid());
		uint32_t expectedStored{ 1 };
		for (const Mutator mutate : mutators)
		{
			rhi::GraphicsPipelineDesc desc{ base };
			mutate(desc);
			ASSERT_NE(rhi::PipelineDescHash::Of(desc), rhi::PipelineDescHash::Of(base)) << "項目 " << expectedStored << " がハッシュに入っていない";
			ASSERT_TRUE(device->CreateGraphicsPipeline(desc).IsValid()) << "項目 " << expectedStored;
			++expectedStored;
			EXPECT_EQ(device->GetPipelineLibraryStats().stored, expectedStored) << "項目 " << (expectedStored - 1) << " が同じ名前で保存されなかった";
		}
		// 同じ記述を再度作ると stored は増えず(PsoCache を通らない直接呼び出しでも、ライブラリの中で同一視される = Load が当たる)。
		ASSERT_TRUE(device->CreateGraphicsPipeline(base).IsValid());
		EXPECT_EQ(device->GetPipelineLibraryStats().stored, expectedStored);
		EXPECT_EQ(device->GetPipelineLibraryStats().loaded, 1u);
	}

#if ZEN_BUILD_DEBUG
	// 検証レベルが違うデバイス同士ではバイナリを共有しない(保守的な分離)。同じレベル同士では当たる(対照)。
	TEST(PipelineLibrary, ValidationLevelsDoNotShareButSameLevelHits)
	{
		rhi::PipelineLibraryStore store{};
		{
			std::unique_ptr<rhi::Device> full{ CreateDeviceWithStore(&store, rhi::ValidationLevel::Full) };
			ZEN_REQUIRE_PIPELINE_LIBRARY(full);
			ASSERT_TRUE(full->CreateComputePipeline(ComputeDesc()).IsValid());
			full->WaitIdle();
		}
		{
			std::unique_ptr<rhi::Device> full2{ CreateDeviceWithStore(&store, rhi::ValidationLevel::Full) };
			ASSERT_NE(full2, nullptr);
			ASSERT_TRUE(full2->CreateComputePipeline(ComputeDesc()).IsValid());
			EXPECT_EQ(full2->GetPipelineLibraryStats().loaded, 1u) << "Full 同士で当たらない(Full 側の保存が壊れている)";
			full2->WaitIdle();
		}
		{
			std::unique_ptr<rhi::Device> disabled{ CreateDeviceWithStore(&store, rhi::ValidationLevel::Disabled) };
			ASSERT_NE(disabled, nullptr);
			ASSERT_TRUE(disabled->CreateComputePipeline(ComputeDesc()).IsValid());
			EXPECT_EQ(disabled->GetPipelineLibraryStats().loaded, 0u) << "Full で作った PSO が Disabled のデバイスへ載った";
			disabled->WaitIdle();
		}
		std::unique_ptr<rhi::Device> disabled2{ CreateDeviceWithStore(&store, rhi::ValidationLevel::Disabled) };
		ASSERT_NE(disabled2, nullptr);
		ASSERT_TRUE(disabled2->CreateComputePipeline(ComputeDesc()).IsValid());
		EXPECT_EQ(disabled2->GetPipelineLibraryStats().loaded, 1u) << "Disabled 同士で当たらない";
	}
#endif

	// 壊れた store でも動き、次のデバイスでは当たる(壊れたら永久に無効にする実装だと落ちる)。
	TEST(PipelineLibrary, CorruptStoreRecoversOnNextDevice)
	{
		rhi::PipelineLibraryStore store{};
		{
			TArray<std::byte> garbage{};
			garbage.Resize(1024);
			for (size_t i = 0; i < garbage.Num(); ++i) { garbage[i] = static_cast<std::byte>(i * 7u + 3u); }
			store.SetData(std::move(garbage));
		}
		{
			std::unique_ptr<rhi::Device> a{ CreateDeviceWithStore(&store) };
			ZEN_REQUIRE_PIPELINE_LIBRARY(a);
			ASSERT_TRUE(a->CreateComputePipeline(ComputeDesc()).IsValid());
			EXPECT_EQ(a->GetPipelineLibraryStats().stored, 1u);
			a->WaitIdle();
		}
		std::unique_ptr<rhi::Device> b{ CreateDeviceWithStore(&store) };
		ASSERT_NE(b, nullptr);
		ASSERT_TRUE(b->CreateComputePipeline(ComputeDesc()).IsValid());
		EXPECT_EQ(b->GetPipelineLibraryStats().loaded, 1u);
	}

	// 既定 store が登録されていても disablePipelineLibrary のデバイスは読まず書かない。null は既定を使う。
	TEST(PipelineLibrary, DisabledFlagIgnoresDefaultStore)
	{
		rhi::PipelineLibraryStore store{};
		const ScopedDefaultStore scopedDefault{ &store }; // store の後に宣言 = 先に戻る
		{
			std::unique_ptr<rhi::Device> disabled{ CreateDeviceWithStore(nullptr, rhi::ValidationLevel::Disabled, true) };
			if (!disabled) { GTEST_SKIP() << "RHIデバイスを生成できません"; }
			if (!HardwareSupportsPipelineLibrary(*disabled)) { GTEST_SKIP() << "この GPU は ID3D12PipelineLibrary に非対応"; }
			EXPECT_FALSE(disabled->GetPipelineLibraryStats().enabled);
			ASSERT_TRUE(disabled->CreateComputePipeline(ComputeDesc()).IsValid());
			disabled->WaitIdle();
		}
		EXPECT_TRUE(store.GetData().empty()) << "無効のデバイスが store へ書いた";
		{
			std::unique_ptr<rhi::Device> byDefault{ CreateDeviceWithStore(nullptr) };
			ZEN_REQUIRE_PIPELINE_LIBRARY(byDefault);
			ASSERT_TRUE(byDefault->CreateComputePipeline(ComputeDesc()).IsValid());
			byDefault->WaitIdle();
		}
		EXPECT_FALSE(store.GetData().empty()) << "null = 既定 store を使うはずなのに書かれていない";
	}

	// グローバルルートシグネチャは PSO の一部(記述には無い)。違うルートシグネチャのデバイス同士ではバイナリを共有しない。
	TEST(PipelineLibrary, RootSignatureIsPartOfName)
	{
		rhi::PipelineLibraryStore store{};
		{
			std::unique_ptr<rhi::Device> a{ CreateDeviceWithStore(&store) };
			ZEN_REQUIRE_PIPELINE_LIBRARY(a);
			ASSERT_TRUE(a->CreateComputePipeline(ComputeDesc()).IsValid());
			a->WaitIdle();
		}
		rhi::GlobalRootSignatureDesc other{ TestRootSignatureDesc() };
		other.rootCbvCount += 1;
		std::unique_ptr<rhi::Device> b{ rhi::CreateDevice(rhi::DeviceDesc{
			.validationLevel = rhi::ValidationLevel::Disabled, .rootSignature = other, .pipelineLibraryStore = &store }) };
		ASSERT_NE(b, nullptr);
		ASSERT_TRUE(b->CreateComputePipeline(ComputeDesc()).IsValid());
		EXPECT_EQ(b->GetPipelineLibraryStats().loaded, 0u) << "ルートシグネチャが違うのに当たった(名前に入っていない)";
		EXPECT_EQ(b->GetPipelineLibraryStats().stored, 1u);
	}

	// ハッシュの入力漏れ(GPU 不要): 3 種類の記述の**全メンバ**について、1 つだけ変えたらハッシュが変わること。
	// 記述にメンバを足したら、ここに 1 行足す(GPU で回す DistinguishesEveryDescField は graphics の代表だけ)。
	TEST(PipelineLibrary, HashCoversEveryDescMember)
	{
		const std::byte bytesA[]{ std::byte{ 1 }, std::byte{ 2 }, std::byte{ 3 } };
		const std::byte bytesB[]{ std::byte{ 1 }, std::byte{ 2 }, std::byte{ 4 } };
		const std::byte bytesC[]{ std::byte{ 9 } };
		const zen::Span<const std::byte> a{ bytesA, 3 };
		const zen::Span<const std::byte> b{ bytesB, 3 };
		const zen::Span<const std::byte> c{ bytesC, 1 };

		// graphics
		{
			rhi::GraphicsPipelineDesc base{};
			base.vertexShader = a;
			base.pixelShader = a;
			base.numColorTargets = 2;
			base.depthFormat = rhi::TextureFormat::D32_Float_S8_Uint;
			const rhi::PipelineDescHash baseHash{ rhi::PipelineDescHash::Of(base) };
			using Mutator = void (*)(rhi::GraphicsPipelineDesc&, zen::Span<const std::byte>);
			const Mutator mutators[]
			{
				[](rhi::GraphicsPipelineDesc& d, zen::Span<const std::byte> x) { d.vertexShader = x; },
				[](rhi::GraphicsPipelineDesc& d, zen::Span<const std::byte> x) { d.pixelShader = x; },
				[](rhi::GraphicsPipelineDesc& d, zen::Span<const std::byte>) { d.topology = rhi::PrimitiveTopology::TriangleStrip; },
				[](rhi::GraphicsPipelineDesc& d, zen::Span<const std::byte>) { d.raster.cullMode = rhi::CullMode::None; },
				[](rhi::GraphicsPipelineDesc& d, zen::Span<const std::byte>) { d.raster.frontCounterClockwise = !d.raster.frontCounterClockwise; },
				[](rhi::GraphicsPipelineDesc& d, zen::Span<const std::byte>) { d.raster.wireframe = true; },
				[](rhi::GraphicsPipelineDesc& d, zen::Span<const std::byte>) { d.raster.depthClipEnable = false; },
				[](rhi::GraphicsPipelineDesc& d, zen::Span<const std::byte>) { d.raster.depthBias = 1; },
				[](rhi::GraphicsPipelineDesc& d, zen::Span<const std::byte>) { d.raster.depthBiasClamp = 1.0f; },
				[](rhi::GraphicsPipelineDesc& d, zen::Span<const std::byte>) { d.raster.slopeScaledDepthBias = 1.0f; },
				[](rhi::GraphicsPipelineDesc& d, zen::Span<const std::byte>) { d.depthStencil.depthTestEnable = true; },
				[](rhi::GraphicsPipelineDesc& d, zen::Span<const std::byte>) { d.depthStencil.depthWriteEnable = true; },
				[](rhi::GraphicsPipelineDesc& d, zen::Span<const std::byte>) { d.depthStencil.depthCompareOp = rhi::CompareOp::Less; },
				[](rhi::GraphicsPipelineDesc& d, zen::Span<const std::byte>) { d.depthStencil.stencilTestEnable = true; },
				[](rhi::GraphicsPipelineDesc& d, zen::Span<const std::byte>) { d.depthStencil.stencilReadMask = 1; },
				[](rhi::GraphicsPipelineDesc& d, zen::Span<const std::byte>) { d.depthStencil.stencilWriteMask = 1; },
				[](rhi::GraphicsPipelineDesc& d, zen::Span<const std::byte>) { d.depthStencil.frontFace.compareOp = rhi::CompareOp::Less; },
				[](rhi::GraphicsPipelineDesc& d, zen::Span<const std::byte>) { d.depthStencil.frontFace.failOp = rhi::StencilOp::Zero; },
				[](rhi::GraphicsPipelineDesc& d, zen::Span<const std::byte>) { d.depthStencil.frontFace.passOp = rhi::StencilOp::Zero; },
				[](rhi::GraphicsPipelineDesc& d, zen::Span<const std::byte>) { d.depthStencil.frontFace.depthFailOp = rhi::StencilOp::Zero; },
				[](rhi::GraphicsPipelineDesc& d, zen::Span<const std::byte>) { d.depthStencil.backFace.compareOp = rhi::CompareOp::Less; },
				[](rhi::GraphicsPipelineDesc& d, zen::Span<const std::byte>) { d.depthStencil.backFace.failOp = rhi::StencilOp::Zero; },
				[](rhi::GraphicsPipelineDesc& d, zen::Span<const std::byte>) { d.depthStencil.backFace.passOp = rhi::StencilOp::Zero; },
				[](rhi::GraphicsPipelineDesc& d, zen::Span<const std::byte>) { d.depthStencil.backFace.depthFailOp = rhi::StencilOp::Zero; },
				[](rhi::GraphicsPipelineDesc& d, zen::Span<const std::byte>) { d.blend[1].blendEnable = true; },
				[](rhi::GraphicsPipelineDesc& d, zen::Span<const std::byte>) { d.blend[1].srcColor = rhi::BlendFactor::Zero; },
				[](rhi::GraphicsPipelineDesc& d, zen::Span<const std::byte>) { d.blend[1].dstColor = rhi::BlendFactor::One; },
				[](rhi::GraphicsPipelineDesc& d, zen::Span<const std::byte>) { d.blend[1].colorOp = rhi::BlendOp::Max; },
				[](rhi::GraphicsPipelineDesc& d, zen::Span<const std::byte>) { d.blend[1].srcAlpha = rhi::BlendFactor::Zero; },
				[](rhi::GraphicsPipelineDesc& d, zen::Span<const std::byte>) { d.blend[1].dstAlpha = rhi::BlendFactor::One; },
				[](rhi::GraphicsPipelineDesc& d, zen::Span<const std::byte>) { d.blend[1].alphaOp = rhi::BlendOp::Max; },
				[](rhi::GraphicsPipelineDesc& d, zen::Span<const std::byte>) { d.blend[1].writeMask = 1; },
				[](rhi::GraphicsPipelineDesc& d, zen::Span<const std::byte>) { d.numColorTargets = 1; },
				[](rhi::GraphicsPipelineDesc& d, zen::Span<const std::byte>) { d.colorFormats[1] = rhi::TextureFormat::R16G16B16A16_Float; },
				[](rhi::GraphicsPipelineDesc& d, zen::Span<const std::byte>) { d.colorSrgb[1] = true; },
				[](rhi::GraphicsPipelineDesc& d, zen::Span<const std::byte>) { d.depthFormat = rhi::TextureFormat::D32_Float; },
				[](rhi::GraphicsPipelineDesc& d, zen::Span<const std::byte>) { d.numSamples = 4; },
			};
			uint32_t index{ 0 };
			for (const Mutator mutate : mutators)
			{
				rhi::GraphicsPipelineDesc desc{ base };
				mutate(desc, b);
				EXPECT_NE(rhi::PipelineDescHash::Of(desc), baseHash) << "graphics 項目 " << index;
				++index;
			}
			// debugName は同一性に含めない / 未使用スロット(index >= numColorTargets)も含めない
			rhi::GraphicsPipelineDesc named{ base };
			named.debugName = u8"x";
			EXPECT_EQ(rhi::PipelineDescHash::Of(named), baseHash);
			rhi::GraphicsPipelineDesc unused{ base };
			unused.blend[3].blendEnable = true;
			EXPECT_EQ(rhi::PipelineDescHash::Of(unused), baseHash);
			// シェーダは中身で比べる(長さ違いも別)
			rhi::GraphicsPipelineDesc shaderLen{ base };
			shaderLen.pixelShader = c;
			EXPECT_NE(rhi::PipelineDescHash::Of(shaderLen), baseHash);
		}
		// mesh
		{
			rhi::MeshPipelineDesc base{};
			base.meshShader = a;
			base.pixelShader = a;
			base.numColorTargets = 1;
			const rhi::PipelineDescHash baseHash{ rhi::PipelineDescHash::Of(base) };
			rhi::MeshPipelineDesc d1{ base }; d1.amplificationShader = c;
			rhi::MeshPipelineDesc d2{ base }; d2.meshShader = b;
			rhi::MeshPipelineDesc d3{ base }; d3.pixelShader = b;
			rhi::MeshPipelineDesc d4{ base }; d4.raster.cullMode = rhi::CullMode::None;
			rhi::MeshPipelineDesc d5{ base }; d5.depthStencil.stencilTestEnable = true;
			rhi::MeshPipelineDesc d6{ base }; d6.blend[0].blendEnable = true;
			rhi::MeshPipelineDesc d7{ base }; d7.colorFormats[0] = rhi::TextureFormat::R16G16B16A16_Float;
			rhi::MeshPipelineDesc d8{ base }; d8.colorSrgb[0] = true;
			rhi::MeshPipelineDesc d9{ base }; d9.depthFormat = rhi::TextureFormat::D32_Float;
			rhi::MeshPipelineDesc d10{ base }; d10.numSamples = 2;
			rhi::MeshPipelineDesc d11{ base }; d11.numColorTargets = 0;
			uint32_t index{ 1 };
			for (const rhi::MeshPipelineDesc* d : { &d1, &d2, &d3, &d4, &d5, &d6, &d7, &d8, &d9, &d10, &d11 })
			{
				EXPECT_NE(rhi::PipelineDescHash::Of(*d), baseHash) << "mesh 項目 " << index;
				++index;
			}
			// graphics と mesh は種別タグで区別(同じ状態でも別ハッシュ)
			rhi::GraphicsPipelineDesc g{};
			g.vertexShader = a;
			g.pixelShader = a;
			g.numColorTargets = 1;
			EXPECT_NE(rhi::PipelineDescHash::Of(g), baseHash);
		}
		// compute
		{
			const rhi::ComputePipelineDesc base{ .computeShader = a };
			const rhi::ComputePipelineDesc other{ .computeShader = b };
			const rhi::ComputePipelineDesc named{ .computeShader = a, .debugName = u8"x" };
			EXPECT_NE(rhi::PipelineDescHash::Of(base), rhi::PipelineDescHash::Of(other));
			EXPECT_EQ(rhi::PipelineDescHash::Of(base), rhi::PipelineDescHash::Of(named));
		}
	}
}
#endif
