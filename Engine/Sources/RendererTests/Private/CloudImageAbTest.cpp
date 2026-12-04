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
#include <ZnRenderer/PostProcess/PostProcessSnapshot.h> // 露出を Manual に固定
#include <ZnRenderer/PostProcess/ExposureParams.h>
#include <ZnRenderer/SkyAtmosphereFeature.h>
#include <ZnRenderer/DirectionalLightFeature.h>
#include <ZnRenderer/GpuLight.h>
#include <ZnRhi/Rhi.h>
#include <ZnCore/Console/Console.h>
#include <ZnCore/Misc/CommandLine.h>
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
//     --cloud-ab-ev=<EV>             露出補正(+ で明るく。露出は常に Manual 固定)
//     --cloud-ab-yawrate=<deg>       1 フレームごとにカメラを回す(動いているときの粒・残像を見る)
//     --cloud-ab-dt=<sec>            1 フレームで進める時間(風で雲が流れるときの残像を見る。既定 0 = 時刻固定)
//     --cloud-ab-height=<m>          カメラの高さ(既定 2)。雲層より上 + pitch -90 で分布を真上から見る
//     --cloud-ab-x=<m> / --cloud-ab-z=<m>  カメラの水平位置(既定 0 / -2)。雲層の中の高さから水平に撮るとき、雲の無い所へ動かす
//     --cloud-ab-model=<fw|hzd>      密度と太陽光の式。fw = Forbidden West(既定)、hzd = 前作(Horizon Zero Dawn。資料の雲層・地図の大きさも入れる)
//     --cloud-ab-mie=<倍率>          大気の霞(Mie の散乱・消散)の倍率(既定 1)。--cloud-ab-mie-height=<km> は霞の層の厚さ(既定 1.2)
//     --cloud-ab-frames=<n>          収束フレーム数(既定 64)
//     --cloud-ab-yaw=<度>            カメラの方位(既定 0。世界に固定の模様か画面に固定の模様かを見分けるときに振る)
//     --cloud-ab-set=k=v,k=v         雲のパラメータの上書き(VolumetricCloudsParams の項目名。例 noiseScale=0.6,extinction=130)
//     --cloud-ab-influence-toptype=<v> / -bottomtype=<v>   見本の Top Type(既定 0.40 = p23 の積雲)/ Bottom Type(既定 0.25)
//     --cloud-ab-influence=p35       Influence NDF の見本(2022 p35 の構図)を渡す。狙った位置に置くには "--cloud-ab-exec=r.VolumetricClouds.NdfWarpTiles 0" を併用
//     --cloud-ab-influence-file=<path>    地図を生データで置き換える(512^2 RGBA8)。--cloud-ab-influence-file-b=<path> で B 側(R = 雲頂の高さ、A = マスク)も渡す
//     --cloud-ab-noise-file=<path>   低周波の 3D ノイズを生データで置き換える(128^3 RGBA8、mip 0〜4 を順に詰めたもの)
//     "--cloud-ab-exec=a;b"         コンソール行(; 区切り。行に空白が入るので引数全体を引用符で囲む。例 "--cloud-ab-exec=r.VolumetricClouds 2" = dimensional profile の可視化)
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

		/** テスト exe の引数 `--name=value` の値(name は `--` を除いた名前)。引数が無い・値が空なら fallback。 */
		[[nodiscard]] std::string OptionOr(const char8_t* name, const char* fallback)
		{
			const std::optional<StringView> value{ CommandLine::Get().GetOptionValue(name) };
			if (!value.has_value() || value->IsEmpty())
			{
				return std::string{ fallback };
			}
			return std::string{ reinterpret_cast<const char*>(value->data()), value->size() };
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

		/**
		* Influence NDF の見本(`--cloud-ab-influence=p35`): Nubis Evolved 2022 p35 の構図を、塊の並びとして描く。
		* 中央に肩の張った雲塊、その右に晴れ間、左右と奥に別の雲。座標はカメラから見た km(right / forward)で、
		* カメラは原点付近・前方 = 世界 +Z(方位 0 のとき)。NDF のタイル(16km)へは u = -right / 16、v = -forward / 16 で写す
		* (スカイ空間は x = 世界 X、y = -世界 Z。前方 +Z を向いたカメラの右は 世界 -X)。
		* マスクは全面 1 = 手続き生成の低層雲を全部置き換える(撮影で形だけを比べるため)。
		*/
		struct InfluenceLobe final
		{
			float rightKm;
			float forwardKm;
			float radiusKm;
			float top01; // 雲頂(NDF 高度範囲の 0..1)
		};

		constexpr uint32_t kInfluenceSize{ 512 };
		constexpr float kInfluenceTileKm{ 16.0f };
		constexpr float kInfluenceBase01{ 0.15f };

		void BuildP35Influence(std::vector<uint8_t>& texelsA, std::vector<uint8_t>& texelsB, const float topType, const float bottomType, const bool singleMass)
		{
			// 基準の雲塊 1 つ(2022 p35 / p36 の中央下の塊の読み取り: 幅の約 1/3 ずつの 3 つの肩 = 一段低い左の段・中央の棚・谷を挟んだ右の房)。
			// 幅 約 1.5km を正面 2.2km に置く(仰角 27 度前後で画面幅の約 1/3)。他の雲は置かない。
			static constexpr InfluenceLobe kMassLobes[]{
				{ -0.05f, 2.30f, 0.42f, 0.62f }, { 0.15f, 2.45f, 0.38f, 0.60f }, // 中央の棚
				{ -0.55f, 2.15f, 0.33f, 0.48f }, { -0.80f, 2.05f, 0.20f, 0.42f }, // 左の一段低い段
				{ 0.72f, 2.20f, 0.28f, 0.60f },                                    // 右の房(中央との間が谷)
				{ 0.45f, 2.27f, 0.26f, 0.44f },                                    // 谷の底(被覆は切らず、雲頂だけ低い)
			};
			static constexpr InfluenceLobe kLobes[]{
				// 中央の塊: 高い芯と、肩になる低い房
				{ -0.5f, 5.0f, 1.6f, 0.90f }, { -1.9f, 4.6f, 1.0f, 0.60f }, { 0.9f, 5.3f, 1.0f, 0.65f },
				{ -0.3f, 3.8f, 0.8f, 0.50f }, { 0.2f, 6.2f, 1.2f, 0.75f },
				// 右奥(中央との間は晴れ間)
				{ 6.0f, 7.0f, 1.6f, 0.70f }, { 7.2f, 6.4f, 1.0f, 0.50f },
				// 左
				{ -5.0f, 4.5f, 1.8f, 0.80f }, { -6.3f, 5.3f, 1.1f, 0.55f },
				// 頭上の左寄り
				{ -2.5f, 1.8f, 1.5f, 0.75f },
				// 奥の低い雲
				{ -3.0f, 11.0f, 1.2f, 0.40f }, { 1.0f, 12.0f, 1.4f, 0.45f }, { 4.0f, 10.5f, 1.0f, 0.40f }, { -7.0f, 12.5f, 1.3f, 0.40f },
			};
			const auto wrap{ [](float value, float low) { // [low, low + タイル) へ折り返す
				float v{ std::fmod(value - low, kInfluenceTileKm) };
				if (v < 0.0f) { v += kInfluenceTileKm; }
				return v + low;
			} };
			const auto smooth{ [](float a, float b, float x) {
				const float s{ std::clamp((x - a) / (b - a), 0.0f, 1.0f) };
				return s * s * (3.0f - 2.0f * s);
			} };
			const auto toByte{ [](float v) { return static_cast<uint8_t>(std::clamp(v, 0.0f, 1.0f) * 255.0f + 0.5f); } };
			texelsA.assign(static_cast<size_t>(kInfluenceSize) * kInfluenceSize * 4, 0);
			texelsB.assign(static_cast<size_t>(kInfluenceSize) * kInfluenceSize * 4, 0);
			for (uint32_t y{ 0 }; y < kInfluenceSize; ++y)
			{
				for (uint32_t x{ 0 }; x < kInfluenceSize; ++x)
				{
					const float u{ (static_cast<float>(x) + 0.5f) / static_cast<float>(kInfluenceSize) };
					const float v{ (static_cast<float>(y) + 0.5f) / static_cast<float>(kInfluenceSize) };
					const float rightKm{ wrap(-u * kInfluenceTileKm, -8.0f) };
					const float forwardKm{ wrap(-v * kInfluenceTileKm, -3.0f) };
					float coverage{ 0.0f };
					float top{ kInfluenceBase01 };
					float dome{ 0.0f };
					const InfluenceLobe* const lobes{ singleMass ? kMassLobes : kLobes };
					const size_t lobeCount{ singleMass ? std::size(kMassLobes) : std::size(kLobes) };
					for (size_t lobeIndex{ 0 }; lobeIndex < lobeCount; ++lobeIndex)
					{
						const InfluenceLobe& lobe{ lobes[lobeIndex] };
						const float dx{ rightKm - lobe.rightKm };
						const float dy{ forwardKm - lobe.forwardKm };
						const float inside{ 1.0f - std::sqrt(dx * dx + dy * dy) / lobe.radiusKm }; // 中心 1 → 縁 0
						if (inside <= 0.0f) { continue; }
						coverage = (std::max)(coverage, smooth(0.0f, 0.35f, inside));
						const float lobeDome{ smooth(0.0f, 0.7f, inside) };
						dome = (std::max)(dome, lobeDome);
						top = (std::max)(top, kInfluenceBase01 + 0.2f + (lobe.top01 - kInfluenceBase01 - 0.2f) * lobeDome);
					}
					const size_t i{ (static_cast<size_t>(y) * kInfluenceSize + x) * 4 };
					texelsA[i + 0] = toByte(coverage);
					texelsA[i + 1] = toByte(bottomType);
					// 基準の雲塊は、生成器と同じく塊の芯ほど type を上げる(2022 の NDF は type を画素ごとに持つ。一定だと LUT の帯が同じ高さに並ぶ)
					texelsA[i + 2] = toByte(singleMass ? topType + 0.16f * (dome - 0.5f) : topType);
					texelsA[i + 3] = toByte(kInfluenceBase01 + (1.0f - dome) * 0.1f); // minHeight01(縁で持ち上げる)
					texelsB[i + 0] = toByte(top);                                     // maxHeight01
					texelsB[i + 3] = 255;                                             // 低層雲のマスク = 全面
				}
			}
		}

		[[nodiscard]] rhi::TextureHandle CreateInfluenceTexture(rhi::Device& device, const char8_t* name, const std::vector<uint8_t>& texels)
		{
			rhi::TextureCreateDesc desc{};
			desc.width = kInfluenceSize;
			desc.height = kInfluenceSize;
			desc.format = rhi::TextureFormat::R8G8B8A8_Unorm;
			desc.usage = rhi::TextureUsage::ShaderResource | rhi::TextureUsage::CopyDestination;
			desc.debugName = name;
			const rhi::TextureHandle texture{ device.CreateTexture(desc) };
			const rhi::TextureUploadLayout layout{ device.GetTextureUploadLayout(texture, 0) };
			const rhi::BufferHandle staging{ device.CreateBuffer({ .sizeInBytes = layout.totalBytes,
				.usage = rhi::BufferUsage::CopySrc, .memory = rhi::MemoryAccess::Upload, .debugName = u8"CloudAbInfluenceStaging" }) };
			uint8_t* mapped{ static_cast<uint8_t*>(device.GetMappedAddress(staging)) };
			for (uint32_t y{ 0 }; y < kInfluenceSize; ++y)
			{
				std::memcpy(mapped + static_cast<size_t>(y) * layout.rowPitchInBytes,
					texels.data() + static_cast<size_t>(y) * kInfluenceSize * 4, static_cast<size_t>(kInfluenceSize) * 4);
			}
			rhi::CommandContext* context{ device.AcquireContext(rhi::CommandQueueType::Graphics) };
			context->TextureLayoutBarrier({ .texture = texture, .before = rhi::PipelineAccess::Undefined, .after = rhi::PipelineAccess::CopyDst });
			context->CopyBufferToTexture(texture, 0, 0, staging, 0);
			context->TextureLayoutBarrier({ .texture = texture, .before = rhi::PipelineAccess::CopyDst, .after = rhi::PipelineAccess::SrvPixel });
			rhi::CommandContext* contexts[]{ context };
			device.WaitCpu(device.GetQueue(rhi::CommandQueueType::Graphics).Submit(contexts));
			device.DestroyBuffer(staging);
			return texture;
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
		const std::string label{ OptionOr(u8"cloud-ab-label", "A") };
		const std::string reference{ OptionOr(u8"cloud-ab-ref", "A") };
		const std::filesystem::path dir{ OutputDir() };

		RenderSystem system{ std::move(device) };
		RenderScene scene{ system };
		RenderGraphResourcePool pool{ system.GetDevice() };
		TaskSystem taskSystem{ TaskSystemDesc{ .debugName = u8"CloudImageAb" } };

		ConsoleRegistry& console{ ConsoleRegistry::Get() };
		(void)console.Execute(u8"r.VisBuffer 1");
		(void)console.Execute(u8"r.AA 0");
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
			// --cloud-ab-model=hzd: 前作(Horizon Zero Dawn)の式に切り替え、資料の値を入れる。--cloud-ab-exec と --cloud-ab-set はこの後に効く(上書きできる)。
			//   雲層 1.5〜5.0 km(GPU Pro 7 4.5.1: 高度 1.5 km から厚さ 3.5 km)、地図 60 km(同 4.3.3)、風による傾き 0.5 km(同 4.3.4)。
			//   地図の模様の細かさ(patternRepeat 2)は資料に無い(撮影で決めた値)。
			if (OptionOr(u8"cloud-ab-model", "fw") == "hzd")
			{
				(void)console.Execute(u8"r.VolumetricClouds.DensityModel 1");
				clouds.settings.layerMinKm = 1.5f;
				clouds.settings.layerMaxKm = 5.0f;
				clouds.settings.ndfExtentKm = 60.0f;
				clouds.settings.windSkewKm = 0.5f;
				clouds.settings.windRiseRatio = 0.1f; // GPU Pro 7 4.3.4: ノイズを流す向きに (0, 0.1, 0) を足す
				clouds.settings.maxMarchKm = 35.0f; // [2015 p47]「半径 35,000 m まで描く」。15,000 m から先を被覆 50% 前後の積雲へ寄せる処理は入れていない
				clouds.weather.patternRepeat = 2;
				// 3D ノイズの世界での大きさと消散係数は資料に値が無い。[2017 p38](低周波ノイズだけの絵)に合わせて撮影で決めた値:
				//   低周波の周期 5 km(房が雲の幅の 1/4 前後になる。1 km だと縁の毛羽にしかならない)、高周波の周期 0.33 km(0.17 km だと繰り返しが網目に見え、0.67 km だと縁が滑らかな塊になる)、
				//   消散係数 150(20 だと縁がぼけて房の形が出ない)。mip の係数は 1 テクセルの大きさ(周期 / 128)に比例させる。
				// 低周波の周期は、太陽光を講演のコード例に合わせたあとで 5 / 3 / 2 / 1 km を撮り直して 2 km にした(0.5 /km)。5 km は雲の縁が大きな丸い塊だけになり、
				// 2 km で [2017 p39] のような縁のちぎれた房が出る。1 km は雲が細かい破片に割れる。
				clouds.settings.noiseScale = 0.5f;
				clouds.settings.mipDistanceScale = 0.04f;
				clouds.settings.extinction = 150.0f;
				// 高周波の周期は 0.67 km(1.5 /km)。高周波ノイズを [2015 p34] の画像に合わせた(セル数 3 / 6 / 8 の 2 段重ね)あとは、
				// 0.33 km(3 /km)だと房が読む mip の 1 テクセルより小さくなって面が滑らかになる。0.67 km で雲の面に中くらいの房(200 m 前後)が並ぶ。1 km も大差ない。
				clouds.settings.detailNoiseScale = 1.5f;
				// 被覆の倍率 0.65: 地図の被覆([2017 p56] の図に合わせた分布。雲の中の中央値 0.62)のままだと、資料どおりの式では
				// 3D ノイズが本体を削れず箱になる(密度が 0 になるのは base_cloud × 勾配 <= 1 - 被覆。base_cloud の 5〜95% は 0.49〜0.75)。
				// 0.55 / 0.65 / 0.75 / 0.85 / 1.0 を撮り比べ、[2017 p39] の房のある積雲に最も近い値(資料に無い値)。
				// 高周波ノイズを [2015 p34] の画像に合わせ、太陽光の深さを密度の和にしたあとで 0.65 / 0.7 / 0.8 / 1.0 を撮り直した:
				// 0.65 は密度が低く(雲の中の中央値 0.04 前後)高周波が本体まで削る。0.8 以上は 3D ノイズが削れず滑らかな板になる。
				// 地図の縁を [2017 p53] の測定値に合わせたあと(被覆が縁からなだらかに上がる)で 0.7 / 0.85 / 1.0 を撮り直した: 1.0 は空の大半が雲頂の平らな厚い雲になり、
				// 0.85 は [2017 p91] より雲が多い。0.7 のままにした。
				clouds.weather.coverageScale = 0.7f;
				// 雲の種類を 0.2 下げる(地図の種類 0.5〜1.0 → 0.3〜0.8)。[GDC 2022 p11] の表は種類 0.4 から上で雲頂が雲層の上端近く(高さ 0.8〜0.95)まで届くので、
				// そのままだと被覆の高い雲がすべて厚さ 3 km の縦の壁になる。[2017 p39 / p41] の雲は幅より薄い。種類の分布は資料に無い(撮影で決めた値)。
				clouds.weather.typeBias = -0.2f;
				// 太陽光の明るさの倍率。前作の式は位相関数が正規化の π² 倍 [2017 p77] で、太陽の強さの単位(資料に無い)しだいで全体の明るさが決まる。
				// 0.5 でも日の当たる面がトーンマップの肩に入り、雲の中の明暗が潰れて一様な白になる(環境光だけの絵は暗い灰色で、直射光が大きすぎる)。
				// 円錐を 0.3 km にしたあとは 0.3 で明暗が残る(0.15 / 0.22 / 0.3 を撮り比べ。資料に無い値)。
				clouds.settings.lightEnergyScale = 0.3f;
				// 太陽へ向かう円錐の長さ(7 点で密度を足す範囲。資料に無い値)。0.3 km と 1 km を撮り比べ、短い方が雲の面の房(100〜200 m)が陰になる。
				clouds.settings.lightMarchKm = 0.3f;
			}
			const std::string exec{ OptionOr(u8"cloud-ab-exec", "") };
			size_t begin{ 0 };
			while (begin < exec.size())
			{
				size_t end{ exec.find(';', begin) };
				if (end == std::string::npos) { end = exec.size(); }
				std::string line{ exec.substr(begin, end - begin) };
				if (!line.empty())
				{
					const std::u8string u8line{ line.begin(), line.end() };
					(void)console.Execute(u8line.c_str());
				}
				begin = end + 1;
			}
			struct Field { const char* name; float* value; };
			float msOctaves{ static_cast<float>(clouds.settings.msOctaves) };
			float patternRepeat{ static_cast<float>(clouds.weather.patternRepeat) };
			float stepCountZenith{ static_cast<float>(clouds.settings.stepCountZenith) };
			float stepCountHorizon{ static_cast<float>(clouds.settings.stepCountHorizon) };
			const Field fields[]{
				{ "coverageBias", &clouds.weather.coverageBias }, { "coverageScale", &clouds.weather.coverageScale },
				{ "typeBias", &clouds.weather.typeBias }, { "bottomTypeBias", &clouds.weather.bottomTypeBias },
				{ "minHeight01", &clouds.weather.minHeight01 }, { "maxHeight01", &clouds.weather.maxHeight01 },
				{ "heightVariation", &clouds.weather.heightVariation }, { "cirrusCoverage", &clouds.weather.cirrusCoverage },
				{ "noiseScale", &clouds.settings.noiseScale }, { "detailNoiseScale", &clouds.settings.detailNoiseScale }, { "billowyScale", &clouds.settings.billowyScale },
				{ "extinction", &clouds.settings.extinction }, { "phaseForwardG", &clouds.settings.phaseForwardG },
				{ "phaseBackwardG", &clouds.settings.phaseBackwardG }, { "phaseLobeMix", &clouds.settings.phaseLobeMix },
				{ "ambientStrength", &clouds.settings.ambientStrength }, { "ambientOcclusionScale", &clouds.settings.ambientOcclusionScale },
				{ "lightEnergyScale", &clouds.settings.lightEnergyScale }, { "msOctaves", &msOctaves }, { "patternRepeat", &patternRepeat }, { "stepCountZenith", &stepCountZenith }, { "stepCountHorizon", &stepCountHorizon }, { "windSkewKm", &clouds.settings.windSkewKm },
				{ "windRiseRatio", &clouds.settings.windRiseRatio }, { "precipitation", &clouds.weather.precipitation },
				{ "msAttenuation", &clouds.settings.msAttenuation }, { "msContribution", &clouds.settings.msContribution },
				{ "rainAbsorption", &clouds.settings.rainAbsorption }, { "mipDistanceScale", &clouds.settings.mipDistanceScale },
				{ "stepLodScale", &clouds.settings.stepLodScale }, { "layerMinKm", &clouds.settings.layerMinKm },
				{ "layerMaxKm", &clouds.settings.layerMaxKm }, { "ndfExtentKm", &clouds.settings.ndfExtentKm },
				{ "farFilterStrength", &clouds.settings.farFilterStrength }, { "maxMarchKm", &clouds.settings.maxMarchKm },
				{ "msDepthPower", &clouds.settings.msDepthPower }, { "msHeightPower", &clouds.settings.msHeightPower },
				{ "lightMarchKm", &clouds.settings.lightMarchKm }, { "hhfDistanceKm", &clouds.settings.hhfDistanceKm }, { "groundAlbedo", &clouds.settings.groundAlbedo }, { "temporalBlend", &clouds.settings.temporalBlend }, { "windSpeedMps", &clouds.weather.windSpeedMps },
			};
			const std::string set{ OptionOr(u8"cloud-ab-set", "") };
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
			clouds.weather.patternRepeat = static_cast<uint32_t>(patternRepeat);
			clouds.settings.stepCountZenith = static_cast<uint32_t>(stepCountZenith);
			clouds.settings.stepCountHorizon = static_cast<uint32_t>(stepCountHorizon);
		}
		const float yawRad{ Math::DegreesToRadians(std::strtof(OptionOr(u8"cloud-ab-yaw", "0").c_str(), nullptr)) };
		// 既定 64(4x4 更新で各画素を 4 回担当)。解像度の違う設定を比べるときは、担当回数が揃うフレーム数にする。
		const uint32_t convergeFrames{ (std::max)(static_cast<uint32_t>(std::strtoul(OptionOr(u8"cloud-ab-frames", "64").c_str(), nullptr, 10)), 1u) };
		// 露出は Manual に固定する(view へ PostProcessSnapshot を渡す)。r.AutoExposure 0 は結線層の解決(ResolvePostProcess)を
		// 通るときだけ効き、このテストは通らないので、渡さないと自動露出のまま撮ることになる(構成ごとに露出が動き、
		// 明るさ・色の数値を比べられない。2026-11-22 まで実際にそうなっていた)。
		PostProcessSnapshot postProcess{};
		{
			const float compensationEv{ std::strtof(OptionOr(u8"cloud-ab-ev", "0").c_str(), nullptr) };
			ASSERT_TRUE(postProcess.Edit<ExposureParams>([compensationEv](ExposureParams& exposure)
			{
				exposure.mode = ExposureMode::Manual;
				exposure.compensationEV = compensationEv;
			}));
		}
		// 1 フレームあたりのカメラの回転(度)。0 = 静止。撮るのは回っている最中の最後のフレーム。
		const float yawRateRad{ Math::DegreesToRadians(std::strtof(OptionOr(u8"cloud-ab-yawrate", "0").c_str(), nullptr)) };
		// 1 フレームで進める時間(秒)。0 = 時刻固定。風と NDF の進化で雲が動くときの残像を見る。
		const float frameDtSeconds{ std::strtof(OptionOr(u8"cloud-ab-dt", "0").c_str(), nullptr) };
		const float pitchRad{ Math::DegreesToRadians(std::strtof(OptionOr(u8"cloud-ab-pitch", "0").c_str(), nullptr)) };
		// 縦の視野角(度)。既定 60。資料の絵と雲の見かけの大きさを合わせるときに変える。
		const std::string fovOption{ OptionOr(u8"cloud-ab-fov", "60") };
		char* fovEnd{ nullptr };
		const float fovYDeg{ std::strtof(fovOption.c_str(), &fovEnd) };
		ASSERT_TRUE(fovEnd != fovOption.c_str() && *fovEnd == '\0' && fovYDeg > 1.0f && fovYDeg < 179.0f) << "--cloud-ab-fov: 1〜179 の数値で渡す: " << fovOption;
		const float fovYRad{ Math::DegreesToRadians(fovYDeg) };
		scene.GetVolumetricCloudsFeature().SetParameters(clouds);
		rhi::TextureHandle influenceA{};
		rhi::TextureHandle influenceB{};
		const std::string influenceMode{ OptionOr(u8"cloud-ab-influence", "") };
		if (influenceMode == "p35" || influenceMode == "p35mass")
		{
			std::vector<uint8_t> texelsA{};
			std::vector<uint8_t> texelsB{};
			// Top Type は 2022 p23〜25 の発表者ノートの値(積雲 ≈ 0.40 / 層積雲 ≈ 0.35 / 層雲 ≈ 0.10)を既定と比較の基準にする。
			BuildP35Influence(texelsA, texelsB,
				std::strtof(OptionOr(u8"cloud-ab-influence-toptype", "0.40").c_str(), nullptr),
				std::strtof(OptionOr(u8"cloud-ab-influence-bottomtype", "0.25").c_str(), nullptr), influenceMode == "p35mass");
			influenceA = CreateInfluenceTexture(system.GetDevice(), u8"CloudAbInfluenceA", texelsA);
			influenceB = CreateInfluenceTexture(system.GetDevice(), u8"CloudAbInfluenceB", texelsB);
			scene.GetVolumetricCloudsFeature().SetInfluenceNdf(CloudInfluenceNdf{
				.srvA = system.GetDevice().GetSrvIndex(influenceA), .srvB = system.GetDevice().GetSrvIndex(influenceB), .strength = 1.0f });
		}
		// 手元の地図をそのまま読ませる: 512×512 の RGBA8 の生データ(R = 被覆、G = 被覆、B = 種類、A = 雲底)。NDF の 1 タイル全体に貼り、生成した地図を全域で置き換える。
		// 資料の画像から作った地図で式の外の差(地図の中身)を切り分けるための入口。地図のファイルはリポジトリに置かない。
		const std::string influenceFile{ OptionOr(u8"cloud-ab-influence-file", "") };
		if (!influenceFile.empty())
		{
			const size_t byteCount{ static_cast<size_t>(kInfluenceSize) * kInfluenceSize * 4 };
			std::vector<uint8_t> texelsA(byteCount, 0);
			std::ifstream file{ influenceFile, std::ios::binary };
			file.read(reinterpret_cast<char*>(texelsA.data()), static_cast<std::streamsize>(byteCount));
			ASSERT_EQ(static_cast<size_t>(file.gcount()), byteCount) << "--cloud-ab-influence-file: 512x512 RGBA8 の生データが読めない: " << influenceFile;
			std::vector<uint8_t> texelsB(byteCount, 0);
			for (size_t i{ 3 }; i < byteCount; i += 4) { texelsB[i] = 255; } // マスク 1 = 全域を置き換える
			// --cloud-ab-influence-file-b=<path>: B 側(R = 雲頂の高さ、A = マスク)も生データで渡す。Forbidden West の式は雲頂の高さを B から読むので、
			// 同じ地図を両方の式で撮るときに要る(無いと雲頂の高さ 0 = 雲が出ない)。
			const std::string influenceFileB{ OptionOr(u8"cloud-ab-influence-file-b", "") };
			if (!influenceFileB.empty())
			{
				std::ifstream fileB{ influenceFileB, std::ios::binary };
				fileB.read(reinterpret_cast<char*>(texelsB.data()), static_cast<std::streamsize>(byteCount));
				ASSERT_EQ(static_cast<size_t>(fileB.gcount()), byteCount) << "--cloud-ab-influence-file-b: 512x512 RGBA8 の生データが読めない: " << influenceFileB;
			}
			influenceA = CreateInfluenceTexture(system.GetDevice(), u8"CloudAbInfluenceA", texelsA);
			influenceB = CreateInfluenceTexture(system.GetDevice(), u8"CloudAbInfluenceB", texelsB);
			scene.GetVolumetricCloudsFeature().SetInfluenceNdf(CloudInfluenceNdf{
				.srvA = system.GetDevice().GetSrvIndex(influenceA), .srvB = system.GetDevice().GetSrvIndex(influenceB), .strength = 1.0f });
		}
		// 低周波の 3D ノイズを手元のファイルで置き換える: 128^3 の RGBA8 を mip 0〜4(128 / 64 / 32 / 16 / 8)の順に、各 mip は z → y → x の並びで詰めた生データ。
		// 生成器の実出力などを入れて、ノイズの中身の差だけを絵で見るための入口。ファイルはリポジトリに置かない。
		rhi::TextureHandle noiseOverride{};
		const std::string noiseFile{ OptionOr(u8"cloud-ab-noise-file", "") };
		if (!noiseFile.empty())
		{
			constexpr uint32_t kNoiseSize{ 128 };
			constexpr uint32_t kNoiseMips{ 5 };
			rhi::Device& noiseDevice{ system.GetDevice() };
			rhi::TextureCreateDesc desc{};
			desc.width = kNoiseSize;
			desc.height = kNoiseSize;
			desc.depthOrArraySize = static_cast<uint16_t>(kNoiseSize);
			desc.dimension = rhi::TextureDimension::Texture3D;
			desc.format = rhi::TextureFormat::R8G8B8A8_Unorm;
			desc.numMipLevels = static_cast<uint8_t>(kNoiseMips);
			desc.usage = rhi::TextureUsage::ShaderResource | rhi::TextureUsage::CopyDestination;
			desc.debugName = u8"CloudAbNoiseOverride";
			noiseOverride = noiseDevice.CreateTexture(desc);
			std::ifstream file{ noiseFile, std::ios::binary };
			rhi::CommandContext* context{ noiseDevice.AcquireContext(rhi::CommandQueueType::Graphics) };
			context->TextureLayoutBarrier({ .texture = noiseOverride, .before = rhi::PipelineAccess::Undefined, .after = rhi::PipelineAccess::CopyDst });
			std::vector<rhi::BufferHandle> stagings{};
			for (uint32_t mip{ 0 }; mip < kNoiseMips; ++mip)
			{
				const uint32_t size{ kNoiseSize >> mip };
				const size_t byteCount{ static_cast<size_t>(size) * size * size * 4 };
				std::vector<uint8_t> texels(byteCount, 0);
				file.read(reinterpret_cast<char*>(texels.data()), static_cast<std::streamsize>(byteCount));
				ASSERT_EQ(static_cast<size_t>(file.gcount()), byteCount) << "--cloud-ab-noise-file: mip " << mip << " が読めない: " << noiseFile;
				const rhi::TextureUploadLayout layout{ noiseDevice.GetTextureUploadLayout(noiseOverride, mip) };
				const rhi::BufferHandle staging{ noiseDevice.CreateBuffer({ .sizeInBytes = layout.totalBytes,
					.usage = rhi::BufferUsage::CopySrc, .memory = rhi::MemoryAccess::Upload, .debugName = u8"CloudAbNoiseStaging" }) };
				uint8_t* mapped{ static_cast<uint8_t*>(noiseDevice.GetMappedAddress(staging)) };
				for (uint32_t z{ 0 }; z < size; ++z)
				{
					for (uint32_t y{ 0 }; y < size; ++y)
					{
						std::memcpy(mapped + static_cast<size_t>(z) * layout.depthPitchInBytes + static_cast<size_t>(y) * layout.rowPitchInBytes,
							texels.data() + (static_cast<size_t>(z) * size + y) * size * 4, static_cast<size_t>(size) * 4);
					}
				}
				context->CopyBufferToTexture(noiseOverride, mip, 0, staging, 0);
				stagings.push_back(staging);
			}
			context->TextureLayoutBarrier({ .texture = noiseOverride, .before = rhi::PipelineAccess::CopyDst, .after = rhi::PipelineAccess::SrvPixel });
			rhi::CommandContext* contexts[]{ context };
			noiseDevice.WaitCpu(noiseDevice.GetQueue(rhi::CommandQueueType::Graphics).Submit(contexts));
			for (const rhi::BufferHandle staging : stagings) { noiseDevice.DestroyBuffer(staging); }
			scene.GetVolumetricCloudsFeature().SetBaseNoiseOverride(noiseDevice.GetSrvIndex(noiseOverride));
		}
		// 大気の霞(Mie の散乱・消散)の倍率と、霞の層の厚さ(km)。既定 = 大気の既定値のまま。遠景の雲が空へ溶ける度合いを見る。
		SkyAtmosphereParams atmosphere{};
		const float mieScale{ std::strtof(OptionOr(u8"cloud-ab-mie", "1").c_str(), nullptr) };
		for (uint32_t i = 0; i < 3; ++i)
		{
			atmosphere.mieScattering[i] *= mieScale;
			atmosphere.mieExtinction[i] *= mieScale;
		}
		atmosphere.mieScaleHeightKm = std::strtof(OptionOr(u8"cloud-ab-mie-height", "1.2").c_str(), nullptr);
		scene.GetSkyAtmosphereFeature().SetParameters(atmosphere);

		const rhi::BufferHandle readback{ system.GetDevice().CreateBuffer({
			.sizeInBytes = kFrameBytes, .usage = rhi::BufferUsage::CopyDst,
			.memory = rhi::MemoryAccess::Readback, .debugName = u8"CloudAbReadback" }) };

		struct SunCase final
		{
			const char* name;
			Vector3f direction;
		};
		SunCase cases[]{
			{ "sunhigh", Vector3f{ 0.20f, -0.96f, 0.20f } },
			{ "sunlow", Vector3f{ 0.30f, -0.06f, 0.95f } },
			{ "sunmid", Vector3f{ 0.50f, -0.36f, 0.79f } }, // 仰角 約 21 度。FW p57 のような、日の当たる面が暖色・陰が青い午後の光
			{ "sunfront", Vector3f{ -0.30f, -0.77f, -0.56f } }, // 太陽がカメラの前方上(仰角 50 度)。逆光ぎみで縁の明るさと芯の暗さを見る
		};
		// --cloud-ab-sun=x,y,z: 光の進む向き(太陽から地面へ。y が負)。指定すると 4 つ目の光を置き換え、出力名は suncustom になる。
		// 資料の絵と太陽の画面内の位置・仰角を合わせるときに使う。
		const std::string sunOption{ OptionOr(u8"cloud-ab-sun", "") };
		if (!sunOption.empty())
		{
			char* cursor{ nullptr };
			const float sunX{ std::strtof(sunOption.c_str(), &cursor) };
			ASSERT_TRUE(cursor != sunOption.c_str() && *cursor == ',') << "--cloud-ab-sun: x,y,z の形で渡す: " << sunOption;
			const char* const yBegin{ cursor + 1 };
			const float sunY{ std::strtof(yBegin, &cursor) };
			ASSERT_TRUE(cursor != yBegin && *cursor == ',') << "--cloud-ab-sun: x,y,z の形で渡す: " << sunOption;
			const char* const zBegin{ cursor + 1 };
			const float sunZ{ std::strtof(zBegin, &cursor) };
			ASSERT_TRUE(cursor != zBegin && *cursor == '\0') << "--cloud-ab-sun: x,y,z の形で渡す: " << sunOption;
			ASSERT_TRUE(std::isfinite(sunX) && std::isfinite(sunY) && std::isfinite(sunZ)) << "--cloud-ab-sun: 有限の数値で渡す: " << sunOption;
			ASSERT_LT(sunY, 0.0f) << "--cloud-ab-sun: y は負(光は下向き): " << sunOption;
			cases[3] = SunCase{ "suncustom", Vector3f{ sunX, sunY, sunZ } };
		}

		// カメラの高さ(ワールド単位 = m)。雲層の上から真下(--cloud-ab-pitch=-90)を見れば、雲の分布を地図として撮れる。
		const Vector3f cameraWs{ std::strtof(OptionOr(u8"cloud-ab-x", "0").c_str(), nullptr), std::strtof(OptionOr(u8"cloud-ab-height", "2").c_str(), nullptr),
			std::strtof(OptionOr(u8"cloud-ab-z", "-2").c_str(), nullptr) };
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
			Matrix44f prevViewProj{};
			for (uint32_t i = 0; i < convergeFrames; ++i)
			{
				const uint64_t frame{ frameCounter++ };
				const bool capture{ i + 1 == convergeFrames };
				system.GetDevice().BeginFrame();
				system.GetUploads().RetireCompleted();
				system.GetUploads().Flush();

				const Matrix44f cameraToWorld{ Matrix44f::FromScaleRotationTranslation(
					Vector3f{ 1.0f, 1.0f, 1.0f }, Quaternion::FromRotationY(Math::Pi + yawRad + yawRateRad * static_cast<float>(i)) * Quaternion::FromRotationX(pitchRad), cameraWs) };
				RenderView view{};
				view.SetDimensions(kWidth, kHeight);
				view.SetViewTransforms(cameraToWorld.InverseFast(), Matrix44f::PerspectiveInfiniteReverseRh(
					fovYRad, static_cast<float>(kWidth) / static_cast<float>(kHeight), 0.1f));
				view.SetViewId(1);
				view.SetPostProcess(&postProcess);
				view.SetNearPlane(0.1f);
				view.SetTimeSeconds(12.0 + static_cast<double>(i) * static_cast<double>(frameDtSeconds)); // 既定は時刻固定(--cloud-ab-dt 0)
				RenderViewSettings viewSettings{};
				viewSettings.showGrid = false;
				view.SetSettings(viewSettings);
				view.SetFrameIndex(frame);

				PerViewConstants perView{};
				perView.viewProj = view.GetViewProj();
				perView.invViewProj = view.GetViewProj().InverseFast();
				perView.cameraWorldPos = cameraWs;
				// カメラを回す撮影(--cloud-ab-yawrate)では前フレームの行列を渡す(再投影と残像を見る)。
				if (i == 0 || yawRateRad == 0.0f)
				{
					prevViewProj = perView.viewProj;
				}
				perView.prevViewProj = prevViewProj;
				perView.prevInvViewProj = prevViewProj.InverseFast();
				prevViewProj = perView.viewProj;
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
		if (influenceA.IsValid()) { system.GetDevice().DestroyTexture(influenceA); }
		if (influenceB.IsValid()) { system.GetDevice().DestroyTexture(influenceB); }
		if (noiseOverride.IsValid()) { system.GetDevice().DestroyTexture(noiseOverride); }
	}
}
