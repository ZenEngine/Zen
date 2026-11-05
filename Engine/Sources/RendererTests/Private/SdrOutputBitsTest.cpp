// SDR の 10 bit 出力(Docs/Design/HdrOutput.md §11)。
//  - LdrOutput.h: 10 bit → 8 bit の変換(撮影の唯一の方法)が最も近い段で、チャンネルの並びが BGRA8 の約束どおり。
//  - パイプライン: sdrBits 10 の view は最終色(FinalColor)を R10G10B10A2 で作り、符号化前の色は 8 bit と同じ
//    (各画素の差 = 2 つの量子化の幅の半分の和まで。比べる撮影は AA・オーバーレイなし = 量子化した値を混ぜる段が無い)。
//    10 bit の段で値が出ている(途中で 8 bit に丸めていない)。
//    FXAA・グリッド・軸ナビ(10 bit の PSO)を通す撮影でもデバッグレイヤーのエラーが出ない。
#include <ZnRenderer/GpuLight.h>
#include <ZnRenderer/PointLightFeature.h>
#include <ZnRenderer/Pipeline/LdrOutput.h>
#include <gtest/gtest.h>
#include "TestGiScenes.h"

#include <algorithm>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <memory>

namespace zen::test
{
	TEST(LdrOutput, TenToEightBitIsNearestAndKeepsBgraOrder)
	{
		for (uint32_t value{ 0 }; value < 1024u; ++value)
		{
			const uint32_t expected{ static_cast<uint32_t>(std::floor(static_cast<double>(value) * 255.0 / 1023.0 + 0.5)) };
			ASSERT_EQ(Unorm10ToUnorm8(value), expected) << "10 bit の値 " << value;
		}
		// R = 1023 / G = 512 / B = 0 / A = 2(R が下位 10 bit)→ BGRA8 = (0, 128, 255, 170)。
		const uint32_t packed{ 1023u | (512u << 10) | (0u << 20) | (2u << 30) };
		uint8_t pixel[4]{};
		std::memcpy(pixel, &packed, sizeof(packed));
		ConvertRgb10A2ToBgra8(pixel, pixel, 1); // 同じ場所へ書いてよい
		EXPECT_EQ(pixel[0], 0u);
		EXPECT_EQ(pixel[1], 128u);
		EXPECT_EQ(pixel[2], 255u);
		EXPECT_EQ(pixel[3], 170u);
		EXPECT_EQ(LdrOutputFormat(DisplayOutput{}), rhi::TextureFormat::B8G8R8A8_Unorm);
		DisplayOutput tenBit{};
		tenBit.sdrBits = 10;
		EXPECT_EQ(LdrOutputFormat(tenBit), rhi::TextureFormat::R10G10B10A2_Unorm);
		tenBit.mode = DisplayOutputMode::HdrScRgb; // HDR 表示の SDR の層は α を使うので 8 bit のまま
		EXPECT_EQ(LdrOutputFormat(tenBit), rhi::TextureFormat::B8G8R8A8_Unorm);
	}

	TEST(SdrOutputBits, TenBitFinalColorMatchesEightBitWithFinerSteps)
	{
		std::unique_ptr<rhi::Device> device{ rhi::CreateDevice(
			rhi::DeviceDesc{ .validationLevel = rhi::ValidationLevel::DebugLayer, .rootSignature = zen::MakeGlobalRootSignatureDesc() }) };
		if (!device)
		{
			GTEST_SKIP() << "RHI デバイスを生成できません。";
		}
		RenderSystem system{ std::move(device) };
		RenderGraphResourcePool pool{ system.GetDevice() };
		RenderScene scene{ system };
		GiBoxScene boxes{ system, scene };
		ScopedCVars cvars{};
		SetGiTestCVars(cvars); // 時間方向・画面空間の項を止める(同じ入力なら同じ画像)
		(void)cvars.Set(u8"r.SkyLight", u8"0");
		// 比べるのは符号化前の色 = 出力のディザ(各 bit 数の ±1 段の雑音。HdrOutput.md §12)は止める。ディザは OutputDitherTest が見る。
		(void)cvars.Set(u8"r.Output.Dither", u8"0");
		// 点光源の減衰で床・壁・仕切りに滑らかな明暗が付く(暗部の段を数えられる)。
		AddPartitionRoom(boxes, 0.6f, true);
		GpuPointLight point{};
		point.intensity = 200.0f;
		point.position[0] = kPartitionRoomLight[0];
		point.position[1] = kPartitionRoomLight[1];
		point.position[2] = kPartitionRoomLight[2];
		point.radius = 20.0f;
		const PointLightHandle light{ scene.GetPointLightFeature().AcquireLight(point, true) };

		const PostProcessSnapshot postProcess{ MakeManualExposure(20.0f) };
		PipelineCaptureDesc view{ MakeGiView(Vector3f{ -2.7f, 1.5f, 0.0f }, Quaternion::FromRotationY(-Math::Pi * 0.5f),
			Math::Pi * 70.0f / 180.0f, postProcess, 1) };
		view.width = 128;
		view.height = 128;
		view.showViewAxes = false; // 比べる撮影はオーバーレイなし

		system.GetDevice().ClearValidationMessages();
		uint64_t frames8{ 0 };
		const PipelineCapture eight{ CapturePipelineFrames(system, scene, pool, view, 4, frames8) };
		view.sdrBits = 10;
		view.viewId = 2; // 履歴を分ける
		uint64_t frames10{ 0 };
		const PipelineCapture ten{ CapturePipelineFrames(system, scene, pool, view, 4, frames10) };
		// 10 bit の PSO を通す撮影: FXAA(LDR → LDR)・グリッド(SceneOverlay)・軸ナビ(EditorHud)。値は比べない。
		(void)cvars.Set(u8"r.AA", u8"2");
		view.showGrid = true;
		view.showViewAxes = true;
		view.viewId = 3;
		uint64_t framesOverlay{ 0 };
		const PipelineCapture tenWithOverlays{ CapturePipelineFrames(system, scene, pool, view, 2, framesOverlay) };
		EXPECT_EQ(tenWithOverlays.format, rhi::TextureFormat::R10G10B10A2_Unorm) << "FXAA の出力が 10 bit でない";
		const std::vector<String> messages{ system.GetDevice().DrainValidationMessages() };
		for (const String& message : messages)
		{
			// WARNING(クリア値の不一致など既存のもの)は見ない。PSO と描く先の形式の食い違いは ERROR で出る。
			if (std::strstr(reinterpret_cast<const char*>(message.GetData()), "WARNING") == nullptr)
			{
				ADD_FAILURE() << "デバッグレイヤー: " << reinterpret_cast<const char*>(message.GetData());
			}
		}
		scene.GetPointLightFeature().ReleaseLight(light);
		boxes.Release();

		ASSERT_EQ(eight.format, rhi::TextureFormat::B8G8R8A8_Unorm);
		ASSERT_EQ(ten.format, rhi::TextureFormat::R10G10B10A2_Unorm) << "sdrBits 10 の view の最終色が 10 bit でない";

		// 同じ色を 2 つの幅で量子化した差 = 各量子化の誤差の和まで。D3D の float → UNORM の変換は 0.6 ULP までの誤差を許す
		// (最も近い段なら 0.5)= 0.6 段 × 2。
		constexpr double kTolerance{ 0.6 / 255.0 + 0.6 / 1023.0 };
		double maxDifference{ 0.0 };
		uint32_t finerThanEightBit{ 0 }; // 10 bit の値が 8 bit で表せない(= 8 bit を経由していない)チャンネルの数
		uint32_t nonBlack{ 0 };
		const size_t pixels{ static_cast<size_t>(view.width) * view.height };
		for (size_t i{ 0 }; i < pixels; ++i)
		{
			uint32_t packed{ 0 };
			std::memcpy(&packed, ten.raw.data() + i * 4u, sizeof(packed));
			const uint32_t ten10[3]{ (packed >> 20) & 0x3FFu, (packed >> 10) & 0x3FFu, packed & 0x3FFu }; // B, G, R
			for (uint32_t c{ 0 }; c < 3; ++c)
			{
				const double a8{ static_cast<double>(eight.raw[i * 4u + c]) / 255.0 };
				const double a10{ static_cast<double>(ten10[c]) / 1023.0 };
				maxDifference = (std::max)(maxDifference, std::abs(a8 - a10));
				const uint32_t viaEightBit{ static_cast<uint32_t>(std::floor(Unorm10ToUnorm8(ten10[c]) * 1023.0 / 255.0 + 0.5)) };
				finerThanEightBit += viaEightBit != ten10[c] ? 1u : 0u;
				nonBlack += ten10[c] != 0 ? 1u : 0u;
			}
		}
		std::printf("[SdrOutputBits] 最大差 %.6f(許容 %.6f)/ 8 bit で表せない 10 bit の値 %u / 0 でない値 %u\n",
			maxDifference, kTolerance, finerThanEightBit, nonBlack);
		ASSERT_GT(nonBlack, static_cast<uint32_t>(pixels)) << "画が暗すぎる(テストの前提 = 明暗の付いた部屋 が崩れている)";
		EXPECT_LE(maxDifference, kTolerance) << "8 bit と 10 bit で符号化前の色が違う";
		// 10 bit の段のうち 8 bit で表せるのは約 1/4。途中で 8 bit に丸めていれば 0 になる。
		EXPECT_GT(finerThanEightBit, nonBlack / 2u) << "10 bit の最終色が 8 bit の段にしか値を持たない(途中で 8 bit に丸めている)";
	}
}
