#include <ZnRenderer/PsoCache.h>
#include <ZnRenderer/ShaderLibrary.h>
#include <ZnRenderer/ReflectionProbeFeature.h> // GpuReflectionProbe(96B。SceneLighting.ReflectionProbeRecord と一致)
#include <ZnRenderCore/PassConstants.h>
#include <ZnRenderCore/RenderGraph/RenderGraph.h>
#include <ZnRenderCore/RenderGraph/RenderGraphPool.h>
#include <ZnRenderCore/RenderGraph/RenderGraphRegistry.h>
#include <ZnRenderCore/ShaderConstantSlot.h> // MakeGlobalRootSignatureDesc
#include <ZnRhi/Rhi.h>
#include <ZnCore/Math/MathUtility.h>
#include <ZnCore/Math/Vector4.h>
#include <ZnCore/Strings/String.h>
#include <Passes/ReflectionProbeTest.CsReflectionProbeTestEvaluate.g.h>
#include <gtest/gtest.h>
#include "TestImageAnalysis.h"
#include "TestUniformCube.h"
#include <algorithm>
#include <array>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <memory>
#include <vector>

// 反射プローブの合成(SceneLighting.EvaluateAmbientIbl)の関数単体テスト。プローブレコード・一様なキューブ・一様な SH を
// 手で置き、標本(位置・法線・反射方向・粗さ・GI の重み・空可視率)の並びを compute で評価する(キャプチャもシーンも使わない)。
//   1. 敵対的な掃引(面ちょうど・角・軸平行の反射・粗さ 0/1 …)で NaN / Inf / 負値が出ない
//   2. 値: 内側 = プローブ、外側 = 空、入れ子 = 小さい方、GI ボリュームの効いている分は拡散を上書きしない、空可視率は空だけに掛かる
//   3. 影響の境界(フェード)を横切る走査線に段・逆転・傾きの折れ(マッハバンド)が無い
namespace zen::test
{
	namespace
	{
		using Constants = generated::targets::windows_dx12::gReflectionProbeTestCB;

		struct Sample final
		{
			float position[3];
			float roughness;
			float normal[3];
			float giVolumeWeight;
			float reflection[3];
			float skyVisibility;
		};
		static_assert(sizeof(Sample) == 48);

		struct Result final
		{
			float irradiance[4];
			float specular[4];
		};
		static_assert(sizeof(Result) == 32);

		/** 箱(軸平行・回転)/ 球のプローブ。値は一様なキューブ(鏡面)と一様な SH(拡散)で与える。 */
		struct ProbeSpec final
		{
			bool box{ true };
			float center[3]{ 0.0f, 0.0f, 0.0f };
			float halfExtents[3]{ 1.0f, 1.0f, 1.0f }; // 箱
			float radius{ 1.0f };                       // 球
			float transition{ 1.0f };                   // 境界からのフェード幅(m)
			float yawRadians{ 0.0f };                   // 箱の Y 軸回り回転
			float specular{ 1.0f };                     // キューブの放射輝度
			float irradiance{ 1.0f };                   // SH の放射照度(一様)
		};

		enum class HarnessInit : uint8_t
		{
			Ok,
			NoDevice,       // RHI デバイスが作れない(GPU の無い環境。SKIP)
			PipelineFailed, // デバイスはあるが PSO が作れない(シェーダの欠落・不正 = 失敗。SKIP にしない)
		};

		class ReflectionProbeHarness final
		{
		public:
			[[nodiscard]] HarnessInit Init()
			{
				_device = rhi::CreateDevice(rhi::DeviceDesc{ .validationLevel = rhi::ValidationLevel::Full,
					.rootSignature = zen::MakeGlobalRootSignatureDesc() });
				if (!_device)
				{
					return HarnessInit::NoDevice;
				}
				_device->ClearValidationMessages();
				_pool = std::make_unique<RenderGraphResourcePool>(*_device);
				_shaders = std::make_unique<ShaderLibrary>();
				_psoCache = std::make_unique<PsoCache>(*_device);
				rhi::ComputePipelineDesc desc{};
				desc.computeShader = _shaders->GetBytecode("Passes.ReflectionProbeTest", "CsReflectionProbeTestEvaluate");
				desc.debugName = u8"ReflectionProbeTestEvaluate";
				_pipeline = _psoCache->GetOrCreate(desc);
				return _pipeline.IsValid() ? HarnessInit::Ok : HarnessInit::PipelineFailed;
			}

			~ReflectionProbeHarness()
			{
				if (!_device)
				{
					return;
				}
				_device->WaitIdle();
				for (const rhi::BufferHandle buffer : _buffers) { _device->DestroyBuffer(buffer); }
				for (const rhi::TextureHandle texture : _textures) { _device->DestroyTexture(texture); }
				_psoCache.reset();
				_pool.reset();
			}

			/** 検証層のエラー(WARNING 以外)を集める。 */
			[[nodiscard]] std::vector<String> ValidationErrors()
			{
				std::vector<String> errors{};
				for (const String& message : _device->DrainValidationMessages())
				{
					if (std::strstr(AsChar(message.c_str()), "WARNING") == nullptr) { errors.push_back(message); }
				}
				return errors;
			}

			/** probes(サイズの大きい順 = 合成の順)を置いて samples を評価する。 */
			[[nodiscard]] std::vector<Result> Evaluate(const std::vector<ProbeSpec>& probes, const std::vector<Sample>& samples,
				const float skyIrradiance, const float skySpecular)
			{
				_device->BeginFrame();
				std::vector<GpuReflectionProbe> records{};
				for (const ProbeSpec& spec : probes)
				{
					GpuReflectionProbe r{};
					std::memcpy(r.position, spec.center, sizeof(r.position));
					r.invTransition = 1.0f / (std::max)(spec.transition, 0.01f); // ReflectionProbeFeature と同じ下限(1cm)
					std::memcpy(r.boxHalfExtents, spec.halfExtents, sizeof(r.boxHalfExtents));
					r.shapeAndMips = (spec.box ? 1u : 0u) | (1u << 8); // mip 1 枚(一様なキューブ)
					const float c{ std::cos(spec.yawRadians) };
					const float s{ std::sin(spec.yawRadians) };
					r.basisRight[0] = c;  r.basisRight[1] = 0.0f;  r.basisRight[2] = -s;
					r.basisUp[0] = 0.0f;  r.basisUp[1] = 1.0f;     r.basisUp[2] = 0.0f;
					r.basisForward[0] = s; r.basisForward[1] = 0.0f; r.basisForward[2] = c;
					r.influenceRadius = spec.radius;
					r.prefilteredCubeSrv = CreateUniformCubeSrv(*_device, spec.specular, _textures);
					r.shSrv = CreateUniformShSrv(spec.irradiance);
					r.brightness = 1.0f;
					records.push_back(r);
				}
				_device->EndFrame();

				const uint32_t count{ static_cast<uint32_t>(samples.size()) };
				Constants constants{};
				SetInvalidLightingIndices(constants);
				constants.lighting.reflectionProbeBufferIndex = records.empty() ? rhi::InvalidBindlessIndex
					: UploadRaw(records.data(), records.size() * sizeof(GpuReflectionProbe), u8"ReflectionProbeTestRecords");
				constants.lighting.reflectionProbeCount = static_cast<uint32_t>(records.size());
				constants.samplesSrv = UploadRaw(samples.data(), samples.size() * sizeof(Sample), u8"ReflectionProbeTestSamples");
				constants.count = count;
				constants.skyIrradiance = Vector4f{ skyIrradiance, skyIrradiance, skyIrradiance, 0.0f };
				constants.skySpecular = Vector4f{ skySpecular, skySpecular, skySpecular, 0.0f };

				const uint32_t bytes{ count * static_cast<uint32_t>(sizeof(Result)) };
				const rhi::BufferDesc resultDesc{ .sizeInBytes = bytes, .usage = rhi::BufferUsage::UnorderedAccess | rhi::BufferUsage::CopySrc,
					.memory = rhi::MemoryAccess::GpuOnly, .debugName = u8"ReflectionProbeTestResult" };
				const rhi::BufferHandle resultBuffer{ _device->CreateBuffer(resultDesc) };
				const rhi::BufferDesc readbackDesc{ .sizeInBytes = bytes, .usage = rhi::BufferUsage::CopyDst,
					.memory = rhi::MemoryAccess::Readback, .debugName = u8"ReflectionProbeTestReadback" };
				const rhi::BufferHandle readback{ _device->CreateBuffer(readbackDesc) };
				_buffers.push_back(resultBuffer);
				_buffers.push_back(readback);

				_device->BeginFrame();
				{
					RenderGraph graph{ *_device, *_pool };
					const RGBufferHandle result{ graph.ImportBuffer(u8"ReflectionProbeTestResult", resultBuffer, resultDesc,
						rhi::PipelineAccess::UavCompute, rhi::PipelineAccess::UavCompute) };
					const RGBufferHandle readbackHandle{ graph.ImportBuffer(u8"ReflectionProbeTestReadback", readback, readbackDesc,
						rhi::PipelineAccess::CopyDst, rhi::PipelineAccess::CopyDst) };
					rhi::Device* const device{ _device.get() };
					const rhi::PipelineHandle pipeline{ _pipeline };
					struct EvalData final { RGBufferWriteAccess result{}; };
					(void)graph.AddComputePass<EvalData>(u8"ReflectionProbeTestEvaluate",
						[&](ComputePassBuilder& builder, EvalData& data)
						{
							data.result = builder.Write(result, rhi::PipelineAccess::UavCompute);
						},
						[device, pipeline, constants, count](const RenderGraphRegistry& registry, const EvalData& data, rhi::CommandContext& ctx) mutable
						{
							constants.resultUav = registry.GetUavIndex(data.result);
							ctx.SetPipeline(pipeline);
							UploadPassConstants(*device, ctx, constants);
							ctx.Dispatch((count + 63u) / 64u, 1, 1);
						});
					struct CopyData final { RGBufferReadAccess src{}; };
					(void)graph.AddComputePass<CopyData>(u8"ReflectionProbeTestCopy",
						[&](ComputePassBuilder& builder, CopyData& data)
						{
							data.src = builder.Read(result, rhi::PipelineAccess::CopySrc);
							(void)builder.Write(readbackHandle, rhi::PipelineAccess::CopyDst);
						},
						[readback, bytes](const RenderGraphRegistry& registry, const CopyData& data, rhi::CommandContext& ctx)
						{
							ctx.CopyBuffer(readback, 0, registry.GetBuffer(data.src), 0, bytes);
						});
					graph.Compile();
					_device->WaitCpu(graph.Execute());
				}
				_device->EndFrame();

				std::vector<Result> results(count);
				std::memcpy(results.data(), _device->GetMappedAddress(readback), bytes);
				return results;
			}

		private:
			static void SetInvalidLightingIndices(Constants& constants)
			{
				auto& l{ constants.lighting };
				l.reflectionProbeBufferIndex = rhi::InvalidBindlessIndex;
				l.clusterProbeCountIndex = rhi::InvalidBindlessIndex;
				l.clusterProbeIndicesIndex = rhi::InvalidBindlessIndex;
				l.skyIrradianceShIndex = rhi::InvalidBindlessIndex;
				l.prefilteredEnvIndex = rhi::InvalidBindlessIndex;
				l.envBrdfLutIndex = rhi::InvalidBindlessIndex;
				l.probeIndexGridIndex = rhi::InvalidBindlessIndex;
				l.probeBrickMetaIndex = rhi::InvalidBindlessIndex;
				l.probePoolIndex = rhi::InvalidBindlessIndex;
				l.ssrReflectionIndex = rhi::InvalidBindlessIndex;
			}

			/** 一様な放射照度 E の SH9(float4 × 9。cosine 畳み込み+1/π 込みの契約 = L0 だけ E / Y0)。 */
			[[nodiscard]] uint32_t CreateUniformShSrv(const float irradiance)
			{
				constexpr float kY0{ 0.282095f };
				float coefficients[9 * 4]{};
				coefficients[0] = irradiance / kY0;
				coefficients[1] = irradiance / kY0;
				coefficients[2] = irradiance / kY0;
				return UploadRaw(coefficients, sizeof(coefficients), u8"ReflectionProbeTestSh");
			}

			[[nodiscard]] uint32_t UploadRaw(const void* data, const size_t bytes, const char8_t* name)
			{
				const rhi::BufferHandle buffer{ _device->CreateBuffer({ .sizeInBytes = static_cast<uint32_t>(bytes),
					.usage = rhi::BufferUsage::ShaderResource, .memory = rhi::MemoryAccess::Upload, .debugName = name }) };
				std::memcpy(_device->GetMappedAddress(buffer), data, bytes);
				_buffers.push_back(buffer);
				return _device->GetSrvIndex(buffer);
			}

			std::unique_ptr<rhi::Device> _device{};
			std::unique_ptr<RenderGraphResourcePool> _pool{};
			std::unique_ptr<ShaderLibrary> _shaders{};
			std::unique_ptr<PsoCache> _psoCache{};
			rhi::PipelineHandle _pipeline{};
			std::vector<rhi::BufferHandle> _buffers{};
			std::vector<rhi::TextureHandle> _textures{};
		};

		[[nodiscard]] Sample MakeSample(const float px, const float py, const float pz, const float rx, const float ry, const float rz,
			const float roughness = 0.5f, const float giVolumeWeight = 0.0f, const float skyVisibility = 1.0f)
		{
			Sample s{};
			s.position[0] = px; s.position[1] = py; s.position[2] = pz;
			s.roughness = roughness;
			const float len{ std::sqrt(rx * rx + ry * ry + rz * rz) };
			s.reflection[0] = rx / len; s.reflection[1] = ry / len; s.reflection[2] = rz / len;
			s.normal[0] = s.reflection[0]; s.normal[1] = s.reflection[1]; s.normal[2] = s.reflection[2];
			s.giVolumeWeight = giVolumeWeight;
			s.skyVisibility = skyVisibility;
			return s;
		}

		/** 合成の順(サイズの大きい順)に並べた検証用のプローブ群。 */
		[[nodiscard]] std::vector<ProbeSpec> MakeProbeSet()
		{
			std::vector<ProbeSpec> probes{};
			ProbeSpec big{};
			big.halfExtents[0] = 4.0f; big.halfExtents[1] = 3.0f; big.halfExtents[2] = 4.0f;
			big.specular = 1.0f;
			big.irradiance = 0.5f;
			probes.push_back(big);
			ProbeSpec sphere{};
			sphere.box = false;
			sphere.center[0] = 10.0f;
			sphere.radius = 3.0f;
			sphere.specular = 2.0f;
			sphere.irradiance = 1.0f;
			probes.push_back(sphere);
			ProbeSpec rotated{};
			rotated.center[2] = 10.0f;
			rotated.halfExtents[0] = 2.0f; rotated.halfExtents[1] = 2.0f; rotated.halfExtents[2] = 2.0f;
			rotated.yawRadians = Math::Pi / 6.0f;
			rotated.transition = 0.5f;
			rotated.specular = 4.0f;
			rotated.irradiance = 2.0f;
			probes.push_back(rotated);
			ProbeSpec nested{}; // big の内側に入れ子(後勝ち = 小さい方が上)
			nested.halfExtents[0] = 1.0f; nested.halfExtents[1] = 1.0f; nested.halfExtents[2] = 1.0f;
			nested.transition = 0.25f;
			nested.specular = 3.0f;
			nested.irradiance = 1.5f;
			probes.push_back(nested);
			return probes;
		}
	}

	TEST(ReflectionProbeComposition, AdversarialSweepIsFiniteAndNonNegative)
	{
		ReflectionProbeHarness harness{};
		const HarnessInit init{ harness.Init() };
		if (init == HarnessInit::NoDevice)
		{
			GTEST_SKIP() << "RHI デバイスを生成できません。";
		}
		ASSERT_EQ(init, HarnessInit::Ok) << "Passes.ReflectionProbeTest の PSO を作れない(シェーダの欠落・コンパイル失敗)";
		const std::vector<ProbeSpec> probes{ MakeProbeSet() };
		// 位置: 各プローブの中心・面ちょうど・面のすぐ内側/外側・角・フェードの内端・遠方。
		std::vector<std::array<float, 3>> positions{};
		for (const ProbeSpec& p : probes)
		{
			const float h[3]{ p.box ? p.halfExtents[0] : p.radius, p.box ? p.halfExtents[1] : p.radius, p.box ? p.halfExtents[2] : p.radius };
			// プローブローカル(箱の基底 = Y 軸回り yaw。レコードの basisRight/Up/Forward と同じ)→ ワールド。
			const float c{ std::cos(p.yawRadians) };
			const float sn{ std::sin(p.yawRadians) };
			const auto toWorld = [&](const float lx, const float ly, const float lz)
			{
				return std::array<float, 3>{ p.center[0] + c * lx + sn * lz, p.center[1] + ly, p.center[2] - sn * lx + c * lz };
			};
			positions.push_back(toWorld(0.0f, 0.0f, 0.0f));
			for (uint32_t axis = 0; axis < 3; ++axis)
			{
				for (const float sign : { -1.0f, 1.0f })
				{
					for (const float inset : { 0.0f, 1.0e-4f, -1.0e-4f, p.transition, 0.5f * p.transition })
					{
						float local[3]{ 0.0f, 0.0f, 0.0f };
						local[axis] = sign * (h[axis] - inset);
						positions.push_back(toWorld(local[0], local[1], local[2]));
					}
				}
			}
			positions.push_back(toWorld(h[0], h[1], h[2]));         // 角
			positions.push_back(toWorld(-h[0], h[1], -h[2]));
			positions.push_back(toWorld(h[0] * 0.999f, -h[1] * 0.999f, h[2] * 0.999f));
		}
		positions.push_back({ 100.0f, 0.0f, 0.0f }); // どのプローブの外
		// 反射方向: 軸 6・辺の対角 12・体の対角 8・ほぼ軸平行(成分 1e-7)。面ちょうどで面に平行な反射 = 0/0 の候補。
		std::vector<std::array<float, 3>> directions{};
		for (int32_t x = -1; x <= 1; ++x)
		{
			for (int32_t y = -1; y <= 1; ++y)
			{
				for (int32_t z = -1; z <= 1; ++z)
				{
					if (x == 0 && y == 0 && z == 0) { continue; }
					directions.push_back({ static_cast<float>(x), static_cast<float>(y), static_cast<float>(z) });
				}
			}
		}
		directions.push_back({ 1.0f, 1.0e-7f, 0.0f });
		directions.push_back({ 0.0f, -1.0e-7f, 1.0f });
		std::vector<Sample> samples{};
		for (const auto& p : positions)
		{
			for (const auto& d : directions)
			{
				for (const float roughness : { 0.0f, 0.5f, 1.0f })
				{
					for (const float gi : { 0.0f, 1.0f })
					{
						for (const float skyVis : { 0.0f, 1.0f })
						{
							samples.push_back(MakeSample(p[0], p[1], p[2], d[0], d[1], d[2], roughness, gi, skyVis));
						}
					}
				}
			}
		}
		const std::vector<Result> results{ harness.Evaluate(probes, samples, 0.1f, 0.2f) };
		const float* values{ reinterpret_cast<const float*>(results.data()) };
		const size_t valueCount{ results.size() * 8 };
		const uint32_t nonFinite{ CountNonFinite(values, valueCount) };
		const uint32_t negative{ CountNegative(values, valueCount) };
		std::printf("[probe sweep] 標本 %zu / NaN・Inf %u / 負値 %u\n", samples.size(), nonFinite, negative);
		EXPECT_EQ(nonFinite, 0u) << "反射プローブの合成が NaN / Inf を出した(面ちょうど・軸平行の反射のゼロ除算?)";
		EXPECT_EQ(negative, 0u) << "反射プローブの合成が負の放射輝度を出した";
		for (const String& error : harness.ValidationErrors()) { ADD_FAILURE() << AsChar(error.c_str()); }
	}

	TEST(ReflectionProbeComposition, ProbeValuesNestingAndGiVolumeWeight)
	{
		ReflectionProbeHarness harness{};
		const HarnessInit init{ harness.Init() };
		if (init == HarnessInit::NoDevice)
		{
			GTEST_SKIP() << "RHI デバイスを生成できません。";
		}
		ASSERT_EQ(init, HarnessInit::Ok) << "Passes.ReflectionProbeTest の PSO を作れない(シェーダの欠落・コンパイル失敗)";
		const std::vector<ProbeSpec> probes{ MakeProbeSet() };
		constexpr float kSkyIrr{ 0.1f };
		constexpr float kSkySpec{ 0.2f };
		const std::vector<Sample> samples{
			MakeSample(2.5f, 0.0f, 0.0f, 0, 1, 0),                    // 0: big の内側(small の外)
			MakeSample(2.5f, 0.0f, 0.0f, 0, 1, 0, 0.5f, 1.0f),        // 1: 同、GI ボリュームが全面に効く
			MakeSample(2.5f, 0.0f, 0.0f, 0, 1, 0, 0.5f, 0.5f),        // 2: 同、GI 半分
			MakeSample(2.5f, 0.0f, 0.0f, 0, 1, 0, 0.5f, 0.0f, 0.0f),  // 3: 同、空可視率 0(プローブには掛けない)
			MakeSample(0.0f, 0.0f, 0.0f, 0, 1, 0),                    // 4: small の中心(入れ子 = 小さい方)
			MakeSample(100.0f, 0.0f, 0.0f, 0, 1, 0),                  // 5: 外側 = 空
			MakeSample(100.0f, 0.0f, 0.0f, 0, 1, 0, 0.5f, 0.0f, 0.0f),// 6: 外側・空可視率 0 = 空の鏡面も 0
			MakeSample(10.0f, 0.0f, 0.0f, 1, 0, 0),                   // 7: 球の中心
			MakeSample(0.0f, 0.0f, 10.0f, 1, 0, 0),                   // 8: 回転した箱の中心
		};
		const std::vector<Result> r{ harness.Evaluate(probes, samples, kSkyIrr, kSkySpec) };
		constexpr float kTol{ 2.0e-3f };
		const auto expect = [&](const size_t i, const float irr, const float spec, const char* what)
		{
			EXPECT_NEAR(r[i].irradiance[0], irr, kTol) << what << "(拡散)";
			EXPECT_NEAR(r[i].specular[0], spec, kTol) << what << "(鏡面)";
		};
		expect(0, 0.5f, 1.0f, "内側 = プローブの値");
		expect(1, kSkyIrr, 1.0f, "GI ボリュームが効く分の拡散は反射プローブの SH で上書きしない(鏡面は上書き)");
		expect(2, 0.5f * (kSkyIrr + 0.5f), 1.0f, "GI 半分 = 拡散も半分だけ上書き");
		expect(3, 0.5f, 1.0f, "空可視率はプローブ(シーンを焼いた値)に掛けない");
		expect(4, 1.5f, 3.0f, "入れ子は小さい方(後勝ち)");
		expect(5, kSkyIrr, kSkySpec, "どのプローブの外 = 空");
		expect(6, kSkyIrr, 0.0f, "空可視率 0 = 空の鏡面は 0");
		expect(7, 1.0f, 2.0f, "球のプローブの内側");
		expect(8, 2.0f, 4.0f, "回転した箱のプローブの内側");
		for (const String& error : harness.ValidationErrors()) { ADD_FAILURE() << AsChar(error.c_str()); }
	}

	TEST(ReflectionProbeComposition, InfluenceFadeHasNoStepsReversalsOrKinks)
	{
		ReflectionProbeHarness harness{};
		const HarnessInit init{ harness.Init() };
		if (init == HarnessInit::NoDevice)
		{
			GTEST_SKIP() << "RHI デバイスを生成できません。";
		}
		ASSERT_EQ(init, HarnessInit::Ok) << "Passes.ReflectionProbeTest の PSO を作れない(シェーダの欠落・コンパイル失敗)";
		// 影響の境界(フェード幅 1m)を横切る走査線。合成後の鏡面はプローブ(1.0)→ 空(0.2)へ連続・単調に変わり、フェードの
		// 両端で傾きが折れない(折れると明るさの傾きの不連続 = マッハバンドとして縁に明暗の筋が見える)。箱と球の両方。
		constexpr uint32_t kSteps{ 241 };
		constexpr float kSkySpec{ 0.2f };
		struct Case final { const char* name; ProbeSpec probe; float start; float end; };
		ProbeSpec box{};
		box.halfExtents[0] = 4.0f; box.halfExtents[1] = 3.0f; box.halfExtents[2] = 4.0f;
		ProbeSpec sphere{};
		sphere.box = false;
		sphere.radius = 4.0f;
		const Case cases[]{ { "箱", box, 2.0f, 5.0f }, { "球", sphere, 2.0f, 5.0f } };
		for (const Case& c : cases)
		{
			std::vector<Sample> samples{};
			for (uint32_t i = 0; i < kSteps; ++i)
			{
				const float x{ c.start + (c.end - c.start) * static_cast<float>(i) / static_cast<float>(kSteps - 1) };
				samples.push_back(MakeSample(x, 0.0f, 0.0f, 0, 1, 0));
			}
			const std::vector<Result> r{ harness.Evaluate({ c.probe }, samples, 0.1f, kSkySpec) };
			EXPECT_EQ(CountNonFinite(reinterpret_cast<const float*>(r.data()), r.size() * 8), 0u) << c.name << ": NaN / Inf"; // 滑らかさより先に見る
			std::vector<float> profile{};
			for (const Result& v : r) { profile.push_back(v.specular[0]); }
			const ScanlineSmoothness s{ MeasureScanline(profile, -1, 1.0e-4f) };
			// 物差し: フェードを線形に分けたときの 1 歩の変化(0.8 / (1m / 歩幅))。
			const float linearStep{ (1.0f - kSkySpec) * (c.end - c.start) / static_cast<float>(kSteps - 1) };
			std::printf("[probe fade] %s: 最大の段 %.5f / 線形の 1 歩 %.5f / 最大の折れ %.6f(折れ/段 = %.3f)/ 逆転 %u\n",
				c.name, s.maxStep, linearStep, s.maxKink, s.maxKink / (std::max)(s.maxStep, 1.0e-9f), s.reversals);
			EXPECT_NEAR(profile.front(), 1.0f, 2.0e-3f) << c.name << ": 内側 = プローブの値";
			EXPECT_NEAR(profile.back(), kSkySpec, 2.0e-3f) << c.name << ": 外側 = 空";
			ASSERT_EQ(s.nonFinite, 0u) << c.name << ": 走査線に NaN / Inf(以下の量は当てにならない)";
			EXPECT_EQ(s.reversals, 0u) << c.name << ": フェードが単調でない";
			EXPECT_LT(s.maxStep, 2.0f * linearStep) << c.name << ": フェードに段がある(C0 の不連続)";
			// 傾きの折れ: 線形のフェードは両端で 1 歩ぶん折れる(折れ/段 ≈ 1)。滑らかな重み(C1)なら歩幅に比例して小さい。
			EXPECT_LT(s.maxKink, 0.25f * s.maxStep) << c.name << ": フェードの端で傾きが折れる(マッハバンドの原因)";
		}
		for (const String& error : harness.ValidationErrors()) { ADD_FAILURE() << AsChar(error.c_str()); }
	}
}
