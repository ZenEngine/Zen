#include <ZnRenderer/GpuLight.h>
#include <ZnRenderer/PointLightFeature.h>
#include <gtest/gtest.h>
#include "TestGiScenes.h"

#include <algorithm>
#include <cinttypes>
#include <cstdint>
#include <cstdio>
#include <memory>
#include <optional>
#include <vector>

// GI プローブの動的更新(r.GI.Dynamic。Docs/Design/DynamicGlobalIlluminationPlan.md M2・D8)。
// 再ベイク操作なしにライトの変化へ追従すること、消灯後に光が残らないことを、1 フレームずつ撮った列で確かめる。
// シーン = 仕切り部屋(TestGiScenes.h)。受光面(仕切りの右面)は直接光が幾何的に 0 = 明るさはすべて GI の反射光。
//
// 追従の速さを決めるものは 2 つあり、分けて測る(D8):
//   - 履歴の時定数: 指数移動平均の係数 α(r.GI.Dynamic.Hysteresis)。
//   - 帰還ループの時定数: 反射光が前フレームのプローブを通って戻る(1 更新 = 1 回反射)。反射率 ρ の閉じた部屋では 1 更新ごとに ρ 倍。
//   合わせると 1 更新あたりの減衰は 1 − α(1 − ρ)。α = 0.1・ρ = 0.8 なら 0.98(1% まで約 230 更新)。
namespace zen::test
{
	namespace
	{
		[[nodiscard]] GpuPointLight MakePartitionRoomPointLight(const float intensity)
		{
			GpuPointLight point{};
			point.intensity = intensity;
			point.position[0] = kPartitionRoomLight[0];
			point.position[1] = kPartitionRoomLight[1];
			point.position[2] = kPartitionRoomLight[2];
			point.radius = 20.0f;
			return point;
		}

		/** frames フレームを 1 枚ずつ撮り、受光面の線形平均の列を返す。 */
		[[nodiscard]] std::vector<double> CaptureSeries(RenderSystem& system, RenderScene& scene, RenderGraphResourcePool& pool,
			const PipelineCaptureDesc& view, const uint32_t frames, uint64_t& frameCounter)
		{
			std::vector<double> series{};
			series.reserve(frames);
			for (uint32_t i = 0; i < frames; ++i)
			{
				series.push_back(MeanLinearRgb(CapturePipelineFrames(system, scene, pool, view, 1, frameCounter)).Rgb());
			}
			return series;
		}

		/** 列の中で、値が初めて threshold を(below = 下回る / 上回る)フレームの番号。無ければ列の長さ。 */
		[[nodiscard]] size_t FirstFrame(const std::vector<double>& series, const double threshold, const bool below)
		{
			for (size_t i = 0; i < series.size(); ++i)
			{
				if (below ? series[i] < threshold : series[i] > threshold)
				{
					return i;
				}
			}
			return series.size();
		}

		struct OnOffResult final
		{
			std::vector<double> dark{}; // ライトを置く前
			std::vector<double> on{};   // 点灯後
			std::vector<double> off{};  // 消灯後
			bool dynamicStarted{ false };
			bool staticBakeRunning{ false };
			uint64_t updateFrames{ 0 };
			uint32_t cycleFrames{ 0 };
			[[nodiscard]] double SteadyOn() const { return on.empty() ? 0.0 : on.back(); }
		};

		/**
		* 仕切り部屋で「ライト無し → 点灯 → 消灯」を撮る(gi.bakevolume は打たない)。hysteresis = r.GI.Dynamic.Hysteresis。
		* 全プローブ(この部屋は 1280 個)を毎フレーム更新する = 1 フレーム = 1 世代。nullopt = デバイスを作れない(RT 対応は呼び手が先に確かめる)。
		*/
		[[nodiscard]] std::optional<OnOffResult> RunLightOnOff(const char8_t* hysteresis, const uint32_t onFrames, const uint32_t offFrames)
		{
			std::unique_ptr<rhi::Device> device{ rhi::CreateDevice(
				rhi::DeviceDesc{ .validationLevel = rhi::ValidationLevel::Disabled, .rootSignature = zen::MakeGlobalRootSignatureDesc() }) };
			if (!device || !device->SupportsRayTracing())
			{
				return std::nullopt;
			}
			RenderSystem system{ std::move(device) };
			RenderScene scene{ system };
			RenderGraphResourcePool pool{ system.GetDevice() };

			ScopedCVars cvars{};
			SetGiTestCVars(cvars);
			(void)cvars.Set(u8"r.SkyLight", u8"0");
			(void)cvars.Set(u8"r.GI.Dynamic", u8"1");
			(void)cvars.Set(u8"r.GI.Dynamic.ProbesPerFrame", u8"4096");
			(void)cvars.Set(u8"r.GI.Dynamic.Hysteresis", hysteresis);

			GiBoxScene boxes{ system, scene };
			AddPartitionRoom(boxes, 0.8f, true);

			const PostProcessSnapshot postProcess{ MakeManualExposure(19.0f) }; // 定常の明るさがトーンマップの肩に掛からない露出
			const PipelineCaptureDesc view{ MakePartitionReceiverView(postProcess) };
			uint64_t frameCounter{ 0 };
			const GiProbeVolume& probes{ scene.GetGiProbeVolume() };

			OnOffResult result{};
			result.dark = CaptureSeries(system, scene, pool, view, 12, frameCounter);
			result.dynamicStarted = probes.IsDynamic();
			result.staticBakeRunning = probes.HasPendingVolumeWork();

			const PointLightHandle light{ scene.GetPointLightFeature().AcquireLight(MakePartitionRoomPointLight(40.0f), true) };
			result.on = CaptureSeries(system, scene, pool, view, onFrames, frameCounter);
			scene.GetPointLightFeature().ReleaseLight(light);
			result.off = CaptureSeries(system, scene, pool, view, offFrames, frameCounter);
			result.updateFrames = probes.DynamicUpdateFrames();
			result.cycleFrames = probes.DynamicCycleFrames();

			boxes.Release();
			return result;
		}

		void PrintOnOff(const char* label, const OnOffResult& result)
		{
			const double steady{ result.SteadyOn() };
			std::printf("[dgi dynamic] %s: 定常 %.5f(50%% まで %zu / 90%% まで %zu フレーム)/ 消灯: 10%% まで %zu / 1%% まで %zu フレーム・最終 %.5f"
				" / 更新 %" PRIu64 " 回・一巡 %u フレーム\n",
				label, steady, FirstFrame(result.on, steady * 0.5, false), FirstFrame(result.on, steady * 0.9, false),
				FirstFrame(result.off, steady * 0.1, true), FirstFrame(result.off, steady * 0.01, true),
				result.off.empty() ? 0.0 : result.off.back(),
				result.updateFrames, result.cycleFrames);
		}
	}

	// 点灯前 → 点灯 → 消灯。gi.bakevolume を一度も打たずに、点灯で明るくなって落ち着き、消灯で黒へ戻る(残光なし)。
	// 履歴の係数は 0.3(1 更新あたりの減衰 0.94 = 1% まで約 75 更新)。既定値の時定数は下の計測用テストが出す。
	TEST(DynamicGiUpdate, FollowsLightOnAndOffWithoutRebake)
	{
		if (!IsRayTracingDeviceAvailable())
		{
			GTEST_SKIP() << "レイトレース非対応デバイスのためスキップします(GI プローブの更新に DXR が要る)。";
		}
		const std::optional<OnOffResult> result{ RunLightOnOff(u8"0.3", 120, 150) };
		ASSERT_TRUE(result) << "撮影できない";
		PrintOnOff("履歴の係数 0.3", *result);
		ASSERT_TRUE(result->dynamicStarted) << "r.GI.Dynamic = 1 なのに動的更新が始まらない";
		EXPECT_FALSE(result->staticBakeRunning) << "動的更新なのに静的ベイクが進行している";
		for (const double value : result->dark)
		{
			EXPECT_LT(value, 0.0005) << "ライトが無いのに受光面が光っている(未初期化のプローブを読んでいる?)";
		}
		const double steady{ result->SteadyOn() };
		EXPECT_GT(steady, 0.02) << "点灯しても受光面が明るくならない(動的更新がライトの変化へ追従していない)";
		// 定常に達している(最後の 20 フレームの振れが小さい)。少ないレイ数のノイズで揺れ続けていれば落ちる。
		const auto [tailMin, tailMax] = std::minmax_element(result->on.end() - 20, result->on.end());
		EXPECT_LT(*tailMax - *tailMin, steady * 0.15) << "点灯後 120 フレームたっても明るさが落ち着かない";
		// 消灯後に光が残らない(履歴の長さだけで安定させて、残光を許していないか)。
		EXPECT_LT(result->off.back(), steady * 0.01) << "消灯して 150 フレームたっても反射光が残っている";
	}

	// 帰還ループだけの時定数(履歴の係数 1 = 毎回の結果をそのまま採用)。1 更新 = 1 回反射なので、消灯後は反射率(0.8)ずつ減る
	// = 1% まで約 21 更新。これより大幅に遅ければ、履歴以外のどこかに光が溜まっている。
	TEST(DynamicGiUpdate, FeedbackAloneDecaysAtSurfaceReflectance)
	{
		if (!IsRayTracingDeviceAvailable())
		{
			GTEST_SKIP() << "レイトレース非対応デバイスのためスキップします(GI プローブの更新に DXR が要る)。";
		}
		const std::optional<OnOffResult> result{ RunLightOnOff(u8"1", 60, 60) };
		ASSERT_TRUE(result) << "撮影できない";
		PrintOnOff("履歴の係数 1(帰還だけ)", *result);
		const double steady{ result->SteadyOn() };
		ASSERT_GT(steady, 0.02) << "点灯しても受光面が明るくならない";
		EXPECT_LT(FirstFrame(result->off, steady * 0.01, true), 40u) << "履歴なしでも消灯後の光がなかなか消えない(帰還ループに光が溜まっている)";
		EXPECT_LT(result->off.back(), steady * 0.001);
	}

	// 計測用(合否なし): 既定の履歴の係数(0.1)での追従のフレーム数。
	//   Zen-RendererTests.exe --gtest_also_run_disabled_tests --gtest_filter=DynamicGiUpdate.DISABLED_*
	TEST(DynamicGiUpdate, DISABLED_MeasureDefaultHysteresisResponse)
	{
		const std::optional<OnOffResult> result{ RunLightOnOff(u8"0.1", 300, 400) };
		if (!result)
		{
			GTEST_SKIP() << "レイトレース非対応デバイスのためスキップします。";
		}
		PrintOnOff("履歴の係数 0.1(既定)", *result);
	}

	// 静的ベイクと動的更新の切り替え(D1): 動的中の gi.bakevolume は静的へ切り替わり、r.GI.Dynamic が 1 のままでも静的のまま。
	// r.GI.Dynamic を入れ直す(0 → 1)と動的へ戻る。gi.clearprobe でも動的が始まり直す。
	TEST(DynamicGiUpdate, SwitchesBetweenStaticBakeAndDynamic)
	{
		std::unique_ptr<rhi::Device> device{ rhi::CreateDevice(
			rhi::DeviceDesc{ .validationLevel = rhi::ValidationLevel::Disabled, .rootSignature = zen::MakeGlobalRootSignatureDesc() }) };
		if (!device)
		{
			GTEST_SKIP() << "RHI デバイスを生成できません。";
		}
		if (!device->SupportsRayTracing())
		{
			GTEST_SKIP() << "レイトレース非対応デバイスのためスキップします(GI プローブの更新に DXR が要る)。";
		}
		{
			RenderSystem system{ std::move(device) };
			RenderScene scene{ system };
			RenderGraphResourcePool pool{ system.GetDevice() };

			ScopedCVars cvars{};
			SetGiTestCVars(cvars);
			ASSERT_TRUE(cvars.Set(u8"r.SkyLight", u8"0"));
			ASSERT_TRUE(cvars.Set(u8"r.GI.Dynamic", u8"1"));

			GiBoxScene boxes{ system, scene };
			AddPartitionRoom(boxes, 0.8f, true);
			const PostProcessSnapshot postProcess{ MakeManualExposure(19.0f) };
			const PipelineCaptureDesc view{ MakePartitionReceiverView(postProcess) };
			uint64_t frameCounter{ 0 };
			const GiProbeVolume& probes{ scene.GetGiProbeVolume() };

			(void)CapturePipelineFrames(system, scene, pool, view, 6, frameCounter);
			ASSERT_TRUE(probes.IsDynamic()) << "r.GI.Dynamic = 1 なのに動的更新が始まらない";
			const uint64_t updatesBeforeBake{ probes.DynamicUpdateFrames() };
			EXPECT_GT(updatesBeforeBake, 0u);

			// 動的中の gi.bakevolume = 静的へ。全スイープ終わっても(CVar が 1 のままでも)動的へ勝手に戻らない。
			const uint32_t bakeFrames{ BakeStaticGiVolume(system, scene, pool, view, frameCounter, u8"gi.bakevolume 1") };
			ASSERT_NE(bakeFrames, 0u) << "動的中の gi.bakevolume が始まらない / 終わらない";
			(void)CapturePipelineFrames(system, scene, pool, view, 4, frameCounter);
			EXPECT_FALSE(probes.IsDynamic()) << "静的ベイクの後、CVar を触っていないのに動的へ戻った";
			EXPECT_TRUE(probes.VolumeSampleReady());
			EXPECT_EQ(probes.DynamicUpdateFrames(), updatesBeforeBake) << "静的の間に動的更新が走った";

			// CVar の入れ直し(0 → 1)= 動的へ戻る。
			ASSERT_TRUE(cvars.Set(u8"r.GI.Dynamic", u8"0"));
			(void)CapturePipelineFrames(system, scene, pool, view, 2, frameCounter);
			EXPECT_FALSE(probes.IsDynamic());
			ASSERT_TRUE(cvars.Set(u8"r.GI.Dynamic", u8"1"));
			(void)CapturePipelineFrames(system, scene, pool, view, 6, frameCounter);
			EXPECT_TRUE(probes.IsDynamic()) << "r.GI.Dynamic を入れ直しても動的更新へ戻らない";
			EXPECT_GT(probes.DynamicUpdateFrames(), updatesBeforeBake);

			// gi.clearprobe = 破棄して動的が始まり直す(配置を採用し直す = 配置世代が進む。クリアが効かずに更新が続くだけなら進まない)。
			const uint64_t generationBeforeClear{ probes.LayoutGeneration() };
			(void)ConsoleRegistry::Get().Execute(u8"gi.clearprobe");
			(void)CapturePipelineFrames(system, scene, pool, view, 6, frameCounter);
			EXPECT_TRUE(probes.IsDynamic()) << "gi.clearprobe の後に動的更新が始まり直さない";
			EXPECT_EQ(probes.LayoutGeneration(), generationBeforeClear + 1) << "gi.clearprobe の後、配置を作り直していない(履歴が残っている)";
			ASSERT_TRUE(cvars.Set(u8"r.GI.Dynamic", u8"0"));
			(void)CapturePipelineFrames(system, scene, pool, view, 2, frameCounter);
			EXPECT_FALSE(probes.IsDynamic());
			EXPECT_FALSE(probes.VolumeSampleReady()) << "r.GI.Dynamic を 0 に戻しても動的の結果が消費側へ出たまま";

			boxes.Release();

			// シーンの初回描画の前に打った gi.bakevolume(r.GI.Dynamic = 1 のまま)は、静的ベイクとして最後まで進む
			// (最初のフレームは「CVar の立ち上がり」に見えるが、同じフレームに受けた明示のベイク要求を取り消さない)。
			ASSERT_TRUE(cvars.Set(u8"r.GI.Dynamic", u8"1"));
			{
				RenderScene bakeFirstScene{ system };
				GiBoxScene bakeFirstBoxes{ system, bakeFirstScene };
				AddPartitionRoom(bakeFirstBoxes, 0.8f, true);
				PipelineCaptureDesc bakeFirstView{ view };
				bakeFirstView.viewId = 2;
				const GiProbeVolume& bakeFirstProbes{ bakeFirstScene.GetGiProbeVolume() };
				const uint32_t firstBakeFrames{ BakeStaticGiVolume(system, bakeFirstScene, pool, bakeFirstView, frameCounter, u8"gi.bakevolume 1") };
				EXPECT_NE(firstBakeFrames, 0u) << "初回描画の前に打った gi.bakevolume が取り消された / 終わらない";
				EXPECT_FALSE(bakeFirstProbes.IsDynamic()) << "初回描画の前に打った gi.bakevolume が動的更新に置き換わった";
				EXPECT_TRUE(bakeFirstProbes.VolumeSampleReady());
				EXPECT_EQ(bakeFirstProbes.DynamicUpdateFrames(), 0u);
				bakeFirstBoxes.Release();
			}
		}
	}
}
