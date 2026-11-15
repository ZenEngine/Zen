// フレームパケット(Docs/Design/RenderThread_WorldPartition_FastGeo_Review.md §7-5)を検証する:
//  - FramePacketSet: 型で作る → 書ける間だけのハンドル → 登録で封じる。範囲(フレーム / view / scene)ごとに 1 つ。
//    登録前は引けない・スコープを抜けると登録される・Cancel は登録しない・退役でデストラクタが呼ばれる
//  - FrameHandoff の位相(組み立て → 公開 → 退役)と連番・完了の問い合わせ
//  - RenderViewport が XxxFramePacket だけで描くこと(実デバイス):
//     前フレームの視点行列は描画側の ViewState が持ち、入力の履歴の世代が変わると無効になる
//     ピックの要求は PickRequestFramePacket から ViewState へ渡り、その描画で PickingPass が消費する。結果は DeliverPickResults で初めてゲーム側へ渡る
//     デバッグ線とギズモの見た目は DebugLinesFramePacket / GizmoFramePacket だけから描かれる
//     入力が指す scene が破棄済みなら空シーンとして描く(破棄済みのポインタを触らない)
#include <ZnRenderIntegration/FramePacket.h>
#include <ZnRenderIntegration/ViewportRenderer.h>
#include <ZnEngine/ViewportContext.h> // ViewportContextRegistry で ViewportId を採番する(完全型が要る)
#include <ZnRenderer/RenderPipeline.h>
#include <ZnRenderer/RenderScene.h>
#include <ZnRenderer/RenderSystem.h>
#include <ZnRenderer/ViewState.h>
#include <ZnRenderCore/DebugDraw.h>
#include <ZnRenderCore/GpuUploadManager.h>
#include <ZnRenderCore/RenderGraph/RenderGraph.h>
#include <ZnRenderCore/RenderGraph/RenderGraphPool.h>
#include <ZnRenderCore/RenderGraph/RenderGraphRegistry.h>
#include <ZnRenderCore/ShaderConstantSlot.h>
#include <ZnRenderCore/TransformGizmo.h>
#include <ZnRhi/Rhi.h>
#include <gtest/gtest.h>

#include <cstring>
#include <memory>
#include <vector>

namespace zen::test
{
	namespace
	{
		constexpr uint32_t kSize{ 64 };

		[[nodiscard]] std::unique_ptr<rhi::Device> CreateTestDevice()
		{
			return rhi::CreateDevice(rhi::DeviceDesc{
				.validationLevel = rhi::ValidationLevel::Disabled, .rootSignature = zen::MakeGlobalRootSignatureDesc() });
		}

		/** テスト用の XxxFramePacket(寿命の確認用。デストラクタの回数を数える)。 */
		struct CountingFramePacket final
		{
			static constexpr const char8_t* kFramePacketName{ u8"Test.CountingFramePacket" };
			static constexpr FramePacketScope kScope{ FramePacketScope::Frame };
			~CountingFramePacket()
			{
				if (destroyed != nullptr)
				{
					++*destroyed;
				}
			}
			uint32_t* destroyed{ nullptr };
			int32_t value{ 0 };
		};

		/** テスト用の、ウィンドウごとの XxxFramePacket。 */
		struct WindowNoteFramePacket final
		{
			static constexpr const char8_t* kFramePacketName{ u8"Test.WindowNoteFramePacket" };
			static constexpr FramePacketScope kScope{ FramePacketScope::Window };
			int32_t note{ 0 };
		};

		/** 1 フレームぶんの入力(テストが 1 つずつ足す)。 */
		struct FrameInputs final
		{
			RenderScene* scene{ nullptr };
			uint64_t sceneEpoch{ 0 };
			uint32_t historyEpoch{ 1 };
			bool pick{ false };
			uint32_t pickX{ 0 };
			uint32_t pickY{ 0 };
			Span<const DebugLineSegment> debugLines{};
			const GizmoDrawState* gizmo{ nullptr };
		};

		[[nodiscard]] FrameInputs InputsFor(RenderScene* const scene, const uint32_t historyEpoch)
		{
			FrameInputs inputs{};
			inputs.scene = scene;
			inputs.sceneEpoch = scene != nullptr ? scene->Epoch() : 0;
			inputs.historyEpoch = historyEpoch;
			return inputs;
		}

		/** 描かずに描画フレームを 1 つ進める(積まれた転送を流す・読み戻しを回収する)。 */
		void PumpFrame(RenderSystem& system)
		{
			system.BeginRenderFrame();
			system.GetUploads().Flush();
			system.EndRenderFrame();
		}

		/** B8G8R8A8 の画素列(行は rowPitch ごと)。 */
		struct Image final
		{
			std::vector<uint8_t> pixels{};
			uint32_t rowPitch{ 0 };

			/** other と、どれかの色成分が threshold より大きく違う画素の数。 */
			[[nodiscard]] uint32_t CountDifferent(const Image& other, const int32_t threshold) const
			{
				uint32_t count{ 0 };
				for (uint32_t y{ 0 }; y < kSize; ++y)
				{
					for (uint32_t x{ 0 }; x < kSize; ++x)
					{
						const size_t offset{ static_cast<size_t>(y) * rowPitch + static_cast<size_t>(x) * 4 };
						bool different{ false };
						for (size_t c{ 0 }; c < 3; ++c)
						{
							const int32_t delta{ static_cast<int32_t>(pixels[offset + c]) - static_cast<int32_t>(other.pixels[offset + c]) };
							different = different || delta > threshold || delta < -threshold;
						}
						if (different)
						{
							++count;
						}
					}
				}
				return count;
			}

			template<class Predicate>
			[[nodiscard]] uint32_t Count(Predicate&& predicate) const
			{
				uint32_t count{ 0 };
				for (uint32_t y{ 0 }; y < kSize; ++y)
				{
					for (uint32_t x{ 0 }; x < kSize; ++x)
					{
						const uint8_t* const p{ pixels.data() + static_cast<size_t>(y) * rowPitch + static_cast<size_t>(x) * 4 };
						if (predicate(/*r=*/p[2], /*g=*/p[1], /*b=*/p[0]))
						{
							++count;
						}
					}
				}
				return count;
			}
		};

		/**
		* 入力からフレームパケットを組み立てて公開し、既定のカメラ(原点の手前 z = 3 から -Z を見る)の view 1 つを
		* 描画フレーム 1 回ぶん描いて退役させる(RenderSystem の括り → グラフの構築 → 実行)。
		* outImage を渡すと最終カラーを読み戻す(GPU の完了を待つ)。
		*/
		void RenderOneFrame(RenderSystem& system, FrameHandoff& handoff, const ViewportId viewport, const FrameInputs& inputs,
			Image* const outImage = nullptr)
		{
			rhi::Device& gpu{ system.GetDevice() };
			system.BeginRenderFrame();
			{
				FramePacketSet& packets{ handoff.BeginBuild(system.RenderFrameIndex(), 0.0, 0.0f) };
				{
					FramePacketWriter<ViewFramePacket> view{ packets.Create<ViewFramePacket>(viewport) };
					view->viewport = viewport;
					view->outputWidth = kSize;
					view->outputHeight = kSize;
					view->hasCamera = true;
					view->scene = inputs.scene;
					view->sceneEpoch = inputs.sceneEpoch;
					view->frameCount = system.RenderFrameIndex(); // 読み戻しのリングは描画フレーム番号で回る
					view->timeSeconds = static_cast<double>(system.RenderFrameIndex()) / 60.0;
					view->historyEpoch = inputs.historyEpoch;
				}
				if (inputs.pick)
				{
					FramePacketWriter<PickRequestFramePacket> pick{ packets.Create<PickRequestFramePacket>(viewport) };
					pick->x = inputs.pickX;
					pick->y = inputs.pickY;
				}
				if (!inputs.debugLines.empty())
				{
					packets.Create<DebugLinesFramePacket>(inputs.scene)->lines = inputs.debugLines;
				}
				if (inputs.gizmo != nullptr)
				{
					packets.Create<GizmoFramePacket>()->state = *inputs.gizmo;
				}
			}
			handoff.Publish();
			const FramePacketSet& packets{ *handoff.Published() };
			const ViewFramePacket* const view{ packets.Find<ViewFramePacket>(viewport) };
			ASSERT_NE(view, nullptr);

			system.GetUploads().Flush();
			const uint32_t rowPitch{ (kSize * 4 + 255) & ~255u };
			rhi::BufferHandle readback{};
			if (outImage != nullptr)
			{
				readback = gpu.CreateBuffer({ .sizeInBytes = rowPitch * kSize, .usage = rhi::BufferUsage::CopyDst,
					.memory = rhi::MemoryAccess::Readback, .debugName = u8"FramePacketTestReadback" });
			}
			{
				RenderGraph graph{ gpu, system.GetTransientResourcePool() };
				const RGTextureHandle color{ RenderViewport(graph, system, packets, *view) };
				EXPECT_TRUE(color.IsValid());
				if (outImage != nullptr)
				{
					const RGBufferHandle readbackHandle{ graph.ImportBuffer(u8"FramePacketTestReadback", readback,
						rhi::BufferDesc{ .sizeInBytes = rowPitch * kSize, .usage = rhi::BufferUsage::CopyDst, .memory = rhi::MemoryAccess::Readback },
						rhi::PipelineAccess::CopyDst, rhi::PipelineAccess::CopyDst) };
					struct CopyData
					{
						RGTextureSRV color{};
					};
					graph.AddComputePass<CopyData>(u8"FramePacketTestReadbackCopy",
						[&](ComputePassBuilder& builder, CopyData& data)
						{
							data.color = builder.Read(graph.CreateSRV(color), rhi::PipelineAccess::CopySrc);
							(void)builder.Write(readbackHandle, rhi::PipelineAccess::CopyDst);
						},
						[readback, color](const RenderGraphRegistry& registry, const CopyData&, rhi::CommandContext& ctx)
						{
							ctx.CopyTextureToBuffer(readback, 0, registry.GetTexture(color), 0, 0);
						});
				}
				graph.Compile();
				gpu.WaitCpu(graph.Execute());
			}
			system.EndRenderFrame();
			handoff.Retire(); // 描画フレームは閉じた = 入力の寿命の終わり
			if (outImage != nullptr)
			{
				gpu.WaitIdle();
				const uint8_t* const mapped{ static_cast<const uint8_t*>(gpu.GetMappedAddress(readback)) };
				outImage->rowPitch = rowPitch;
				outImage->pixels.assign(mapped, mapped + static_cast<size_t>(rowPitch) * kSize);
				gpu.DestroyBuffer(readback);
			}
		}
	}

	TEST(FramePacket, PacketsAreCreatedByTypeSealedOnRegisterAndDestroyedOnRetire)
	{
		FrameHandoff handoff{};
		EXPECT_EQ(handoff.Published(), nullptr) << "組み立て前は公開済みの物が無い";
		EXPECT_EQ(handoff.LastCompletedPacketId(), 0u);

		// ViewportId はレジストリが採番する。ここでは実物と同じ手順で 2 つ作る。
		ViewportContextRegistry registry{};
		const ViewportId first{ registry.emplace() };
		const ViewportId second{ registry.emplace() };
		uint32_t destroyed{ 0 };

		FramePacketSet& building{ handoff.BeginBuild(/*simFrame=*/10, /*timeSeconds=*/1.5, /*deltaSeconds=*/0.25f) };
		EXPECT_EQ(building.packetId, 1u);

		// 作る → 書く → 登録。登録するまでは引けない。登録した後はハンドルから触れない。
		{
			FramePacketWriter<CountingFramePacket> counting{ building.Create<CountingFramePacket>() };
			counting->destroyed = &destroyed;
			counting->value = 777;
			EXPECT_EQ(building.Find<CountingFramePacket>(), nullptr) << "登録前は引けない";
			counting.Register();
			EXPECT_FALSE(static_cast<bool>(counting)) << "登録した後はハンドルが空になる";
		}
		ASSERT_NE(building.Find<CountingFramePacket>(), nullptr);
		EXPECT_EQ(building.Find<CountingFramePacket>()->value, 777);

		// スコープを抜けると登録される。view ごとの型は viewport で引く(無い viewport は null = 描かない)。
		{
			FramePacketWriter<ViewFramePacket> view{ building.Create<ViewFramePacket>(first) };
			view->viewport = first;
			view->outputWidth = 320;
		}
		{
			FramePacketWriter<ViewFramePacket> view{ building.Create<ViewFramePacket>(second) };
			view->viewport = second;
			view->outputWidth = 640;
		}
		// Cancel した物は登録されない。
		{
			FramePacketWriter<PickRequestFramePacket> pick{ building.Create<PickRequestFramePacket>(first) };
			pick->x = 1;
			pick.Cancel();
		}
		EXPECT_EQ(building.Find<PickRequestFramePacket>(first), nullptr);
		EXPECT_EQ(building.PacketCount(), 3u);

		// ウィンドウごとの型はウィンドウのキー(アドレス)で引く。別のウィンドウには無い。
		const int32_t windowA{ 0 };
		const int32_t windowB{ 0 };
		building.Create<WindowNoteFramePacket>(FrameWindowKey::Of(&windowA))->note = 11;
		ASSERT_NE(building.Find<WindowNoteFramePacket>(FrameWindowKey::Of(&windowA)), nullptr);
		EXPECT_EQ(building.Find<WindowNoteFramePacket>(FrameWindowKey::Of(&windowA))->note, 11);
		EXPECT_EQ(building.Find<WindowNoteFramePacket>(FrameWindowKey::Of(&windowB)), nullptr);
		EXPECT_EQ(building.PacketCount(), 4u);
		EXPECT_EQ(handoff.Published(), nullptr) << "組み立て中は公開されていない";

		// 公開: 読むだけ。
		handoff.Publish();
		const FramePacketSet* const published{ handoff.Published() };
		ASSERT_NE(published, nullptr);
		EXPECT_EQ(published->packetId, 1u);
		EXPECT_EQ(published->simFrame, 10u);
		EXPECT_EQ(published->timeSeconds, 1.5);
		EXPECT_EQ(published->deltaSeconds, 0.25f);
		ASSERT_NE(published->Find<ViewFramePacket>(second), nullptr);
		EXPECT_EQ(published->Find<ViewFramePacket>(second)->outputWidth, 640u);
		EXPECT_EQ(published->Find<ViewFramePacket>(first)->outputWidth, 320u);
		EXPECT_EQ(published->Find<ViewFramePacket>(ViewportId::invalid()), nullptr);
		EXPECT_EQ(published->Find<GizmoFramePacket>(), nullptr) << "置いていない型は無い";
		// All は登録順。
		uint32_t index{ 0 };
		for (const ViewFramePacket& view : published->All<ViewFramePacket>())
		{
			EXPECT_EQ(view.outputWidth, index == 0 ? 320u : 640u);
			++index;
		}
		EXPECT_EQ(index, 2u);
		EXPECT_TRUE(published->All<CaptureRequestFramePacket>().empty());
		EXPECT_EQ(handoff.LastCompletedPacketId(), 0u) << "退役するまで完了ではない";
		EXPECT_EQ(destroyed, 0u) << "退役するまで生きている";

		// 退役: デストラクタが呼ばれ、完了の連番が進み、公開済みの物は無くなる。
		handoff.Retire();
		EXPECT_EQ(destroyed, 1u);
		EXPECT_EQ(handoff.Published(), nullptr);
		EXPECT_EQ(handoff.LastCompletedPacketId(), 1u);

		// 次のフレーム: 連番が進み、空から始まる(前のフレームの物は引き継がない)。
		FramePacketSet& next{ handoff.BeginBuild(11, 1.75, 0.25f) };
		EXPECT_EQ(next.packetId, 2u);
		EXPECT_EQ(next.PacketCount(), 0u);
		EXPECT_EQ(next.Find<CountingFramePacket>(), nullptr);
		EXPECT_TRUE(next.All<ViewFramePacket>().empty());
		handoff.Publish();
		handoff.Retire();
		EXPECT_EQ(handoff.LastCompletedPacketId(), 2u);
		EXPECT_EQ(destroyed, 1u);
	}

	TEST(FramePacket, RenderViewportDrawsFromFramePacketsAndKeepsHistoryInViewState)
	{
		std::unique_ptr<rhi::Device> device{ CreateTestDevice() };
		if (!device)
		{
			GTEST_SKIP() << "RHI デバイスを生成できません。";
		}
		RenderSystem system{ std::move(device) };
		RenderScene scene{ system };
		ViewportContextRegistry registry{};
		const ViewportId viewport{ registry.emplace() };
		const uint64_t viewId{ static_cast<uint64_t>(viewport) };
		FrameHandoff handoff{};

		// ---- 前フレームの視点行列は描画側の状態(ViewState)----
		EXPECT_FALSE(system.GetOrCreateViewState(viewId).viewMatrices.valid) << "描く前は無い";
		RenderOneFrame(system, handoff, viewport, InputsFor(&scene, /*historyEpoch=*/1));
		{
			const ViewState::ViewMatrixHistory& history{ system.GetOrCreateViewState(viewId).viewMatrices };
			EXPECT_TRUE(history.valid);
			EXPECT_EQ(history.epoch, 1u);
		}
		// 履歴の世代が変わった入力(カメラカット・リサイズ)で描くと、保存される世代も変わる(前の行列は使われない)。
		RenderOneFrame(system, handoff, viewport, InputsFor(&scene, /*historyEpoch=*/2));
		{
			const ViewState::ViewMatrixHistory& history{ system.GetOrCreateViewState(viewId).viewMatrices };
			EXPECT_TRUE(history.valid);
			EXPECT_EQ(history.epoch, 2u);
		}

		// ---- ピック: 要求は入力 → ViewState → その描画で PickingPass が消費する。結果は渡すまでゲーム側から見えない ----
		{
			FrameInputs inputs{ InputsFor(&scene, 2) };
			inputs.pick = true;
			inputs.pickX = 10;
			inputs.pickY = 20;
			RenderOneFrame(system, handoff, viewport, inputs);
			const ViewState::PickingState& picking{ system.GetOrCreateViewState(viewId).picking };
			EXPECT_FALSE(picking.hasRequest) << "要求は描画で消費される";
			EXPECT_TRUE(picking.readback.IsValid()) << "読み戻しのリングが作られている = PickingPass が積まれた";

			// GPU の完了を待つフレーム数(MaxFramesInFlight)だけ進めると、描画側が BeginRenderFrame で結果を回収する。
			for (uint32_t i{ 0 }; i < rhi::MaxFramesInFlight + 1; ++i)
			{
				PumpFrame(system);
			}
			uint32_t pickingId{ 123 };
			EXPECT_FALSE(system.TryTakePickResult(viewId, pickingId)) << "渡す前はゲーム側の棚に無い";
			system.DeliverPickResults();
			ASSERT_TRUE(system.TryTakePickResult(viewId, pickingId));
			EXPECT_EQ(pickingId, 0u) << "空シーン = 何もない場所";
			EXPECT_FALSE(system.TryTakePickResult(viewId, pickingId)) << "結果は 1 回だけ";
		}

		// ---- デバッグ線: view の入力の線分だけから描かれる(シーンのキューは空のまま)----
		const auto isMagenta = [](const uint8_t r, const uint8_t g, const uint8_t b) { return r > 200 && g < 60 && b > 200; };
		{
			Image without{};
			RenderOneFrame(system, handoff, viewport, InputsFor(&scene, 2), &without);
			EXPECT_EQ(without.Count(isMagenta), 0u);

			DebugLineSegment line{};
			line.a = Vector3f{ -1.0f, 0.0f, 0.0f };
			line.b = Vector3f{ 1.0f, 0.0f, 0.0f };
			line.color = LinearColor{ 1.0f, 0.0f, 1.0f, 1.0f };
			line.depthTest = false;
			FrameInputs inputs{ InputsFor(&scene, 2) };
			inputs.debugLines = Span<const DebugLineSegment>{ &line, 1 };
			Image with{};
			RenderOneFrame(system, handoff, viewport, inputs, &with);
			EXPECT_GT(with.Count(isMagenta), 8u) << "入力の線分が画面を横切って描かれる";
			EXPECT_EQ(scene.DebugLines().PublishedSegments().Num(), 0u) << "シーンのキューは使っていない";
		}

		// ---- ギズモ: view の入力の見た目だけから描かれる(グローバルの TransformGizmo は非表示のまま)----
		// ギズモ無しの 2 フレームの差(フレーム間の揺れ)より、ギズモ有りとの差が十分大きいことで確かめる。
		{
			Image withoutA{};
			Image withoutB{};
			RenderOneFrame(system, handoff, viewport, InputsFor(&scene, 2), &withoutA);
			RenderOneFrame(system, handoff, viewport, InputsFor(&scene, 2), &withoutB);

			GizmoDrawState gizmo{};
			gizmo.visible = true;
			gizmo.mode = GizmoMode::Translate;
			gizmo.position = Vector3f{ 0.0f, 0.0f, 0.0f };
			gizmo.worldSize = 1.0f;
			FrameInputs inputs{ InputsFor(&scene, 2) };
			inputs.gizmo = &gizmo;
			Image with{};
			RenderOneFrame(system, handoff, viewport, inputs, &with);

			const uint32_t noise{ withoutA.CountDifferent(withoutB, 40) };
			const uint32_t changed{ withoutB.CountDifferent(with, 40) };
			EXPECT_GT(changed, noise + 30u) << "入力のギズモが描かれる(揺れ " << noise << " 画素 / ギズモ有りとの差 " << changed << " 画素)";
			EXPECT_FALSE(TransformGizmo::Get().PublishedDrawState().visible) << "グローバルのギズモは使っていない";
		}

		// ---- 入力が指す scene が破棄済みなら空シーンとして描く ----
		RenderScene* deadScene{ nullptr };
		uint64_t deadEpoch{ 0 };
		{
			RenderScene shortLived{ system };
			deadScene = &shortLived;
			deadEpoch = shortLived.Epoch();
			EXPECT_TRUE(system.IsLiveScene(deadScene, deadEpoch));
			EXPECT_FALSE(system.IsLiveScene(deadScene, deadEpoch + 1)) << "世代が違えば別の scene";
			PumpFrame(system); // scene が生成時に積んだ転送(海のテクスチャ等)を、壊す前に流す
			system.GetDevice().WaitIdle();
		}
		EXPECT_FALSE(system.IsLiveScene(deadScene, deadEpoch));
		{
			FrameInputs inputs{ InputsFor(nullptr, 2) };
			inputs.scene = deadScene; // 比べるだけで、触られない
			inputs.sceneEpoch = deadEpoch;
			RenderOneFrame(system, handoff, viewport, inputs);
			EXPECT_TRUE(system.GetOrCreateViewState(viewId).viewMatrices.valid);
		}

		system.GetDevice().WaitIdle();
	}
}
