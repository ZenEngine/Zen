#include <ZnRenderer/GpuLight.h>
#include <ZnRenderer/PointLightFeature.h>
#include <ZnRenderer/SpotLightFeature.h>
#include <gtest/gtest.h>
#include "TestGiScenes.h"

#include <cstdint>
#include <cstdio>
#include <memory>
#include <optional>

// GI のヒット面の照明に点光源・スポットライトが入ること(Docs/Design/DynamicGlobalIlluminationPlan.md M1)。
// 閉じた部屋(太陽も空も無い)を仕切りで左右に分け、左にライトを置く。受光面 = 仕切りの右側の面: 法線がライトの反対を向くので
// 直接光は幾何的に 0(影の実装に依らない)= 明るさはすべて反射光。光の経路は仕切りの上の隙間だけ。
namespace zen::test
{
	namespace
	{
		enum class LightKind : uint8_t { None, Point, SpotTowardGap, SpotAwayFromGap };

		struct PartitionRoomCase final
		{
			LightKind light{ LightKind::Point };
			float intensity{ 40.0f };
			bool gapOpen{ true };   // false = 仕切りが天井まで届く(光の経路なし)
			PartitionKind partition{ PartitionKind::Box };
			float albedo{ 0.8f };   // 全面の反射率
		};

		/**
		* 仕切り部屋を組んで静的ベイクし、仕切りの右側の面の線形平均を返す。nullopt = ベイクが始まらない / 終わらない。
		* デバイス(system)はテスト内の全ケースで共有し、シーンと view(viewId)だけをケースごとに作る(デバイスの生成が重いため)。
		*/
		[[nodiscard]] std::optional<LinearMean> MeasurePartitionReceiver(RenderSystem& system, RenderGraphResourcePool& pool,
			const uint32_t viewId, const PartitionRoomCase& roomCase)
		{
			RenderScene scene{ system };

			GiBoxScene boxes{ system, scene };
			AddPartitionRoom(boxes, roomCase.albedo, roomCase.gapOpen, roomCase.partition);

			const Vector3f lightPosition{ kPartitionRoomLight[0], kPartitionRoomLight[1], kPartitionRoomLight[2] };
			PointLightHandle pointHandle{};
			SpotLightHandle spotHandle{};
			if (roomCase.light == LightKind::Point)
			{
				GpuPointLight point{};
				point.intensity = roomCase.intensity;
				point.position[0] = lightPosition.GetX();
				point.position[1] = lightPosition.GetY();
				point.position[2] = lightPosition.GetZ();
				point.radius = 20.0f;
				pointHandle = scene.GetPointLightFeature().AcquireLight(point, true);
			}
			else if (roomCase.light == LightKind::SpotTowardGap || roomCase.light == LightKind::SpotAwayFromGap)
			{
				// 隙間向き = 隙間を抜けて右側の天井 (0.5, 3, 0) を照らす / 逆向き = 左の壁を照らす(円錐が隙間に掛からない)。
				const Vector3f target{ roomCase.light == LightKind::SpotTowardGap
					? Vector3f{ 0.5f, 3.0f, 0.0f } : Vector3f{ -3.0f, 0.5f, 0.0f } };
				const Vector3f direction{ (target - lightPosition).NormalizedOr(Vector3f{ 0.0f, 1.0f, 0.0f }) };
				GpuSpotLight spot{};
				spot.intensity = roomCase.intensity;
				spot.position[0] = lightPosition.GetX();
				spot.position[1] = lightPosition.GetY();
				spot.position[2] = lightPosition.GetZ();
				spot.radius = 20.0f;
				spot.direction[0] = direction.GetX();
				spot.direction[1] = direction.GetY();
				spot.direction[2] = direction.GetZ();
				spot.cosInner = std::cos(Math::Pi * 8.0f / 180.0f);
				spot.cosOuter = std::cos(Math::Pi * 12.0f / 180.0f);
				spotHandle = scene.GetSpotLightFeature().AcquireLight(spot, true);
			}

			const PostProcessSnapshot postProcess{ MakeManualExposure(17.0f) }; // 強度 2 倍の撮影がトーンマップの肩に掛からない明るさ
			PipelineCaptureDesc view{ MakePartitionReceiverView(postProcess) };
			view.viewId = viewId;
			uint64_t frameCounter{ 0 };
			const uint32_t bakeFrames{ BakeStaticGiVolume(system, scene, pool, view, frameCounter, u8"gi.bakevolume 1") };
			std::optional<LinearMean> result{};
			if (bakeFrames != 0)
			{
				result = MeanLinearRgb(CapturePipelineFrames(system, scene, pool, view, 6, frameCounter));
			}

			scene.GetPointLightFeature().ReleaseLight(pointHandle);
			scene.GetSpotLightFeature().ReleaseLight(spotHandle);
			boxes.Release();
			return result;
		}

		/** レイトレース対応のデバイス。作れなければ null(呼び手が SKIP する)。 */
		[[nodiscard]] std::unique_ptr<rhi::Device> CreateRayTracingDevice()
		{
			std::unique_ptr<rhi::Device> device{ rhi::CreateDevice(
				rhi::DeviceDesc{ .validationLevel = rhi::ValidationLevel::Disabled, .rootSignature = zen::MakeGlobalRootSignatureDesc() }) };
			if (device && !device->SupportsRayTracing())
			{
				device.reset();
			}
			return device;
		}
	}

	// 点光源: 消灯 = 黒 / 点灯 = 反射光で明るい / 隙間を塞ぐ = 抑えられる / 強度 2 倍 = 2 倍 / 反射率を下げる = 暗くなる。
	TEST(DynamicGiLocalLight, PointLightBouncesThroughGapAndIsBlockedWhenClosed)
	{
		std::unique_ptr<rhi::Device> device{ CreateRayTracingDevice() };
		if (!device)
		{
			GTEST_SKIP() << "レイトレース非対応デバイスのためスキップします(GI プローブのベイクに DXR が要る)。";
		}
		RenderSystem system{ std::move(device) };
		RenderGraphResourcePool pool{ system.GetDevice() };
		ScopedCVars cvars{};
		SetGiTestCVars(cvars);
		ASSERT_TRUE(cvars.Set(u8"r.SkyLight", u8"0"));
		const std::optional<LinearMean> off{ MeasurePartitionReceiver(system, pool, 1, { .light = LightKind::None }) };
		const std::optional<LinearMean> on{ MeasurePartitionReceiver(system, pool, 2, { .light = LightKind::Point }) };
		const std::optional<LinearMean> closed{ MeasurePartitionReceiver(system, pool, 3, { .light = LightKind::Point, .gapOpen = false }) };
		const std::optional<LinearMean> doubled{ MeasurePartitionReceiver(system, pool, 4, { .light = LightKind::Point, .intensity = 80.0f }) };
		// 反射率 0.4 は強度を 8 倍にして撮る(暗い値のまま比べると、トーンマップの裾の非線形で比が潰れる)。
		const std::optional<LinearMean> darker{ MeasurePartitionReceiver(system, pool, 5, { .light = LightKind::Point, .intensity = 320.0f, .albedo = 0.4f }) };
		ASSERT_TRUE(off && on && closed && doubled && darker) << "GI プローブのベイクが始まらない / 終わらない";

		std::printf("[dgi local light] 点光源(仕切りの右面の線形平均): 消灯 %.5f / 点灯 %.5f / 隙間なし %.5f / 強度 2 倍 %.5f / 反射率 0.4・強度 8 倍 %.5f\n",
			off->Rgb(), on->Rgb(), closed->Rgb(), doubled->Rgb(), darker->Rgb());
		EXPECT_LT(off->Rgb(), 0.0005) << "前提: ライトが無ければ閉じた部屋は黒";
		EXPECT_GT(on->Rgb(), 0.01) << "点光源の光が反射で仕切りの裏へ届いていない(ヒット面の照明に点光源が入っていない)";
		EXPECT_LT(closed->Rgb(), on->Rgb() * 0.1) << "隙間を塞いでも仕切りの裏が明るい(遮蔽されていない / 漏れ)";
		// 線形性: 強度 2 倍で 2 倍(トーンマップは中間調が線形。量子化と肩の分の余裕を取る)。
		EXPECT_NEAR(doubled->Rgb() / on->Rgb(), 2.0, 0.3) << "ライトの強度に対して反射光が線形でない";
		// 反射率 0.8 → 0.4・強度 8 倍: 受光面の反射率で 1/2、ヒット面の反射 1 回ごとに 1/2。ベイクは 3 スイープ = 反射 1〜3 回の和なので、
		// 点灯に対する比は 8 × 1/2 ×(1/2 〜 1/8)= 2 〜 0.5 の間に入る。ヒット面の反射率が掛かっていなければ 4、余分に掛かれば 0.5 未満へ寄る。
		EXPECT_LT(darker->Rgb(), on->Rgb() * 2.1) << "反射率を下げても反射光が減らない(ヒット面の反射率が掛かっていない)";
		EXPECT_GT(darker->Rgb(), on->Rgb() * 0.4) << "反射率を半分にしたら反射光が減りすぎた(反射率が余分に掛かっている)";
	}

	// スポットライト: 円錐が隙間を抜けて右の天井を照らす = 明るい / 逆を向く = 右へは 2 回以上の反射でしか届かず暗い。
	TEST(DynamicGiLocalLight, SpotLightConeDecidesBounce)
	{
		std::unique_ptr<rhi::Device> device{ CreateRayTracingDevice() };
		if (!device)
		{
			GTEST_SKIP() << "レイトレース非対応デバイスのためスキップします(GI プローブのベイクに DXR が要る)。";
		}
		RenderSystem system{ std::move(device) };
		RenderGraphResourcePool pool{ system.GetDevice() };
		ScopedCVars cvars{};
		SetGiTestCVars(cvars);
		ASSERT_TRUE(cvars.Set(u8"r.SkyLight", u8"0"));
		const std::optional<LinearMean> toward{ MeasurePartitionReceiver(system, pool, 1, { .light = LightKind::SpotTowardGap, .intensity = 400.0f }) };
		const std::optional<LinearMean> away{ MeasurePartitionReceiver(system, pool, 2, { .light = LightKind::SpotAwayFromGap, .intensity = 400.0f }) };
		ASSERT_TRUE(toward && away) << "GI プローブのベイクが始まらない / 終わらない";

		std::printf("[dgi local light] スポットライト(仕切りの右面の線形平均): 隙間向き %.5f / 逆向き %.5f\n", toward->Rgb(), away->Rgb());
		EXPECT_GT(toward->Rgb(), 0.01) << "スポットライトの光が反射で仕切りの裏へ届いていない";
		EXPECT_LT(away->Rgb(), toward->Rgb() * 0.5) << "円錐の向きを変えても反射光が変わらない(円錐の減衰が効いていない)";
	}

	// 仕切りが厚さ 0 の 1 枚の布(両面マテリアル)でも、箱の仕切りと同じ桁の反射光が届き、布越しには漏れない。
	// 両面フラグが RT に届かないと、布の裏(受光面側)に当たったレイが「壁の中」になり、布の裏のプローブが黒く・無効になって
	// 受光面が暗くなる(Sponza のカーテン・Bistro の日よけに出た黒い楕円)。
	TEST(DynamicGiLocalLight, TwoSidedThinPartitionIsNotTreatedAsWall)
	{
		std::unique_ptr<rhi::Device> device{ CreateRayTracingDevice() };
		if (!device)
		{
			GTEST_SKIP() << "レイトレース非対応デバイスのためスキップします(GI プローブのベイクに DXR が要る)。";
		}
		RenderSystem system{ std::move(device) };
		RenderGraphResourcePool pool{ system.GetDevice() };
		ScopedCVars cvars{};
		SetGiTestCVars(cvars);
		ASSERT_TRUE(cvars.Set(u8"r.SkyLight", u8"0"));
		const std::optional<LinearMean> box{ MeasurePartitionReceiver(system, pool, 1, { .light = LightKind::Point }) };
		const std::optional<LinearMean> cloth{ MeasurePartitionReceiver(system, pool, 2,
			{ .light = LightKind::Point, .partition = PartitionKind::QuadTwoSided }) };
		const std::optional<LinearMean> clothClosed{ MeasurePartitionReceiver(system, pool, 3,
			{ .light = LightKind::Point, .gapOpen = false, .partition = PartitionKind::QuadTwoSided }) };
		ASSERT_TRUE(box && cloth && clothClosed) << "GI プローブのベイクが始まらない / 終わらない";

		std::printf("[dgi local light] 仕切りの種類(受光面の線形平均): 箱 %.5f / 両面の布 %.5f / 両面の布・隙間なし %.5f\n",
			box->Rgb(), cloth->Rgb(), clothClosed->Rgb());
		EXPECT_GT(box->Rgb(), 0.01) << "前提: 箱の仕切りで反射光が届く";
		// 布は厚さ 0 で、箱(厚さ 0.2)より受光面が光の経路に近く、仕切りの中の無効なプローブも無い = 箱より少し明るくてよい
		// (2026-10-08 実測 1.5 倍)。布の裏を「壁の中」として扱うと、受光面側のプローブが黒く・無効になり箱より暗くなる。
		EXPECT_GT(cloth->Rgb(), box->Rgb() * 0.8) << "両面の布の裏が暗い(両面マテリアルの裏面ヒットを壁の中として扱っている)";
		EXPECT_LT(cloth->Rgb(), box->Rgb() * 3.0) << "両面の布の裏が箱より大幅に明るい";
		// 布越しの漏れ: 隙間を塞げば(光の経路が布を通り抜ける以外に無い)受光面はほぼ黒い。
		EXPECT_LT(clothClosed->Rgb(), cloth->Rgb() * 0.1) << "隙間を塞いだ布の裏が明るい(布を通して光が漏れている)";
	}
}
