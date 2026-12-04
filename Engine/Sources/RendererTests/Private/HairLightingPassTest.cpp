#include "Hair/HairLightingPass.h"
#include "Translucency/TranslucentPass.h"
#include <ZnRenderCore/RenderGraph/RenderGraph.h>
#include <ZnRenderCore/RenderGraph/RenderGraphPool.h>
#include <ZnRenderCore/RenderGraph/RenderGraphRegistry.h>
#include <ZnRenderCore/RenderView.h>
#include <ZnRenderer/DirectionalLightFeature.h>
#include <ZnRenderer/GpuLight.h>
#include <ZnRenderer/PointLightFeature.h>
#include <ZnRenderer/PsoCache.h>
#include <ZnRenderer/RenderSystem.h>
#include <ZnRenderer/ShaderLibrary.h>
#include <ZnRenderer/SpotLightFeature.h>
#include <ZnRhi/Rhi.h>
#include <ZnCore/Math/Matrix44.h>
#include <ZnCore/Math/MathUtility.h>
#include <ZnCore/Math/Vector4.h>
#include <ZnCore/Strings/String.h>
#include <Passes/HairLighting.CsHairLighting.g.h>
#include <gtest/gtest.h>
#include <algorithm>
#include <array>
#include <cmath>
#include <cstdint>
#include <cstring>
#include <memory>
#include <vector>

// 髪の頂点ごとの照明(Passes/HairLighting.slang)の GPU 検証: 点ごとの色が、CPU で求めた
// 「髪の BSDF(接線・光の向き・視線)× 光の放射照度」と一致すること(平行光・ポイントライト・両方の和)。
// 光の入射(向き・距離減衰)は遅延 / 半透明と同じ部品を通る。
namespace zen::test
{
	namespace
	{
		constexpr uint32_t kSize{ 128 };
		constexpr float kNear{ 0.1f };
		constexpr float kBoundsMin{ -1.0f };
		constexpr float kBoundsMax{ 1.0f };
		using PerViewConstants = generated::targets::windows_dx12::gViewParamsCB;

		using Vec3 = std::array<double, 3>;
		[[nodiscard]] Vec3 Sub(const Vec3& a, const Vec3& b) { return { a[0] - b[0], a[1] - b[1], a[2] - b[2] }; }
		[[nodiscard]] Vec3 Scale(const Vec3& a, const double s) { return { a[0] * s, a[1] * s, a[2] * s }; }
		[[nodiscard]] double Dot(const Vec3& a, const Vec3& b) { return a[0] * b[0] + a[1] * b[1] + a[2] * b[2]; }
		[[nodiscard]] Vec3 Normalize(const Vec3& a) { return Scale(a, 1.0 / std::sqrt(Dot(a, a))); }

		[[nodiscard]] uint16_t Quantize(const float value)
		{
			return static_cast<uint16_t>(std::lround((value - kBoundsMin) / (kBoundsMax - kBoundsMin) * 65535.0f));
		}
		[[nodiscard]] double Dequantize(const uint16_t value)
		{
			return kBoundsMin + static_cast<double>(value) / 65535.0 * (kBoundsMax - kBoundsMin);
		}
		[[nodiscard]] HairPackedPoint MakePoint(const float x, const float y, const float z)
		{
			HairPackedPoint p{};
			p.x = Quantize(x);
			p.y = Quantize(y);
			p.z = Quantize(z);
			p.radius = 255;
			return p;
		}

		// ---- CPU の参照: ZnShaders/Shading/Hair.slang と同じ式(倍精度)。----
		[[nodiscard]] double Fresnel(const double cosTheta)
		{
			constexpr double kF0{ 0.04652 };
			const double m{ 1.0 - std::clamp(cosTheta, 0.0, 1.0) };
			return kF0 + (1.0 - kF0) * m * m * m * m * m;
		}
		[[nodiscard]] double Longitudinal(const double sinSum, const double shift, const double width)
		{
			const double x{ sinSum - shift };
			return std::exp(-0.5 * x * x / (width * width)) / (std::sqrt(static_cast<double>(Math::TwoPi)) * width);
		}
		[[nodiscard]] Vec3 HairBsdfCpu(const Vec3& baseColor, const double roughness, const Vec3& T, const Vec3& L, const Vec3& V)
		{
			constexpr double kShift{ 0.035 };
			const double sinL{ std::clamp(Dot(T, L), -1.0, 1.0) };
			const double sinV{ std::clamp(Dot(T, V), -1.0, 1.0) };
			const double cosD{ std::cos(0.5 * std::abs(std::asin(sinV) - std::asin(sinL))) };
			const Vec3 lp{ Sub(L, Scale(T, sinL)) };
			const Vec3 vp{ Sub(V, Scale(T, sinV)) };
			const double cosPhi{ std::clamp(Dot(lp, vp) / std::sqrt((std::max)(Dot(lp, lp) * Dot(vp, vp), 1e-8)), -1.0, 1.0) };
			const double cosHalfPhi{ std::sqrt(std::clamp(0.5 + 0.5 * cosPhi, 0.0, 1.0)) };
			const double clamped{ std::clamp(roughness, 0.08, 1.0) };
			const double width{ clamped * clamped };
			const double sinSum{ sinL + sinV };

			const double r{ Longitudinal(sinSum, -2.0 * kShift, width) * 0.25 * cosHalfPhi
				* Fresnel(std::sqrt(std::clamp(0.5 + 0.5 * Dot(V, L), 0.0, 1.0))) };

			const double etaPrime{ 1.19 / cosD + 0.36 * cosD };
			const double a{ 1.0 / etaPrime };
			const double h{ cosHalfPhi * (1.0 + a * (0.6 - 0.8 * cosPhi)) };
			const double fTt{ Fresnel(cosD * std::sqrt(std::clamp(1.0 - h * h, 0.0, 1.0))) };
			const double ttScalar{ Longitudinal(sinSum, kShift, width * 0.5) * std::exp(-3.65 * cosPhi - 3.98) * (1.0 - fTt) * (1.0 - fTt) };
			const double ttExponent{ 0.5 * std::sqrt(std::clamp(1.0 - h * h * a * a, 0.0, 1.0)) / (std::max)(cosD, 1e-3) };

			const double fTrt{ Fresnel(cosD * 0.5) };
			const double trtScalar{ Longitudinal(sinSum, 4.0 * kShift, width * 2.0) * std::exp(17.0 * cosPhi - 16.78)
				* (1.0 - fTrt) * (1.0 - fTrt) * fTrt };
			const double trtExponent{ 0.8 / (std::max)(cosD, 1e-3) };

			Vec3 result{};
			for (size_t c{ 0 }; c < 3; ++c)
			{
				const double color{ (std::max)(baseColor[c], 1e-4) };
				result[c] = r + std::pow(color, ttExponent) * ttScalar + std::pow(color, trtExponent) * trtScalar;
			}
			return result;
		}

		class HairLightingPassTest : public ::testing::Test
		{
		protected:
			void SetUp() override
			{
				_device = rhi::CreateDevice(rhi::DeviceDesc{ .validationLevel = rhi::ValidationLevel::DebugLayer,
					.rootSignature = zen::MakeGlobalRootSignatureDesc() });
				if (!_device)
				{
					GTEST_SKIP() << "RHI デバイスを生成できません。";
				}
				_device->ClearValidationMessages();
				_pool = std::make_unique<RenderGraphResourcePool>(*_device);
				_shaders = std::make_unique<ShaderLibrary>();
				_psoCache = std::make_unique<PsoCache>(*_device);
				_pass = std::make_unique<HairLightingPass>(*_device, *_shaders, *_psoCache);
				_directionalLights = std::make_unique<DirectionalLightFeature>(*_device);
				_pointLights = std::make_unique<PointLightFeature>(*_device);
				_spotLights = std::make_unique<SpotLightFeature>(*_device);
			}

			void TearDown() override
			{
				if (!_device)
				{
					return;
				}
				_device->WaitIdle();
				_pass.reset();
				_directionalLights.reset();
				_pointLights.reset();
				_spotLights.reset();
				for (const rhi::BufferHandle buffer : _buffers) { _device->DestroyBuffer(buffer); }
				_psoCache.reset();
				for (const String& message : _device->DrainValidationMessages())
				{
					const char* text{ AsChar(message.c_str()) };
					if (std::strstr(text, "WARNING") != nullptr) { continue; }
					ADD_FAILURE() << text;
				}
			}

			[[nodiscard]] rhi::BufferHandle Upload(const void* data, const size_t bytes)
			{
				const rhi::BufferHandle buffer{ _device->CreateBuffer({ .sizeInBytes = bytes,
					.usage = rhi::BufferUsage::ShaderResource | rhi::BufferUsage::CopyDst,
					.memory = rhi::MemoryAccess::GpuOnly, .debugName = u8"HairLightingTestBuffer" }) };
				_buffers.push_back(buffer);
				const rhi::BufferHandle staging{ _device->CreateBuffer({ .sizeInBytes = bytes,
					.usage = rhi::BufferUsage::CopySrc, .memory = rhi::MemoryAccess::Upload, .debugName = u8"HairLightingTestStaging" }) };
				std::memcpy(_device->GetMappedAddress(staging), data, bytes);
				rhi::CommandContext* context{ _device->AcquireContext(rhi::CommandQueueType::Graphics) };
				context->CopyBuffer(buffer, 0, staging, 0, bytes);
				context->Barrier(rhi::PipelineAccess::CopyDst, rhi::PipelineAccess::SrvCompute);
				rhi::CommandContext* contexts[]{ context };
				_device->WaitCpu(_device->GetQueue(rhi::CommandQueueType::Graphics).Submit(contexts));
				_device->DestroyBuffer(staging);
				return buffer;
			}

			/** 1 ストランドを照らして、点ごとの色(rgb)を読み戻す。グルーム → ワールドは平行移動。 */
			[[nodiscard]] std::vector<Vec3> Run(const std::vector<HairPackedPoint>& points, const float translation[3],
				const HairShadingParams& shading)
			{
				HairStrandGpu strand{};
				strand.packed = HairStrandGpu::Pack(static_cast<uint32_t>(points.size()), 0);
				const HairClusterBoundsGpu cluster{ { kBoundsMin, kBoundsMin, kBoundsMin }, { kBoundsMax, kBoundsMax, kBoundsMax } };
				const rhi::BufferHandle pointBuffer{ Upload(points.data(), points.size() * sizeof(HairPackedPoint)) };
				const rhi::BufferHandle strandBuffer{ Upload(&strand, sizeof(strand)) };
				const rhi::BufferHandle clusterBuffer{ Upload(&cluster, sizeof(cluster)) };
				const uint64_t colorBytes{ static_cast<uint64_t>(points.size()) * 16 };
				const rhi::BufferHandle readback{ _device->CreateBuffer({ .sizeInBytes = colorBytes,
					.usage = rhi::BufferUsage::CopyDst, .memory = rhi::MemoryAccess::Readback, .debugName = u8"HairLightingTestReadback" }) };

				_device->BeginFrame();
				{
					RenderGraph graph{ *_device, *_pool };
					RenderView view{};
					view.SetDimensions(kSize, kSize);
					view.SetNearPlane(kNear);
					view.SetViewTransforms(Matrix44f::Identity, Matrix44f::PerspectiveInfiniteReverseRh(1.0471976f, 1.0f, kNear));
					// b1(PerView)。太陽の影の距離フェードが視点位置を読む(このテストは影なしだが、束縛は要る)。
					PerViewConstants perView{};
					perView.viewProj = view.GetViewProj();
					perView.cameraWorldPos = Vector3f{ 0.0f, 0.0f, 0.0f };
					const rhi::TransientAllocation viewConstants{ _device->AllocateTransient(sizeof(PerViewConstants), 256) };
					std::memcpy(viewConstants.cpuAddress, &perView, sizeof(PerViewConstants));
					view.SetViewConstants(viewConstants.gpuAddress);

					const auto import = [&](const char8_t* name, const rhi::BufferHandle buffer)
					{
						return graph.ImportBuffer(name, buffer, _device->GetBufferDesc(buffer),
							rhi::PipelineAccess::SrvCompute, rhi::PipelineAccess::SrvCompute);
					};
					HairProjectInputs groom{};
					groom.points = import(u8"HairLightingTestPoints", pointBuffer);
					groom.strands = import(u8"HairLightingTestStrands", strandBuffer);
					groom.clusters = import(u8"HairLightingTestClusters", clusterBuffer);
					groom.strandCount = 1;
					groom.pointCount = static_cast<uint32_t>(points.size());
					groom.segmentCount = static_cast<uint32_t>(points.size()) - 1;
					groom.localToWorld = Matrix44f::FromColumns(Vector4f{ 1.0f, 0.0f, 0.0f, 0.0f }, Vector4f{ 0.0f, 1.0f, 0.0f, 0.0f },
						Vector4f{ 0.0f, 0.0f, 1.0f, 0.0f }, Vector4f{ translation[0], translation[1], translation[2], 1.0f });

					// 照明資源: ライトだけ(影・クラスタ・雲影・環境光は無し)。
					TranslucentLightingInputs lighting{};
					lighting.directionalLights = _directionalLights.get();
					lighting.pointLights = _pointLights.get();
					lighting.spotLights = _spotLights.get();
					const RGBufferHandle colors{ _pass->AddPass(graph, view, groom, lighting, shading) };

					const RGBufferHandle readbackHandle{ graph.ImportBuffer(u8"HairLightingTestReadback", readback,
						rhi::BufferDesc{ .sizeInBytes = colorBytes, .usage = rhi::BufferUsage::CopyDst, .memory = rhi::MemoryAccess::Readback },
						rhi::PipelineAccess::CopyDst, rhi::PipelineAccess::CopyDst) };
					struct CopyData
					{
						RGBufferReadAccess colors{};
					};
					graph.AddComputePass<CopyData>(u8"HairLightingTestReadbackCopy",
						[&](ComputePassBuilder& builder, CopyData& data)
						{
							data.colors = builder.Read(colors, rhi::PipelineAccess::CopySrc);
							(void)builder.Write(readbackHandle, rhi::PipelineAccess::CopyDst);
						},
						[readback, colorBytes](const RenderGraphRegistry& registry, const CopyData& data, rhi::CommandContext& ctx)
						{
							ctx.CopyBuffer(readback, 0, registry.GetBuffer(data.colors), 0, colorBytes);
						});
					graph.Compile();
					_device->WaitCpu(graph.Execute());
				}
				_device->EndFrame();
				_device->WaitIdle();

				std::vector<Vec3> result(points.size());
				const float* mapped{ static_cast<const float*>(_device->GetMappedAddress(readback)) };
				for (size_t i{ 0 }; i < points.size(); ++i)
				{
					result[i] = { mapped[i * 4 + 0], mapped[i * 4 + 1], mapped[i * 4 + 2] };
				}
				_device->DestroyBuffer(readback);
				return result;
			}

			/** CPU の参照: 点のワールド位置と接線(GPU と同じ規則: 内側は前後の差、端は片側の差)。 */
			static void WorldPointsAndTangents(const std::vector<HairPackedPoint>& points, const float translation[3],
				std::vector<Vec3>& outPositions, std::vector<Vec3>& outTangents)
			{
				outPositions.resize(points.size());
				for (size_t i{ 0 }; i < points.size(); ++i)
				{
					outPositions[i] = { Dequantize(points[i].x) + translation[0], Dequantize(points[i].y) + translation[1],
						Dequantize(points[i].z) + translation[2] };
				}
				outTangents.resize(points.size());
				for (size_t i{ 0 }; i < points.size(); ++i)
				{
					const size_t previous{ i == 0 ? 0 : i - 1 };
					const size_t next{ i + 1 < points.size() ? i + 1 : i };
					outTangents[i] = Normalize(Sub(outPositions[next], outPositions[previous]));
				}
			}

			static void ExpectColors(const std::vector<Vec3>& actual, const std::vector<Vec3>& expected)
			{
				ASSERT_EQ(actual.size(), expected.size());
				double brightest{ 0.0 };
				for (size_t i{ 0 }; i < actual.size(); ++i)
				{
					for (size_t c{ 0 }; c < 3; ++c)
					{
						EXPECT_NEAR(actual[i][c], expected[i][c], std::abs(expected[i][c]) * 5.0e-3 + 1.0e-5) << "点 " << i << " チャネル " << c;
						brightest = (std::max)(brightest, expected[i][c]);
					}
				}
				EXPECT_GT(brightest, 1.0e-3) << "前提: 光が当たっている";
			}

			std::unique_ptr<rhi::Device> _device{};
			std::unique_ptr<RenderGraphResourcePool> _pool{};
			std::unique_ptr<ShaderLibrary> _shaders{};
			std::unique_ptr<PsoCache> _psoCache{};
			std::unique_ptr<HairLightingPass> _pass{};
			std::unique_ptr<DirectionalLightFeature> _directionalLights{};
			std::unique_ptr<PointLightFeature> _pointLights{};
			std::unique_ptr<SpotLightFeature> _spotLights{};
			std::vector<rhi::BufferHandle> _buffers{};
		};

		const std::vector<HairPackedPoint> kStrand{
			MakePoint(-0.6f, 0.5f, 0.1f), MakePoint(-0.2f, 0.3f, 0.2f), MakePoint(0.1f, -0.1f, 0.0f),
			MakePoint(0.3f, -0.5f, -0.3f), MakePoint(0.35f, -0.8f, -0.4f),
		};
		const float kTranslation[3]{ 0.2f, -0.1f, -4.0f };
	}

	/** 平行光: 点ごとの色 = BSDF(接線, 光の向き, 視線)× 色 × 強さ。順光と逆光の 2 灯(逆光は透過 TT が主)。 */
	TEST_F(HairLightingPassTest, DirectionalLightsMatchTheCpuBsdf)
	{
		HairShadingParams shading{};
		shading.baseColor = Vector3f{ 0.7f, 0.45f, 0.25f };
		shading.roughness = 0.45f;

		GpuDirectionalLight front{};
		front.color[0] = 1.0f; front.color[1] = 0.9f; front.color[2] = 0.8f;
		front.intensity = 3.0f;
		front.direction[0] = 0.3f; front.direction[1] = -0.5f; front.direction[2] = -0.81240384f; // 手前から奥へ
		GpuDirectionalLight back{};
		back.color[0] = 0.6f; back.color[1] = 0.8f; back.color[2] = 1.0f;
		back.intensity = 5.0f;
		back.direction[0] = -0.2f; back.direction[1] = -0.3f; back.direction[2] = 0.93273791f; // 奥から手前へ(逆光)
		(void)_directionalLights->AcquireLight(front, false);
		(void)_directionalLights->AcquireLight(back, false);

		const std::vector<Vec3> actual{ Run(kStrand, kTranslation, shading) };

		std::vector<Vec3> positions{};
		std::vector<Vec3> tangents{};
		WorldPointsAndTangents(kStrand, kTranslation, positions, tangents);
		const Vec3 baseColor{ 0.7, 0.45, 0.25 };
		std::vector<Vec3> expected(kStrand.size());
		for (size_t i{ 0 }; i < kStrand.size(); ++i)
		{
			const Vec3 V{ Normalize(Scale(positions[i], -1.0)) }; // 視点は原点
			expected[i] = { 0.0, 0.0, 0.0 };
			for (const GpuDirectionalLight* light : { &front, &back })
			{
				const Vec3 L{ Normalize({ -light->direction[0], -light->direction[1], -light->direction[2] }) };
				const Vec3 s{ HairBsdfCpu(baseColor, shading.roughness, tangents[i], L, V) };
				for (size_t c{ 0 }; c < 3; ++c)
				{
					expected[i][c] += s[c] * light->color[c] * light->intensity;
				}
			}
		}
		ExpectColors(actual, expected);
	}

	/** ポイントライト: 光の向きは点ごとに違い、放射照度は距離の逆二乗 × 減衰半径の窓(面の照明と同じ式)。 */
	TEST_F(HairLightingPassTest, PointLightUsesPerPointDirectionAndSharedAttenuation)
	{
		HairShadingParams shading{};
		shading.baseColor = Vector3f{ 0.9f, 0.8f, 0.6f };
		shading.roughness = 0.6f;

		GpuPointLight light{};
		light.color[0] = 1.0f; light.color[1] = 0.7f; light.color[2] = 0.4f;
		light.intensity = 30.0f;
		light.position[0] = 0.8f; light.position[1] = 0.6f; light.position[2] = -5.5f; // ストランドの奥(逆光寄り)
		light.radius = 6.0f;
		(void)_pointLights->AcquireLight(light, false);

		const std::vector<Vec3> actual{ Run(kStrand, kTranslation, shading) };

		std::vector<Vec3> positions{};
		std::vector<Vec3> tangents{};
		WorldPointsAndTangents(kStrand, kTranslation, positions, tangents);
		const Vec3 lightPosition{ light.position[0], light.position[1], light.position[2] };
		std::vector<Vec3> expected(kStrand.size());
		for (size_t i{ 0 }; i < kStrand.size(); ++i)
		{
			const Vec3 V{ Normalize(Scale(positions[i], -1.0)) };
			const Vec3 toLight{ Sub(lightPosition, positions[i]) };
			const double distance{ std::sqrt(Dot(toLight, toLight)) };
			const double window{ std::clamp(1.0 - std::pow(distance / light.radius, 4.0), 0.0, 1.0) };
			const double attenuation{ window * window / (std::max)(distance * distance, 1e-4) };
			const Vec3 s{ HairBsdfCpu({ 0.9, 0.8, 0.6 }, shading.roughness, tangents[i], Normalize(toLight), V) };
			for (size_t c{ 0 }; c < 3; ++c)
			{
				expected[i][c] = s[c] * light.color[c] * light.intensity * attenuation;
			}
		}
		ExpectColors(actual, expected);
	}

	/** ライトが無ければ色は 0(未初期化の値を残さない)。 */
	TEST_F(HairLightingPassTest, NoLightsWriteBlack)
	{
		const std::vector<Vec3> actual{ Run(kStrand, kTranslation, HairShadingParams{}) };
		for (const Vec3& color : actual)
		{
			EXPECT_EQ(color[0], 0.0);
			EXPECT_EQ(color[1], 0.0);
			EXPECT_EQ(color[2], 0.0);
		}
	}
}
