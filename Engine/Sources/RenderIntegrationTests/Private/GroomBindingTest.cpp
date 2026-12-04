// GroomComponent → HairFeature の結線(Docs/Design/StrandHair.md §3)を実デバイスで検証する:
//  - グルーム資産(手続き生成 → cook → product)を持つコンポーネントが、HairFeature のインスタンスになる
//  - 同じ資産を使う 2 つ目のコンポーネントは GPU のグルームを共有する(インスタンスだけ増える)
//  - コンポーネントを外すとインスタンスが減り、最後の 1 つでグルームも手放す
//  - 結線時に未ロードの資産は、ロード後の再同期でインスタンスになる
//  - 手続き生成の毛玉が、実パイプライン(Hair ノード)で絵に出る
#include <ZnRenderIntegration/RenderSceneBinder.h>
#include <ZnRenderIntegration/RenderResourceBridge.h>
#include <ZnRenderIntegration/ComponentRenderBinderRegistry.h>
#include <ZnRenderer/DirectionalLightFeature.h>
#include <ZnRenderer/GpuLight.h>
#include <ZnRenderer/HairFeature.h>
#include <ZnRenderer/RenderPipeline.h>
#include <ZnRenderer/RenderScene.h>
#include <ZnRenderer/RenderSystem.h>
#include <ZnRenderer/RenderTextureSystem.h>
#include <ZnRenderCore/GpuUploadManager.h>
#include <ZnRenderCore/RenderGraph/RenderGraph.h>
#include <ZnRenderCore/RenderGraph/RenderGraphPool.h>
#include <ZnRenderCore/RenderGraph/RenderGraphRegistry.h>
#include <ZnRenderCore/RenderView.h>
#include <ZnEngine/Assets/EngineResourceTypes.h>
#include <ZnEngine/Assets/Products/GroomProduct.h>
#include <ZnEngine/Assets/ResGroom.h>
#include <ZnEngine/Assets/ResourceManager.h>
#include <ZnEngine/Components/GroomComponent.h>
#include <ZnEngine/Entity/Entity.h>
#include <ZnEngine/Entity/World.h>
#include <ZnEngine/Engine.products.generated.h>
#include <ZnAsset/AssetFile.h>
#include <ZnAsset/ProductBlob.h>
#include <ZnGroomCook/GroomCook.h>
#include <ZnGroomCook/GroomProductWriter.h>
#include <ZnRhi/Rhi.h>
#include <Passes/DeferredLighting.PsDeferredLighting.g.h> // gViewParamsCB(PerView 定数のミラー)
#include <ZnCore/Console/Console.h>
#include <gtest/gtest.h>
#include <cstdlib>
#include <ZenTesting/TempDirectory.h>

#include <chrono>
#include <cstring>
#include <filesystem>
#include <memory>
#include <string>
#include <thread>
#include <vector>

namespace zen::test
{
	namespace
	{
		struct Harness final
		{
			explicit Harness(std::unique_ptr<rhi::Device> device)
				: system{ std::move(device) }
				, scene{ system }
				, bridge{ resources, scene, system.GetRenderTextureSystem(), system.GetRenderMeshSystem(), system.GetRenderTerrainSystem() }
				, binder{ world, scene, resources, bridge }
			{
				RegisterEngineResourceTypes(resources);
			}

			~Harness()
			{
				system.GetUploads().Flush();
				system.GetDevice().EndFrame();
				system.GetDevice().WaitIdle();
			}

			/** 手続き生成の毛玉を cook して product を書き、パスを登録する(ロードはしない)。戻り値 = cook が出した線分の数。 */
			uint32_t RegisterGroom(const Guid& guid, const uint32_t strandCount)
			{
				ProceduralGroomDesc procedural{};
				procedural.strandCount = strandCount;
				procedural.pointsPerStrand = 12;
				procedural.sphereRadius = 0.1f;
				procedural.length = 0.2f;
				procedural.rootRadius = 0.0004f; // 太め(小さい画面でも見える)
				procedural.tipRadius = 0.0002f;
				GroomCookSettings settings{};
				settings.seed = guid.low;
				GroomCookResult cook{ CookGroom(GenerateProceduralGroom(procedural), settings) };
				EXPECT_TRUE(cook.ok);
				uint32_t segments{ 0 };
				for (const GroomStrand& strand : cook.cooked.strands)
				{
					segments += static_cast<uint32_t>(strand.pointCount[0]) - 1u;
				}
				const std::vector<std::byte> payload{ BuildGroomProductBlob(cook.cooked) };
				AssetFileHeader header{};
				header.assetGuid = guid;
				header.assetTypeId = ResGroom::kTypeId;
				header.schemaVersion = ProductTraits<GroomProduct>::kVersion;
				header.isProduct = true;
				const std::u8string path{ (scratch / ("groom_" + std::to_string(guid.low) + ".znasset")).u8string() };
				EXPECT_TRUE(SaveAssetFile(path.c_str(), header, Span<const std::byte>{ payload.data(), payload.size() },
					Span<const Span<const std::byte>>{}));
				resources.RegisterAssetPath(ResourceId{ guid }, path);
				return segments;
			}

			EntityHandle AddGroomEntity(const char* name, const TResourcePtr<ResGroom>& groom)
			{
				const EntityHandle entity{ world.CreateEntity(name) };
				GroomComponent* component{ new GroomComponent() };
				component->SetGroom(groom);
				world.GetEntity(entity)->AddComponent(component);
				world.NotifyEntityReady(entity);
				binder.FlushChangedEntities();
				return entity;
			}

			void PumpFrame()
			{
				resources.PumpLoads();
				binder.FlushChangedEntities();
				binder.BeginFrame(++frame);
				rhi::Device& device{ system.GetDevice() };
				device.BeginFrame();
				system.GetUploads().RetireCompleted();
				system.GetRenderTextureSystem().BeginFrame();
				system.GetUploads().Flush();
				device.EndFrame();
			}

			[[nodiscard]] HairFeature& Hair() { return scene.GetHairFeature(); }

			TempDirectory scratch{ "zen_groom_binding" };
			World world{};
			ResourceManager resources{};
			RenderSystem system;
			RenderScene scene;
			RenderResourceBridge bridge;
			RenderSceneBinder binder;
			uint64_t frame{ 0 };
		};

		/** テスト中だけ CVar を変える(抜けるときに変更前の値と優先度へ戻す。CVar はプロセス全体のグローバル)。 */
		class ScopedCVar final
		{
		public:
			ScopedCVar(const char8_t* name, const char8_t* value)
				: _cvar{ ConsoleRegistry::Get().FindCVar(StringView{ name }) }
			{
				if (_cvar != nullptr)
				{
					_state = _cvar->CaptureState();
					_set = _cvar->SetFromString(StringView{ value }, CVarSetBy::Console);
				}
			}
			~ScopedCVar()
			{
				if (_cvar != nullptr)
				{
					(void)_cvar->RestoreState(_state);
				}
			}
			ScopedCVar(const ScopedCVar&) = delete;
			ScopedCVar& operator=(const ScopedCVar&) = delete;
			[[nodiscard]] bool IsSet() const noexcept { return _set; }

		private:
			ICVar* _cvar{ nullptr };
			CVarState _state{};
			bool _set{ false };
		};

		[[nodiscard]] std::unique_ptr<rhi::Device> CreateTestDevice()
		{
			return rhi::CreateDevice(rhi::DeviceDesc{
				.validationLevel = rhi::ValidationLevel::Disabled, .rootSignature = zen::MakeGlobalRootSignatureDesc() });
		}
	}

	TEST(GroomBinding, ComponentsBecomeHairInstancesAndShareTheGroom)
	{
		std::unique_ptr<rhi::Device> device{ CreateTestDevice() };
		if (!device)
		{
			GTEST_SKIP() << "RHI デバイスを生成できません。";
		}
		RegisterEngineComponentRenderBinders();
		Harness h{ std::move(device) };
		h.PumpFrame();
		const Guid groomGuid{ 0x6A00, 0x1 };
		const uint32_t segments{ h.RegisterGroom(groomGuid, 200) };
		const TResourcePtr<ResGroom> groom{ h.resources.LoadSync<ResGroom>(ResourceId{ groomGuid }) };
		ASSERT_TRUE(groom.IsValid());
		ASSERT_TRUE(groom->IsLoaded());

		const EntityHandle a{ h.AddGroomEntity("a", groom) };
		EXPECT_EQ(h.Hair().InstanceCount(), 1u);
		EXPECT_EQ(h.Hair().GroomCount(), 1u);
		EXPECT_TRUE(h.binder.IsEntityBound(a));
		{
			std::vector<HairInstanceView> views{};
			h.Hair().CollectInstances(views);
			ASSERT_EQ(views.size(), 1u);
			EXPECT_EQ(views[0].strandCount, 200u);
			EXPECT_EQ(views[0].pointCount, static_cast<uint32_t>(groom->Points(0).size()));
			EXPECT_EQ(views[0].segmentCount, segments) << "線分の数 = 全ストランドの (点の数 − 1) の和";
			EXPECT_EQ(views[0].maxRadius, groom->MaxRadius());
			EXPECT_TRUE(views[0].points.IsValid());
			EXPECT_FLOAT_EQ(views[0].desc.widthScale, 1.0f);
		}

		// 同じ資産の 2 つ目: インスタンスだけ増える(GPU のグルームは共有)。
		const EntityHandle b{ h.AddGroomEntity("b", groom) };
		EXPECT_EQ(h.Hair().InstanceCount(), 2u);
		EXPECT_EQ(h.Hair().GroomCount(), 1u);

		// 変更駆動: セッター → flush でインスタンスの値が変わる(件数は不変)。
		h.world.GetEntity(a)->FindComponentByType<GroomComponent>()->SetWidthScale(2.5f);
		h.world.GetEntity(a)->FindComponentByType<GroomComponent>()->SetRoughness(0.7f);
		h.binder.FlushChangedEntities();
		{
			std::vector<HairInstanceView> views{};
			h.Hair().CollectInstances(views);
			ASSERT_EQ(views.size(), 2u);
			EXPECT_FLOAT_EQ(views[0].desc.widthScale, 2.5f);
			EXPECT_FLOAT_EQ(views[0].desc.shading.roughness, 0.7f);
			EXPECT_FLOAT_EQ(views[1].desc.widthScale, 1.0f);
		}

		// 外す: 1 つ目でインスタンスが減り、最後の 1 つでグルームも手放す。
		// 同期点の窓の外の破棄は描画シーンへ書かない。次の同期点(flush)で外れる。
		h.world.DestroyEntity(a);
		h.world.FlushPendingDestroys();
		EXPECT_EQ(h.Hair().InstanceCount(), 2u) << "窓の外の通知では描画シーンへ書かない";
		h.binder.FlushChangedEntities();
		EXPECT_EQ(h.Hair().InstanceCount(), 1u);
		EXPECT_EQ(h.Hair().GroomCount(), 1u);
		h.world.DestroyEntity(b);
		h.world.FlushPendingDestroys();
		h.binder.FlushChangedEntities();
		EXPECT_EQ(h.Hair().InstanceCount(), 0u);
		EXPECT_EQ(h.Hair().GroomCount(), 0u);
		EXPECT_EQ(h.binder.TrackedComponentCount(), 0u);
	}

	TEST(GroomBinding, GroomLoadedAfterBindingBecomesAnInstance)
	{
		std::unique_ptr<rhi::Device> device{ CreateTestDevice() };
		if (!device)
		{
			GTEST_SKIP() << "RHI デバイスを生成できません。";
		}
		RegisterEngineComponentRenderBinders();
		Harness h{ std::move(device) };
		h.PumpFrame();
		const Guid groomGuid{ 0x6A00, 0x2 };
		(void)h.RegisterGroom(groomGuid, 50); // パスの登録だけ(未ロード)

		// 未ロードの参照(Guid だけ)を持つコンポーネント: 追跡はされるが、まだ描くものは無い。
		const EntityHandle entity{ h.AddGroomEntity("late", TResourcePtr<ResGroom>{ groomGuid }) };
		EXPECT_EQ(h.Hair().InstanceCount(), 0u);
		EXPECT_EQ(h.binder.TrackedComponentCount(), 1u);

		// ルート側がロードを要求する(binder は要求しない)。Ready の通知で再同期されてインスタンスになる。
		const ResourceId id{ groomGuid };
		h.resources.RequestRoots(Span<const ResourceId>{ &id, 1 });
		bool bound{ false };
		for (int32_t attempt{ 0 }; attempt < 2000 && !bound; ++attempt)
		{
			h.PumpFrame();
			bound = h.Hair().InstanceCount() == 1;
			if (!bound)
			{
				std::this_thread::sleep_for(std::chrono::milliseconds{ 1 });
			}
		}
		EXPECT_TRUE(bound) << "グルームがロードされてもインスタンスにならない(state="
			<< static_cast<int32_t>(h.resources.GetState(id)) << ")";
		EXPECT_TRUE(h.binder.IsEntityBound(entity));
	}

	/**
	* 手続き生成の毛玉が、実パイプライン(Hair ノード: 投影 → 頂点ごとの照明 → ラスタ → 合成)で絵に出る。
	* 髪のあるフレームと、コンポーネントを外したフレームで、最終色が違う(毛玉の位置の画素が明るい)。
	*/
	TEST(GroomBinding, ProceduralHairBallAppearsInTheRenderedFrame)
	{
		std::unique_ptr<rhi::Device> device{ CreateTestDevice() };
		if (!device)
		{
			GTEST_SKIP() << "RHI デバイスを生成できません。";
		}
		RegisterEngineComponentRenderBinders();
		Harness h{ std::move(device) };
		h.PumpFrame();
		const Guid groomGuid{ 0x6A00, 0x3 };
		(void)h.RegisterGroom(groomGuid, 3000);
		const TResourcePtr<ResGroom> groom{ h.resources.LoadSync<ResGroom>(ResourceId{ groomGuid }) };
		ASSERT_TRUE(groom.IsValid());

		// 太陽(手前上から)。毛玉は原点、カメラは +Z 側 1.2m から原点を見る(ビュー = 平行移動だけ)。
		GpuDirectionalLight sun{};
		sun.color[0] = 1.0f; sun.color[1] = 1.0f; sun.color[2] = 1.0f;
		sun.intensity = 4.0f;
		sun.direction[0] = -0.3f; sun.direction[1] = -0.5f; sun.direction[2] = -0.81240384f;
		(void)h.scene.GetDirectionalLightFeature().AcquireLight(sun, false);
		const EntityHandle entity{ h.AddGroomEntity("ball", groom) };
		ASSERT_EQ(h.Hair().InstanceCount(), 1u);

		constexpr uint32_t kSize{ 128 };
		using PerViewConstants = generated::targets::windows_dx12::gViewParamsCB;
		RenderGraphResourcePool pool{ h.system.GetDevice() };
		const auto capture = [&]() -> std::vector<uint8_t>
		{
			rhi::Device& gpu{ h.system.GetDevice() };
			const uint32_t rowPitch{ (kSize * 4 + 255) & ~255u };
			const rhi::BufferHandle readback{ gpu.CreateBuffer({ .sizeInBytes = rowPitch * kSize,
				.usage = rhi::BufferUsage::CopyDst, .memory = rhi::MemoryAccess::Readback, .debugName = u8"GroomBindingReadback" }) };
			std::vector<uint8_t> pixels(static_cast<size_t>(kSize) * kSize * 4);
			for (uint32_t i{ 0 }; i < 3; ++i) // 数フレーム回す(転送の完了・履歴)
			{
				h.resources.PumpLoads();
				h.binder.FlushChangedEntities();
				h.binder.BeginFrame(++h.frame);
				gpu.BeginFrame();
				h.system.GetUploads().RetireCompleted();
				h.system.GetRenderTextureSystem().BeginFrame();
				h.system.GetUploads().Flush();
				{
					RenderView view{};
					view.SetDimensions(kSize, kSize);
					const Matrix44f worldToView{ Matrix44f::FromColumns(Vector4f{ 1.0f, 0.0f, 0.0f, 0.0f }, Vector4f{ 0.0f, 1.0f, 0.0f, 0.0f },
						Vector4f{ 0.0f, 0.0f, 1.0f, 0.0f }, Vector4f{ 0.0f, 0.0f, -1.2f, 1.0f }) };
					view.SetViewTransforms(worldToView, Matrix44f::PerspectiveInfiniteReverseRh(1.0471976f, 1.0f, 0.1f));
					view.SetViewId(1);
					view.SetNearPlane(0.1f);
					view.SetFrameIndex(h.frame);
					PerViewConstants perView{};
					perView.viewProj = view.GetViewProj();
					perView.invViewProj = view.GetViewProj().InverseFast();
					perView.prevViewProj = perView.viewProj;
					perView.prevInvViewProj = perView.invViewProj;
					perView.invViewProjUnjittered = perView.invViewProj;
					perView.cameraWorldPos = Vector3f{ 0.0f, 0.0f, 1.2f };
					const rhi::TransientAllocation viewConstants{ gpu.AllocateTransient(sizeof(PerViewConstants), 256) };
					std::memcpy(viewConstants.cpuAddress, &perView, sizeof(PerViewConstants));
					view.SetViewConstants(viewConstants.gpuAddress);

					RenderGraph graph{ gpu, pool };
					const RGTextureHandle finalColor{ h.system.GetOrCreateViewportPipeline(1).Render(graph, &h.scene, view,
						h.system.GetOrCreateViewState(1)) };
					const RGBufferHandle readbackHandle{ graph.ImportBuffer(u8"GroomBindingReadback", readback,
						rhi::BufferDesc{ .sizeInBytes = rowPitch * kSize, .usage = rhi::BufferUsage::CopyDst, .memory = rhi::MemoryAccess::Readback },
						rhi::PipelineAccess::CopyDst, rhi::PipelineAccess::CopyDst) };
					struct CopyData
					{
						RGTextureSRV color{};
					};
					graph.AddComputePass<CopyData>(u8"GroomBindingReadbackCopy",
						[&](ComputePassBuilder& builder, CopyData& data)
						{
							data.color = builder.Read(graph.CreateSRV(finalColor), rhi::PipelineAccess::CopySrc);
							(void)builder.Write(readbackHandle, rhi::PipelineAccess::CopyDst);
						},
						[readback, finalColor](const RenderGraphRegistry& registry, const CopyData&, rhi::CommandContext& ctx)
						{
							ctx.CopyTextureToBuffer(readback, 0, registry.GetTexture(finalColor), 0, 0);
						});
					graph.Compile();
					gpu.WaitCpu(graph.Execute());
				}
				gpu.EndFrame();
			}
			gpu.WaitIdle();
			const uint8_t* mapped{ static_cast<const uint8_t*>(gpu.GetMappedAddress(readback)) };
			for (uint32_t y{ 0 }; y < kSize; ++y)
			{
				std::memcpy(pixels.data() + static_cast<size_t>(y) * kSize * 4, mapped + static_cast<size_t>(y) * rowPitch, static_cast<size_t>(kSize) * 4);
			}
			gpu.DestroyBuffer(readback);
			return pixels;
		};

		const std::vector<uint8_t> withHair{ capture() };

		// 同じ場面を、ノード経由で別の経路でも描く(髪を外す前に)。
		// - 32bit のアトミックだけの経路(64bit のアトミックが使えない機種向け): ほぼ同じ絵。
		// - 太い毛のハードウェア経路(しきい値をごく小さく = 全部の毛を不透明の四角形で描く): 縁の扱いは違うが、毛玉は出る。
		std::vector<uint8_t> withNarrowAtomics{};
		{
			const ScopedCVar narrow{ u8"r.Hair.Atomics32", u8"1" };
			ASSERT_TRUE(narrow.IsSet());
			withNarrowAtomics = capture();
		}
		std::vector<uint8_t> withThickPath{};
		{
			const ScopedCVar thick{ u8"r.Hair.ThickWidth", u8"0.001" };
			ASSERT_TRUE(thick.IsSet());
			withThickPath = capture();
		}

		h.world.DestroyEntity(entity);
		h.world.FlushPendingDestroys();
		h.binder.FlushChangedEntities(); // 破棄の解放は同期点で行われる
		ASSERT_EQ(h.Hair().InstanceCount(), 0u);
		const std::vector<uint8_t> withoutHair{ capture() };

		// 毛玉(半径 約 0.3m・距離 1.2m = 画面の中央 1/3 ほど)の画素は、髪の無いフレームより明るい。
		uint32_t brighter{ 0 };
		uint32_t different{ 0 };
		uint32_t narrowMismatch{ 0 };
		int32_t narrowWorst{ 0 };
		uint32_t thickBrighter{ 0 };
		for (uint32_t y{ kSize / 2 - 16 }; y < kSize / 2 + 16; ++y)
		{
			for (uint32_t x{ kSize / 2 - 16 }; x < kSize / 2 + 16; ++x)
			{
				const size_t i{ (static_cast<size_t>(y) * kSize + x) * 4 };
				const int32_t lumaWith{ withHair[i] + withHair[i + 1] + withHair[i + 2] };
				const int32_t lumaWithout{ withoutHair[i] + withoutHair[i + 1] + withoutHair[i + 2] };
				brighter += lumaWith > lumaWithout + 6 ? 1u : 0u;
				different += lumaWith != lumaWithout ? 1u : 0u;
				const int32_t lumaNarrow{ withNarrowAtomics[i] + withNarrowAtomics[i + 1] + withNarrowAtomics[i + 2] };
				narrowMismatch += std::abs(lumaNarrow - lumaWith) > 12 ? 1u : 0u;
				narrowWorst = (std::max)(narrowWorst, std::abs(lumaNarrow - lumaWith));
				const int32_t lumaThick{ withThickPath[i] + withThickPath[i + 1] + withThickPath[i + 2] };
				thickBrighter += lumaThick > lumaWithout + 6 ? 1u : 0u;
			}
		}
		EXPECT_GT(brighter, 200u) << "毛玉が絵に出ていない(中央 32×32 のうち明るくなった画素 " << brighter << " / 違う画素 " << different << ")";
		// 32bit の経路は 64bit の経路と「ほぼ同じ絵」: 層の色と透過率の持ち方が違う(64bit は R11G11B10 と 16bit に詰める・32bit は float で計算し直す)ので、
		// 重なりの多い画素では数 % の差が出る(差の出どころがこの量子化だけかは未確認)。2026-11-15 の計測(RTX 3070。5 回): 輝度の和(0〜765)が 12 を超えて違う画素 18〜23 /
		// 最大の差 39 / 48 を超える画素 0。同じ経路を 2 回撮った差(フレーム番号で変わるジッタ)は 2〜4 画素・最大 44。
		// 経路が壊れているとき(断片が抜ける)は 714 画素だった = 画素数は 48 未満・最大の差は 96 未満で見分ける。
		EXPECT_LT(narrowMismatch, 48u) << "32bit のアトミックの経路の絵が、64bit の経路と違う(中央 32×32 のうち " << narrowMismatch << " 画素)";
		EXPECT_LT(narrowWorst, 96) << "32bit のアトミックの経路の絵が、64bit の経路と大きく違う画素がある(輝度の和の差 " << narrowWorst << ")";
		EXPECT_GT(thickBrighter, 200u) << "太い毛の経路で毛玉が絵に出ていない(中央 32×32 のうち " << thickBrighter << " 画素)";
		// 画面の隅(毛玉の外)は変わらない。
		for (uint32_t c{ 0 }; c < 4; ++c)
		{
			EXPECT_EQ(withHair[c], withoutHair[c]);
		}
	}
}
