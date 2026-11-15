// フレームパケット(Docs/Design/RenderThread_WorldPartition_FastGeo_Review.md §7-5 の段 1)を検証する:
//  - FrameHandoff の位相(組み立て → 公開 → 退役)と、パケットの連番・完了の問い合わせ・配列の確保
//  - RenderViewport が view の入力(FrameViewInput)だけで描くこと(実デバイス):
//     前フレームの視点行列は描画側の ViewState が持ち、入力の履歴の世代が変わると無効になる
//     ピックの要求は入力から ViewState へ渡り、その描画で PickingPass が消費する。結果は DeliverPickResults で初めてゲーム側へ渡る
//     デバッグ線とギズモの見た目は入力の値だけから描かれる(シーンのキュー / グローバルのギズモを描画が読まない)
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

		/** 既定のカメラ(原点の手前 z = 3 から -Z を見る)で scene を描く view の入力。frameCount は描画フレーム番号。 */
		[[nodiscard]] FrameViewInput MakeViewInput(const RenderSystem& system, const ViewportId viewport, RenderScene* const scene,
			const uint32_t historyEpoch)
		{
			FrameViewInput input{};
			input.viewport = viewport;
			input.outputWidth = kSize;
			input.outputHeight = kSize;
			input.hasCamera = true;
			input.scene = scene;
			input.sceneEpoch = scene != nullptr ? scene->Epoch() : 0;
			input.frameCount = system.RenderFrameIndex();
			input.timeSeconds = static_cast<double>(system.RenderFrameIndex()) / 60.0;
			input.historyEpoch = historyEpoch;
			return input;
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
		* view の入力 1 つを描画フレーム 1 回ぶん描く(RenderSystem の括り → グラフの構築 → 実行)。
		* outImage を渡すと最終カラーを読み戻す(GPU の完了を待つ)。
		*/
		void RenderOneFrame(RenderSystem& system, FrameViewInput input, Image* const outImage = nullptr)
		{
			rhi::Device& gpu{ system.GetDevice() };
			system.BeginRenderFrame();
			input.frameCount = system.RenderFrameIndex(); // 読み戻しのリングは描画フレーム番号で回る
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
				const RGTextureHandle color{ RenderViewport(graph, system, input) };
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

	TEST(FramePacket, HandoffGoesThroughBuildPublishRetire)
	{
		FrameHandoff handoff{};
		EXPECT_EQ(handoff.Published(), nullptr) << "組み立て前は公開済みのパケットが無い";
		EXPECT_EQ(handoff.LastCompletedPacketId(), 0u);

		// 組み立て: 配列はパケットのアロケータから取る。公開するまで読む側には見えない。
		FramePacket& building{ handoff.BeginBuild(/*simFrame=*/10, /*timeSeconds=*/1.5, /*deltaSeconds=*/0.25f) };
		EXPECT_EQ(building.packetId, 1u);
		const Span<FrameViewInput> views{ handoff.AllocateArray<FrameViewInput>(2) };
		ASSERT_EQ(views.size(), 2u);
		new (&views[0]) FrameViewInput{};
		new (&views[1]) FrameViewInput{};
		views[0].outputWidth = 320;
		views[1].outputWidth = 640;
		// ViewportId はレジストリが採番する。ここでは実物と同じ手順で 2 つ作る。
		ViewportContextRegistry registry{};
		const ViewportId first{ registry.emplace() };
		const ViewportId second{ registry.emplace() };
		views[0].viewport = first;
		views[1].viewport = second;
		building.views = Span<const FrameViewInput>{ views.data(), views.size() };
		EXPECT_GE(handoff.AllocatedBytes(), sizeof(FrameViewInput) * 2);
		EXPECT_EQ(handoff.Published(), nullptr) << "組み立て中は公開されていない";

		// 公開: 読むだけ。viewport で view の入力を引ける(無い viewport は null = 描かない)。
		handoff.Publish();
		const FramePacket* const published{ handoff.Published() };
		ASSERT_NE(published, nullptr);
		EXPECT_EQ(published->packetId, 1u);
		EXPECT_EQ(published->simFrame, 10u);
		EXPECT_EQ(published->timeSeconds, 1.5);
		EXPECT_EQ(published->deltaSeconds, 0.25f);
		ASSERT_NE(published->FindView(second), nullptr);
		EXPECT_EQ(published->FindView(second)->outputWidth, 640u);
		EXPECT_EQ(published->FindView(first)->outputWidth, 320u);
		EXPECT_EQ(published->FindView(ViewportId::invalid()), nullptr);
		EXPECT_TRUE(published->sceneUpdates.empty());
		EXPECT_EQ(handoff.LastCompletedPacketId(), 0u) << "退役するまで完了ではない";

		// 退役: 完了の連番が進み、公開済みのパケットは無くなる。
		handoff.Retire();
		EXPECT_EQ(handoff.Published(), nullptr);
		EXPECT_EQ(handoff.LastCompletedPacketId(), 1u);

		// 次のパケット: 連番が進み、中身は空から始まる(前のパケットの配列は引き継がない)。
		FramePacket& next{ handoff.BeginBuild(11, 1.75, 0.25f) };
		EXPECT_EQ(next.packetId, 2u);
		EXPECT_TRUE(next.views.empty());
		EXPECT_EQ(handoff.AllocatedBytes(), 0u);
		handoff.Publish();
		handoff.Retire();
		EXPECT_EQ(handoff.LastCompletedPacketId(), 2u);
	}

	TEST(FramePacket, RenderViewportDrawsFromTheViewInputAndKeepsHistoryInViewState)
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

		// ---- 前フレームの視点行列は描画側の状態(ViewState)----
		EXPECT_FALSE(system.GetOrCreateViewState(viewId).viewMatrices.valid) << "描く前は無い";
		RenderOneFrame(system, MakeViewInput(system, viewport, &scene, /*historyEpoch=*/1));
		{
			const ViewState::ViewMatrixHistory& history{ system.GetOrCreateViewState(viewId).viewMatrices };
			EXPECT_TRUE(history.valid);
			EXPECT_EQ(history.epoch, 1u);
		}
		// 履歴の世代が変わった入力(カメラカット・リサイズ)で描くと、保存される世代も変わる(前の行列は使われない)。
		RenderOneFrame(system, MakeViewInput(system, viewport, &scene, /*historyEpoch=*/2));
		{
			const ViewState::ViewMatrixHistory& history{ system.GetOrCreateViewState(viewId).viewMatrices };
			EXPECT_TRUE(history.valid);
			EXPECT_EQ(history.epoch, 2u);
		}

		// ---- ピック: 要求は入力 → ViewState → その描画で PickingPass が消費する。結果は渡すまでゲーム側から見えない ----
		{
			FrameViewInput input{ MakeViewInput(system, viewport, &scene, 2) };
			input.pickRequested = true;
			input.pickX = 10;
			input.pickY = 20;
			RenderOneFrame(system, input);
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
			RenderOneFrame(system, MakeViewInput(system, viewport, &scene, 2), &without);
			EXPECT_EQ(without.Count(isMagenta), 0u);

			DebugLineSegment line{};
			line.a = Vector3f{ -1.0f, 0.0f, 0.0f };
			line.b = Vector3f{ 1.0f, 0.0f, 0.0f };
			line.color = LinearColor{ 1.0f, 0.0f, 1.0f, 1.0f };
			line.depthTest = false;
			FrameViewInput input{ MakeViewInput(system, viewport, &scene, 2) };
			input.debugLines = Span<const DebugLineSegment>{ &line, 1 };
			Image with{};
			RenderOneFrame(system, input, &with);
			EXPECT_GT(with.Count(isMagenta), 8u) << "入力の線分が画面を横切って描かれる";
			EXPECT_EQ(scene.DebugLines().PublishedSegments().Num(), 0u) << "シーンのキューは使っていない";
		}

		// ---- ギズモ: view の入力の見た目だけから描かれる(グローバルの TransformGizmo は非表示のまま)----
		// ギズモ無しの 2 フレームの差(フレーム間の揺れ)より、ギズモ有りとの差が十分大きいことで確かめる。
		{
			Image withoutA{};
			Image withoutB{};
			RenderOneFrame(system, MakeViewInput(system, viewport, &scene, 2), &withoutA);
			RenderOneFrame(system, MakeViewInput(system, viewport, &scene, 2), &withoutB);

			GizmoDrawState gizmo{};
			gizmo.visible = true;
			gizmo.mode = GizmoMode::Translate;
			gizmo.position = Vector3f{ 0.0f, 0.0f, 0.0f };
			gizmo.worldSize = 1.0f;
			FrameViewInput input{ MakeViewInput(system, viewport, &scene, 2) };
			input.gizmo = &gizmo;
			Image with{};
			RenderOneFrame(system, input, &with);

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
			FrameViewInput input{ MakeViewInput(system, viewport, nullptr, 2) };
			input.scene = deadScene; // 比べるだけで、触られない
			input.sceneEpoch = deadEpoch;
			RenderOneFrame(system, input);
			EXPECT_TRUE(system.GetOrCreateViewState(viewId).viewMatrices.valid);
		}

		system.GetDevice().WaitIdle();
	}
}
