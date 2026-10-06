#include <ZnRenderer/GpuLight.h>
#include <ZnRenderer/PointLightFeature.h>
#include <ZnRenderer/PostProcess/ExposureParams.h>
#include <ZnRenderer/PostProcess/LocalExposureParams.h>
#include <ZnRenderer/ViewportHistory.h>
#include <gtest/gtest.h>
#include "TestGiScenes.h"

#include <cstdint>
#include <cstdio>
#include <cstring>
#include <memory>

// ローカル露出のパイプライン全体での確認(標準構成の LocalExposure ノード → Tonemap)。数値は LocalExposureGridTest が見る。
// ここで見るのは結線と適用条件: 強度 0 / 中立では既存の画像とバイト一致、有効にすると変わる(暗い画は持ち上がり、明るい画は抑えられる)、
// 自動露出の状態(測光)が局所補正の有無で変わらない。設計: Docs/Design/LocalExposureImplementationPlan.md D4 / D5。
// 注: このハーネスには解決役が無い(TestPipelineCapture.h)ので、r.LocalExposure ではなく view のスナップショットへ直接値を入れる。
namespace zen::test
{
	namespace
	{
		constexpr uint32_t kFrames{ 4 };

		/** 仕切り部屋の左側(点光源のある側)を、-X の壁の前から +X(仕切りの左面)へ向かって見る。床・天井・仕切りに明暗が付く。 */
		[[nodiscard]] PipelineCaptureDesc MakeLitRoomView(const PostProcessSnapshot& postProcess, const uint32_t viewId)
		{
			return MakeGiView(Vector3f{ -2.7f, 1.5f, 0.0f }, Quaternion::FromRotationY(-Math::Pi * 0.5f), Math::Pi * 70.0f / 180.0f,
				postProcess, viewId);
		}

		[[nodiscard]] PostProcessSnapshot MakePostProcess(const float manualEv100, const LocalExposureParams& localExposure)
		{
			PostProcessSnapshot postProcess{ MakeManualExposure(manualEv100) };
			(void)postProcess.Edit<LocalExposureParams>([&localExposure](LocalExposureParams& params) { params = localExposure; });
			return postProcess;
		}

		struct RoomFixture final
		{
			explicit RoomFixture(std::unique_ptr<rhi::Device> device)
				: system{ std::move(device) }
				, pool{ system.GetDevice() }
				, scene{ system }
				, boxes{ system, scene }
			{
				SetGiTestCVars(cvars); // AA・Bloom・SSR・SSAO などを止める(同じ入力なら同じ画像)。トーンマップは GT
				(void)cvars.Set(u8"r.SkyLight", u8"0");
				AddPartitionRoom(boxes, 0.6f, true);
				GpuPointLight point{};
				point.intensity = 200.0f;
				point.position[0] = kPartitionRoomLight[0];
				point.position[1] = kPartitionRoomLight[1];
				point.position[2] = kPartitionRoomLight[2];
				point.radius = 20.0f;
				light = scene.GetPointLightFeature().AcquireLight(point, true);
			}

			~RoomFixture()
			{
				scene.GetPointLightFeature().ReleaseLight(light);
				boxes.Release();
			}

			[[nodiscard]] PipelineCapture Capture(const PostProcessSnapshot& postProcess, const uint32_t viewId)
			{
				uint64_t frameCounter{ 0 };
				return CapturePipelineFrames(system, scene, pool, MakeLitRoomView(postProcess, viewId), kFrames, frameCounter);
			}

			RenderSystem system;
			RenderGraphResourcePool pool;
			ScopedCVars cvars{};
			RenderScene scene;
			GiBoxScene boxes;
			PointLightHandle light{};
		};

		[[nodiscard]] LocalExposureParams Enabled()
		{
			LocalExposureParams params{};
			params.strength = 1.0f;
			return params;
		}
	}

	TEST(LocalExposurePipeline, DisabledAndNeutralAreBitIdenticalAndEnabledMovesTowardThePivot)
	{
		std::unique_ptr<rhi::Device> device{ rhi::CreateDevice(
			rhi::DeviceDesc{ .validationLevel = rhi::ValidationLevel::Disabled, .rootSignature = zen::MakeGlobalRootSignatureDesc() }) };
		if (!device)
		{
			GTEST_SKIP() << "RHI デバイスを生成できません。";
		}
		RoomFixture room{ std::move(device) };

		// 露出を 2 通り: 暗く写る(EV が高い)/ 明るく写る(EV が低い)。view ごとに履歴を分ける(viewId を変える)。
		struct Case final
		{
			const char* name;
			float manualEv100;
			bool expectBrighter;
		};
		// この部屋(点光源 200・反射率 0.6)の測光値は物理 EV100 ≈ 18(AutoExposureStateIsUnaffected の出力 + 16)。その上下へ振る。
		const Case cases[]{ { "under-exposed", 23.0f, true }, { "over-exposed", 18.5f, false } };
		uint32_t viewId{ 1 };
		for (const Case& exposureCase : cases)
		{
			const PipelineCapture baseline{ room.Capture(MakePostProcess(exposureCase.manualEv100, LocalExposureParams{}), viewId++) };

			// 強度 0 以外は既定と違う値でも、強度 0 なら積まない = バイト一致。
			LocalExposureParams zeroStrength{};
			zeroStrength.shadowContrast = 0.1f;
			zeroStrength.maxBrightenEV = 6.0f;
			const PipelineCapture disabled{ room.Capture(MakePostProcess(exposureCase.manualEv100, zeroStrength), viewId++) };
			EXPECT_EQ(disabled.bgra, baseline.bgra) << exposureCase.name << ": 強度 0 で画像が変わった";

			// 中立(両 contrast 1)も積まない = バイト一致。
			LocalExposureParams neutral{ Enabled() };
			neutral.shadowContrast = 1.0f;
			neutral.highlightContrast = 1.0f;
			const PipelineCapture neutralCapture{ room.Capture(MakePostProcess(exposureCase.manualEv100, neutral), viewId++) };
			EXPECT_EQ(neutralCapture.bgra, baseline.bgra) << exposureCase.name << ": 中立で画像が変わった";

			// 有効: ピボット(全体露出の中間)へ寄る = 暗く写っていれば明るく、明るく写っていれば暗くなる。
			const PipelineCapture enabled{ room.Capture(MakePostProcess(exposureCase.manualEv100, Enabled()), viewId++) };
			const double before{ MeanLinearRgb(baseline).Rgb() };
			const double after{ MeanLinearRgb(enabled).Rgb() };
			std::printf("[localexposure pipeline] %s: 線形平均 %.4f → %.4f\n", exposureCase.name, before, after);
			ASSERT_GT(before, 0.0005) << exposureCase.name << ": 基準の画像が黒い(シーンが描けていない)";
			ASSERT_LT(before, 0.98) << exposureCase.name << ": 基準の画像が飽和している";
			EXPECT_NE(enabled.bgra, baseline.bgra) << exposureCase.name;
			if (exposureCase.expectBrighter)
			{
				EXPECT_GT(after, before * 1.2) << exposureCase.name;
			}
			else
			{
				EXPECT_LT(after, before * 0.9) << exposureCase.name;
			}
		}
	}

	// 適用条件: 成果(= グリッドのパス)は有効なときだけ書かれる。強度 0・診断球の表示中・構成で外した view では書かれない
	// (画像のバイト一致だけでは「積んだが効果が 0」と区別できないので、成果の有無を直接見る)。
	TEST(LocalExposurePipeline, ProductIsWrittenOnlyWhenActive)
	{
		std::unique_ptr<rhi::Device> device{ rhi::CreateDevice(
			rhi::DeviceDesc{ .validationLevel = rhi::ValidationLevel::Disabled, .rootSignature = zen::MakeGlobalRootSignatureDesc() }) };
		if (!device)
		{
			GTEST_SKIP() << "RHI デバイスを生成できません。";
		}
		RoomFixture room{ std::move(device) };
		constexpr float kEv{ 20.0f };
		const auto hasProduct = [&room](const uint32_t viewId)
		{
			return room.system.GetOrCreateViewState(viewId).pipelineExecution.products.Has<LocalExposureProduct>();
		};

		(void)room.Capture(MakePostProcess(kEv, Enabled()), 1);
		EXPECT_TRUE(hasProduct(1)) << "有効なのに成果が無い";

		(void)room.Capture(MakePostProcess(kEv, LocalExposureParams{}), 2);
		EXPECT_FALSE(hasProduct(2)) << "強度 0 で成果が書かれた";

		LocalExposureParams neutral{ Enabled() };
		neutral.shadowContrast = 1.0f;
		neutral.highlightContrast = 1.0f;
		(void)room.Capture(MakePostProcess(kEv, neutral), 3);
		EXPECT_FALSE(hasProduct(3)) << "中立で成果が書かれた";

		// 構成で外した view(アセットプレビュー / サムネイルと同じ desc)。先に desc つきで作っておくと、撮影側の取得は同じ実体を使う。
		(void)room.system.GetOrCreateViewportPipeline(4, RenderPipelineDesc{ .enableLocalExposure = false });
		(void)room.Capture(MakePostProcess(kEv, Enabled()), 4);
		EXPECT_FALSE(hasProduct(4)) << "enableLocalExposure = false の view で成果が書かれた";

		// 診断球(r.GI.ShowProbes)を表示しているあいだは積まない。
		ASSERT_TRUE(room.cvars.Set(u8"r.GI.ShowProbes", u8"1"));
		(void)room.Capture(MakePostProcess(kEv, Enabled()), 5);
		EXPECT_FALSE(hasProduct(5)) << "診断球の表示中に成果が書かれた";
	}

	// 測光は局所補正前の色を読む: 自動露出の状態(適応後の EV・露出)が、ローカル露出の有無で一致する。
	// 静止したシーン・決定的な描画なので、毎フレームの目標 EV は同じ = 適応は 1 フレーム目のスナップ値のまま(経過時間に依らない)。
	TEST(LocalExposurePipeline, AutoExposureStateIsUnaffected)
	{
		std::unique_ptr<rhi::Device> device{ rhi::CreateDevice(
			rhi::DeviceDesc{ .validationLevel = rhi::ValidationLevel::Disabled, .rootSignature = zen::MakeGlobalRootSignatureDesc() }) };
		if (!device)
		{
			GTEST_SKIP() << "RHI デバイスを生成できません。";
		}
		RoomFixture room{ std::move(device) };

		struct ExposureState final
		{
			float exposure;
			float ev100;
			uint32_t magic;
		};
		const auto run = [&room](const LocalExposureParams& localExposure, const uint32_t viewId, PipelineCapture& capture)
		{
			PostProcessSnapshot postProcess{};
			postProcess.Reset();
			(void)postProcess.Edit<ExposureParams>([](ExposureParams& exposure) { exposure.mode = ExposureMode::Auto; });
			(void)postProcess.Edit<LocalExposureParams>([&localExposure](LocalExposureParams& params) { params = localExposure; });
			capture = room.Capture(postProcess, viewId);

			rhi::Device& gpu{ room.system.GetDevice() };
			const rhi::BufferHandle state{ room.system.GetOrCreateViewState(viewId).autoExposure.exposure };
			ExposureState result{};
			if (!state.IsValid())
			{
				ADD_FAILURE() << "自動露出の状態バッファが無い(Auto で描けていない)";
				return result;
			}
			const rhi::BufferHandle readback{ gpu.CreateBuffer({ .sizeInBytes = sizeof(ExposureState), .usage = rhi::BufferUsage::CopyDst,
				.memory = rhi::MemoryAccess::Readback, .debugName = u8"LocalExposurePipelineStateReadback" }) };
			rhi::CommandContext* context{ gpu.AcquireContext(rhi::CommandQueueType::Graphics) };
			context->CopyBuffer(readback, 0, state, 0, sizeof(ExposureState));
			rhi::CommandContext* contexts[]{ context };
			gpu.WaitCpu(gpu.GetQueue(rhi::CommandQueueType::Graphics).Submit(contexts));
			std::memcpy(&result, gpu.GetMappedAddress(readback), sizeof(result));
			gpu.DestroyBuffer(readback);
			return result;
		};

		PipelineCapture offCapture{};
		PipelineCapture onCapture{};
		const ExposureState off{ run(LocalExposureParams{}, 1, offCapture) };
		LocalExposureParams strong{ Enabled() };
		strong.shadowContrast = 0.0f;   // 画像は大きく変わる設定
		strong.highlightContrast = 0.0f;
		strong.maxBrightenEV = 6.0f;
		strong.maxDarkenEV = 6.0f;
		const ExposureState on{ run(strong, 2, onCapture) };

		std::printf("[localexposure pipeline] auto exposure: EV100 %.4f / %.4f、露出 %.6g / %.6g\n", off.ev100, on.ev100, off.exposure, on.exposure);
		EXPECT_NE(off.magic, 0u); // 状態が初期化されている(測光できた)
		EXPECT_EQ(off.magic, on.magic);
		EXPECT_EQ(off.ev100, on.ev100);
		EXPECT_EQ(off.exposure, on.exposure);
		EXPECT_NE(onCapture.bgra, offCapture.bgra) << "ローカル露出が効いていない(状態の一致が意味を持たない)";
	}
}
