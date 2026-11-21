#include "TestBenchDevice.h" // 計測用のデバイス(検証なし)
#include <ZnRenderCore/RenderGraph/RenderGraph.h>
#include <ZnRenderCore/RenderGraph/RenderGraphHandle.h>
#include <ZnRenderCore/RenderGraph/RenderGraphPool.h>
#include <ZnRenderCore/RenderGraph/RenderGraphRegistry.h>
#include <ZnRenderCore/RenderView.h>
#include <ZnRenderCore/RenderViewSettings.h>
#include <ZnRenderCore/GpuUploadManager.h>
#include <ZnRenderer/RenderSystem.h>
#include <ZnRenderer/RenderScene.h>
#include <ZnRenderer/RenderPipeline.h>
#include <ZnRenderer/VolumetricCloudsFeature.h>
#include <ZnRenderer/SkyAtmosphereFeature.h>
#include <ZnRenderer/DirectionalLightFeature.h>
#include <ZnRenderer/GpuLight.h>
#include <ZnRhi/Rhi.h>
#include <ZnCore/Console/Console.h>
#include <ZnCore/Hal/PlatformMisc.h>
#include <ZnCore/Math/MathUtility.h>
#include <ZnCore/Math/Matrix44.h>
#include <ZnCore/Math/Quaternion.h>
#include <ZnCore/Tasks/TaskSystem.h>
#include <Passes/DeferredLighting.PsDeferredLighting.g.h> // gViewParamsCB(PerView 定数のミラー)

#include <ZnCore/Misc/ThirdPartyWarnings.h>

ZEN_THIRD_PARTY_INCLUDES_START
#define STB_IMAGE_WRITE_IMPLEMENTATION
#define STBI_WRITE_NO_STDIO
#include <stb_image_write.h>
ZEN_THIRD_PARTY_INCLUDES_END

#include <gtest/gtest.h>
#include <algorithm>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <iterator>
#include <string>
#include <vector>

// 雲の **画質 A/B**。シェーダの変更が絵をどれだけ動かすかを、同じ固定シーンの収束画像で比べる。
//
// 使い方(1 回の実行で 1 つのラベルぶんを書き出す):
//   1) 基準側のビルドで、テスト exe の引数  --cloud-ab-label=A  を付けて実行 → A_*.png と A_*.raw を書く
//   2) シェーダを変えてビルドし、--cloud-ab-label=B  で実行 → B_* を書き、A_* との差を出力する
//   比較相手は --cloud-ab-ref=<ラベル>(既定 "A")で変えられる。
//   ほかの引数(どれも省略可):
//     --cloud-ab-pitch=<度>          カメラの仰角(既定 0 = 水平。20 で地上から空を見上げる構図)
//     --cloud-ab-yaw=<度>            カメラの方位(既定 0。世界に固定の模様か画面に固定の模様かを見分けるときに振る)
//     --cloud-ab-set=k=v,k=v         雲のパラメータの上書き(VolumetricCloudsParams の項目名。例 noiseScale=0.6,extinction=130)
//     --cloud-ab-exec=a;b            コンソール行(空白は _ で書く。例 r.VolumetricClouds_2 = dimensional profile の可視化)
//
// 固定するもの: カメラ / 太陽 / 天候 / 風 / 露出 / 時刻。frameIndex だけを進めて時間再構成を収束させる
// (低解像度マーチ 4x4 の 1/16 更新なので、履歴が満ちるまで 1 周期では足りない)。
// 合否判定は置かない。数値と画像を出す土台で、採否は目視と併せて人が決める。
namespace zen::test
{
	namespace
	{
		using PerViewConstants = generated::targets::windows_dx12::gViewParamsCB;

		constexpr uint32_t kWidth{ 1280 };
		constexpr uint32_t kHeight{ 720 };
		constexpr uint32_t kRowPitch{ (kWidth * 4 + 255) & ~255u }; // 出力は BGRA8(LDR)
		constexpr uint32_t kFrameBytes{ kRowPitch * kHeight };
		/** 収束フレーム数。時間再構成 1 周期 = 16。履歴の重みが十分落ち着くまで 4 周期回す。 */
		constexpr uint32_t kConvergeFrames{ 64 };

		/** テスト exe の引数 `--name=value` の値。引数が無い・値が空なら fallback。 */
		[[nodiscard]] std::string OptionOr(const wchar_t* name, const char* fallback)
		{
			wchar_t buffer[256]{};
			if (!PlatformMisc::FindCommandLineOption(name, buffer, std::size(buffer)) || buffer[0] == L'\0')
			{
				return std::string{ fallback };
			}
			std::string value{};
			for (size_t i = 0; i < std::size(buffer) && buffer[i] != L'\0'; ++i) { value.push_back(static_cast<char>(buffer[i])); } // ラベルは ASCII のみ
			return value;
		}

		[[nodiscard]] std::filesystem::path OutputDir()
		{
			std::filesystem::path dir{ "Saved/CloudAudit/ImageAB" };
			std::error_code ec{};
			std::filesystem::create_directories(dir, ec);
			return dir;
		}

		/** BGRA8(行パディングあり)→ RGBA8(詰め)。PNG と差分計算はこちらを使う。 */
		[[nodiscard]] std::vector<uint8_t> ToPackedRgba(const uint8_t* mapped)
		{
			std::vector<uint8_t> rgba(static_cast<size_t>(kWidth) * kHeight * 4);
			for (uint32_t y = 0; y < kHeight; ++y)
			{
				const uint8_t* src{ mapped + static_cast<size_t>(y) * kRowPitch };
				uint8_t* dst{ rgba.data() + static_cast<size_t>(y) * kWidth * 4 };
				for (uint32_t x = 0; x < kWidth; ++x)
				{
					dst[x * 4 + 0] = src[x * 4 + 2];
					dst[x * 4 + 1] = src[x * 4 + 1];
					dst[x * 4 + 2] = src[x * 4 + 0];
					dst[x * 4 + 3] = 255;
				}
			}
			return rgba;
		}

		void WritePng(const std::vector<uint8_t>& rgba, const std::filesystem::path& path)
		{
			std::vector<uint8_t> encoded{};
			const auto append{ [](void* context, void* data, int size) {
				auto* buffer{ static_cast<std::vector<uint8_t>*>(context) };
				const auto* bytes{ static_cast<const uint8_t*>(data) };
				buffer->insert(buffer->end(), bytes, bytes + size);
			} };
			if (stbi_write_png_to_func(append, &encoded, static_cast<int>(kWidth), static_cast<int>(kHeight), 4,
					rgba.data(), static_cast<int>(kWidth * 4)) == 0)
			{
				ADD_FAILURE() << "PNG エンコードに失敗: " << path.string();
				return;
			}
			std::ofstream out{ path, std::ios::binary };
			out.write(reinterpret_cast<const char*>(encoded.data()), static_cast<std::streamsize>(encoded.size()));
		}

		void WriteRaw(const std::vector<uint8_t>& rgba, const std::filesystem::path& path)
		{
			std::ofstream out{ path, std::ios::binary };
			out.write(reinterpret_cast<const char*>(rgba.data()), static_cast<std::streamsize>(rgba.size()));
		}

		[[nodiscard]] bool ReadRaw(const std::filesystem::path& path, std::vector<uint8_t>& out)
		{
			std::ifstream in{ path, std::ios::binary };
			if (!in) { return false; }
			out.assign(std::istreambuf_iterator<char>{ in }, std::istreambuf_iterator<char>{});
			return out.size() == static_cast<size_t>(kWidth) * kHeight * 4;
		}

		/** LDR 8bit の素直な差分指標。知覚指標ではないが、変化の有無と大きさの一次判定には足りる。 */
		void ReportDifference(const std::vector<uint8_t>& reference, const std::vector<uint8_t>& current,
			const char* label, const std::filesystem::path& diffPath)
		{
			const size_t pixels{ static_cast<size_t>(kWidth) * kHeight };
			double sum{ 0.0 };
			uint32_t maxDiff{ 0 };
			size_t over2{ 0 };
			size_t over8{ 0 };
			size_t counted{ 0 }; // 地平線より下は地面が無く真っ黒。含めると指標が薄まるので空だけ数える
			std::vector<uint8_t> diffImage(pixels * 4, 255);
			for (size_t p = 0; p < pixels; ++p)
			{
				const bool sky{ reference[p * 4 + 0] > 8 || reference[p * 4 + 1] > 8 || reference[p * 4 + 2] > 8 };
				if (!sky) { continue; }
				++counted;
				uint32_t worst{ 0 };
				for (uint32_t c = 0; c < 3; ++c)
				{
					const int32_t d{ std::abs(static_cast<int32_t>(reference[p * 4 + c])
						- static_cast<int32_t>(current[p * 4 + c])) };
					worst = (std::max)(worst, static_cast<uint32_t>(d));
					sum += static_cast<double>(d);
				}
				maxDiff = (std::max)(maxDiff, worst);
				if (worst > 2) { ++over2; }
				if (worst > 8) { ++over8; }
				// 差分画像: 8 倍して可視化(白 = 差なし)。
				const uint8_t v{ static_cast<uint8_t>(255u - (std::min)(255u, worst * 8u)) };
				diffImage[p * 4 + 0] = 255;
				diffImage[p * 4 + 1] = v;
				diffImage[p * 4 + 2] = v;
			}
			WritePng(diffImage, diffPath);
			const double denominator{ static_cast<double>(counted > 0 ? counted : size_t{ 1 }) };
			std::printf("[cloud ab] %-8s sky %4.1f%%  mean %6.3f/255  max %3u  >2:%5.2f%%  >8:%5.2f%%  %s\n",
				label, 100.0 * denominator / static_cast<double>(pixels), sum / (denominator * 3.0), maxDiff,
				100.0 * static_cast<double>(over2) / denominator,
				100.0 * static_cast<double>(over8) / denominator,
				diffPath.filename().string().c_str());
		}
	}

	// 計測用(合否判定なし)= opt-in。Verify.ps1 の全テスト実行では走らない(RendererTests の時間の約 3 分の 1 を占めていた):
	//   Zen-RendererTests.exe --gtest_also_run_disabled_tests --gtest_filter=CloudImageAb.*
	TEST(CloudImageAb, DISABLED_ConvergedFrameAcrossSunElevations)
	{
		std::unique_ptr<rhi::Device> device{ CreateBenchDevice() };
		if (!device)
		{
			GTEST_SKIP() << "RHI デバイスを生成できません。";
		}
		const std::string label{ OptionOr(L"--cloud-ab-label", "A") };
		const std::string reference{ OptionOr(L"--cloud-ab-ref", "A") };
		const std::filesystem::path dir{ OutputDir() };

		RenderSystem system{ std::move(device) };
		RenderScene scene{ system };
		RenderGraphResourcePool pool{ system.GetDevice() };
		TaskSystem taskSystem{ TaskSystemDesc{ .debugName = u8"CloudImageAb" } };

		ConsoleRegistry& console{ ConsoleRegistry::Get() };
		(void)console.Execute(u8"r.VisBuffer 1");
		(void)console.Execute(u8"r.AA 0");
		(void)console.Execute(u8"r.AutoExposure 0"); // 露出固定(適応が入ると差が露出差に化ける)
		(void)console.Execute(u8"r.SSR 0");
		(void)console.Execute(u8"r.VolumetricFog 0");
		(void)console.Execute(u8"r.VolumetricClouds 1");
		(void)console.Execute(u8"r.VolumetricClouds.ResolutionDivisor 4");
		(void)console.Execute(u8"r.VolumetricClouds.SunGrid 1");
		(void)console.Execute(u8"r.VolumetricClouds.SunGridSlices 2");

		VolumetricCloudsParams clouds{};
		clouds.weather.evolutionSpeed = 0.0f;
		clouds.weather.windSpeedMps = 0.0f;
		// シェーダを変えずにパラメータだけ振る A/B 用の上書き(既定値を決めるときに使う)。
		{
			const std::string exec{ OptionOr(L"--cloud-ab-exec", "") };
			size_t begin{ 0 };
			while (begin < exec.size())
			{
				size_t end{ exec.find(';', begin) };
				if (end == std::string::npos) { end = exec.size(); }
				std::string line{ exec.substr(begin, end - begin) };
				for (char& ch : line) { if (ch == '_') { ch = ' '; } }
				if (!line.empty())
				{
					const std::u8string u8line{ line.begin(), line.end() };
					(void)console.Execute(u8line.c_str());
				}
				begin = end + 1;
			}
			struct Field { const char* name; float* value; };
			float msOctaves{ static_cast<float>(clouds.settings.msOctaves) };
			const Field fields[]{
				{ "coverageBias", &clouds.weather.coverageBias }, { "coverageScale", &clouds.weather.coverageScale },
				{ "typeBias", &clouds.weather.typeBias }, { "bottomTypeBias", &clouds.weather.bottomTypeBias },
				{ "minHeight01", &clouds.weather.minHeight01 }, { "maxHeight01", &clouds.weather.maxHeight01 },
				{ "heightVariation", &clouds.weather.heightVariation }, { "cirrusCoverage", &clouds.weather.cirrusCoverage },
				{ "noiseScale", &clouds.settings.noiseScale }, { "billowyScale", &clouds.settings.billowyScale },
				{ "extinction", &clouds.settings.extinction }, { "phaseForwardG", &clouds.settings.phaseForwardG },
				{ "phaseBackwardG", &clouds.settings.phaseBackwardG }, { "phaseLobeMix", &clouds.settings.phaseLobeMix },
				{ "ambientStrength", &clouds.settings.ambientStrength }, { "ambientOcclusionScale", &clouds.settings.ambientOcclusionScale },
				{ "lightEnergyScale", &clouds.settings.lightEnergyScale }, { "msOctaves", &msOctaves },
				{ "msAttenuation", &clouds.settings.msAttenuation }, { "msContribution", &clouds.settings.msContribution },
				{ "rainAbsorption", &clouds.settings.rainAbsorption }, { "mipDistanceScale", &clouds.settings.mipDistanceScale },
				{ "stepLodScale", &clouds.settings.stepLodScale }, { "layerMinKm", &clouds.settings.layerMinKm },
				{ "layerMaxKm", &clouds.settings.layerMaxKm }, { "ndfExtentKm", &clouds.settings.ndfExtentKm },
				{ "farFilterStrength", &clouds.settings.farFilterStrength }, { "maxMarchKm", &clouds.settings.maxMarchKm },
				{ "msDepthPower", &clouds.settings.msDepthPower }, { "msHeightPower", &clouds.settings.msHeightPower },
				{ "lightMarchKm", &clouds.settings.lightMarchKm }, { "groundAlbedo", &clouds.settings.groundAlbedo },
			};
			const std::string set{ OptionOr(L"--cloud-ab-set", "") };
			begin = 0;
			while (begin < set.size())
			{
				size_t end{ set.find(',', begin) };
				if (end == std::string::npos) { end = set.size(); }
				const std::string pair{ set.substr(begin, end - begin) };
				const size_t eq{ pair.find('=') };
				bool found{ false };
				if (eq != std::string::npos)
				{
					for (const Field& field : fields)
					{
						if (pair.substr(0, eq) == field.name) { *field.value = std::strtof(pair.c_str() + eq + 1, nullptr); found = true; }
					}
				}
				if (!found && !pair.empty()) { ADD_FAILURE() << "unknown --cloud-ab-set: " << pair; }
				begin = end + 1;
			}
			clouds.settings.msOctaves = static_cast<uint32_t>(msOctaves);
		}
		const float yawRad{ Math::DegreesToRadians(std::strtof(OptionOr(L"--cloud-ab-yaw", "0").c_str(), nullptr)) };
		const float pitchRad{ Math::DegreesToRadians(std::strtof(OptionOr(L"--cloud-ab-pitch", "0").c_str(), nullptr)) };
		scene.GetVolumetricCloudsFeature().SetParameters(clouds);
		scene.GetSkyAtmosphereFeature().SetParameters(SkyAtmosphereParams{});

		const rhi::BufferHandle readback{ system.GetDevice().CreateBuffer({
			.sizeInBytes = kFrameBytes, .usage = rhi::BufferUsage::CopyDst,
			.memory = rhi::MemoryAccess::Readback, .debugName = u8"CloudAbReadback" }) };

		struct SunCase final
		{
			const char* name;
			Vector3f direction;
		};
		const SunCase cases[]{
			{ "sunhigh", Vector3f{ 0.20f, -0.96f, 0.20f } },
			{ "sunlow", Vector3f{ 0.30f, -0.06f, 0.95f } },
			{ "sunfront", Vector3f{ -0.30f, -0.77f, -0.56f } }, // 太陽がカメラの前方上(仰角 50 度)。逆光ぎみで縁の明るさと芯の暗さを見る
		};

		const Vector3f cameraWs{ 0.0f, 2.0f, -2.0f };
		uint64_t frameCounter{ 0 };
		for (const SunCase& sunCase : cases)
		{
			GpuDirectionalLight sun{};
			sun.intensity = 4.0f;
			sun.color[0] = sun.color[1] = sun.color[2] = 1.0f;
			const Vector3f d{ sunCase.direction.NormalizedUnsafe() };
			sun.direction[0] = d.GetX();
			sun.direction[1] = d.GetY();
			sun.direction[2] = d.GetZ();
			const DirectionalLightHandle sunHandle{ scene.GetDirectionalLightFeature().AcquireLight(sun, false) };

			rhi::SyncPoint lastSync{};
			for (uint32_t i = 0; i < kConvergeFrames; ++i)
			{
				const uint64_t frame{ frameCounter++ };
				const bool capture{ i + 1 == kConvergeFrames };
				system.GetDevice().BeginFrame();
				system.GetUploads().RetireCompleted();
				system.GetUploads().Flush();

				const Matrix44f cameraToWorld{ Matrix44f::FromScaleRotationTranslation(
					Vector3f{ 1.0f, 1.0f, 1.0f }, Quaternion::FromRotationY(Math::Pi + yawRad) * Quaternion::FromRotationX(pitchRad), cameraWs) };
				RenderView view{};
				view.SetDimensions(kWidth, kHeight);
				view.SetViewTransforms(cameraToWorld.InverseFast(), Matrix44f::PerspectiveInfiniteReverseRh(
					1.0471976f, static_cast<float>(kWidth) / static_cast<float>(kHeight), 0.1f));
				view.SetViewId(1);
				view.SetNearPlane(0.1f);
				view.SetTimeSeconds(12.0); // 時刻固定
				RenderViewSettings viewSettings{};
				viewSettings.showGrid = false;
				view.SetSettings(viewSettings);
				view.SetFrameIndex(frame);

				PerViewConstants perView{};
				perView.viewProj = view.ViewProj();
				perView.invViewProj = view.ViewProj().InverseFast();
				perView.cameraWorldPos = cameraWs;
				perView.prevViewProj = perView.viewProj;
				perView.prevInvViewProj = perView.invViewProj;
				perView.invViewProjUnjittered = perView.invViewProj;
				perView.frameIndex = static_cast<uint32_t>(frame);
				const rhi::TransientAllocation viewConstants{
					system.GetDevice().AllocateTransient(sizeof(PerViewConstants), 256) };
				std::memcpy(viewConstants.cpuAddress, &perView, sizeof(PerViewConstants));
				view.SetViewConstants(viewConstants.gpuAddress);

				RenderGraph graph{ system.GetDevice(), pool, nullptr, &taskSystem };
				const RGTextureHandle color{ system.GetOrCreateViewportPipeline(1).Render(
					graph, &scene, view, system.GetOrCreateViewState(1)) };
				if (capture)
				{
					const RGBufferHandle readbackHandle{ graph.ImportBuffer(u8"CloudAbReadback", readback,
						rhi::BufferDesc{ .sizeInBytes = kFrameBytes, .usage = rhi::BufferUsage::CopyDst,
							.memory = rhi::MemoryAccess::Readback },
						rhi::PipelineAccess::CopyDst, rhi::PipelineAccess::CopyDst) };
					struct CopyData { RGTextureSRV color{}; };
					graph.AddComputePass<CopyData>(u8"CloudAbImageCopy",
						[&](ComputePassBuilder& builder, CopyData& data)
						{
							data.color = builder.Read(graph.CreateSRV(color), rhi::PipelineAccess::CopySrc);
							(void)builder.Write(readbackHandle, rhi::PipelineAccess::CopyDst);
						},
						[readback, color](const RenderGraphRegistry& registry, const CopyData&,
							rhi::CommandContext& ctx)
						{
							ctx.CopyTextureToBuffer(readback, 0, registry.GetTexture(color), 0, 0);
						});
				}
				graph.Compile();
				lastSync = graph.Execute();
				system.GetDevice().EndFrame();
			}
			system.GetDevice().WaitCpu(lastSync);
			system.GetDevice().WaitIdle();

			const std::vector<uint8_t> rgba{ ToPackedRgba(
				static_cast<const uint8_t*>(system.GetDevice().GetMappedAddress(readback))) };
			const std::string stem{ label + "_" + sunCase.name };
			WritePng(rgba, dir / (stem + ".png"));
			WriteRaw(rgba, dir / (stem + ".raw"));
			std::printf("[cloud ab] wrote %s\n", (dir / (stem + ".png")).string().c_str());

			if (label != reference)
			{
				std::vector<uint8_t> referenceRgba{};
				if (ReadRaw(dir / (reference + "_" + sunCase.name + ".raw"), referenceRgba))
				{
					ReportDifference(referenceRgba, rgba, sunCase.name,
						dir / ("diff_" + reference + "_" + stem + ".png"));
				}
				else
				{
					std::printf("[cloud ab] 参照 %s_%s.raw が無いので差分は出さない\n",
						reference.c_str(), sunCase.name);
				}
			}
			scene.GetDirectionalLightFeature().ReleaseLight(sunHandle);
		}
		system.GetDevice().DestroyBuffer(readback);
	}
}
