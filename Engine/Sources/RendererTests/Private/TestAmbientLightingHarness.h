#pragma once

#include <ZnRenderer/PsoCache.h>
#include <ZnRenderer/ShaderLibrary.h>
#include <ZnRenderer/ReflectionProbeFeature.h> // GpuReflectionProbe(96B。SceneLighting.ReflectionProbeRecord と一致)
#include <ZnRenderCore/PassConstants.h>
#include <ZnRenderCore/RenderGraph/RenderGraph.h>
#include <ZnRenderCore/RenderGraph/RenderGraphPool.h>
#include <ZnRenderCore/RenderGraph/RenderGraphRegistry.h>
#include <ZnRenderCore/ShaderConstantSlot.h> // MakeGlobalRootSignatureDesc
#include <ZnRhi/Rhi.h>
#include <ZnCore/Math/Vector3.h>
#include <ZnCore/Math/Vector4.h>
#include <ZnCore/Strings/String.h>
#include <Passes/AmbientLightingTest.CsReflectionProbeTestEvaluate.g.h>
#include "TestUniformCube.h"

#include <algorithm>
#include <cmath>
#include <cstdint>
#include <cstring>
#include <map>
#include <memory>
#include <string>
#include <vector>

// RendererTests 共有: 環境光の共有関数(SceneLighting)を手で置いたデータで評価するハーネス(テスト専用 Passes/AmbientLightingTest)。
// 反射プローブ(レコード・キューブ・SH)と GI プローブボリューム(インデックス格子・ブリックメタ・プール 416B/プローブ)を
// ベイクもキャプチャもせずに作り、標本の並びを compute で 1 回評価して読み戻す。
namespace zen::test
{
	using AmbientLightingTestConstants = generated::targets::windows_dx12::gAmbientLightingTestCB;

	/** 標本(48B。シェーダ TestSample と一致)。direction = 反射方向(プローブ)/ 面 → カメラの視線(GI)。 */
	struct AmbientSample final
	{
		float position[3];
		float roughness;
		float normal[3];
		float giVolumeWeight;
		float direction[3];
		float skyVisibility;
	};
	static_assert(sizeof(AmbientSample) == 48);

	/** 結果(32B)。入口ごとの意味は Passes/AmbientLightingTest のコメント。 */
	struct AmbientResult final
	{
		float first[4];
		float second[4];
	};
	static_assert(sizeof(AmbientResult) == 32);

	/** direction は正規化して入れる。法線は既定で direction と同じ(normal を与えればそれ)。 */
	[[nodiscard]] inline AmbientSample MakeAmbientSample(const float px, const float py, const float pz,
		const float dx, const float dy, const float dz, const float roughness = 0.5f, const float giVolumeWeight = 0.0f,
		const float skyVisibility = 1.0f)
	{
		AmbientSample s{};
		s.position[0] = px; s.position[1] = py; s.position[2] = pz;
		s.roughness = roughness;
		const float len{ std::sqrt(dx * dx + dy * dy + dz * dz) };
		s.direction[0] = dx / len; s.direction[1] = dy / len; s.direction[2] = dz / len;
		s.normal[0] = s.direction[0]; s.normal[1] = s.direction[1]; s.normal[2] = s.direction[2];
		s.giVolumeWeight = giVolumeWeight;
		s.skyVisibility = skyVisibility;
		return s;
	}

	/** 箱(軸平行・Y 軸回り回転)/ 球の反射プローブ。鏡面 = 一様なキューブ(specularMips を与えれば mip ごとの値)、拡散 = 一様な SH。 */
	struct ProbeSpec final
	{
		bool box{ true };
		float center[3]{ 0.0f, 0.0f, 0.0f };
		float halfExtents[3]{ 1.0f, 1.0f, 1.0f }; // 箱
		float radius{ 1.0f };                       // 球
		float transition{ 1.0f };                   // 境界からのフェード幅(m)
		float yawRadians{ 0.0f };                   // 箱の Y 軸回り回転
		float specular{ 1.0f };                     // キューブの放射輝度(specularMips が空のとき)
		std::vector<float> specularMips{};          // mip ごとの放射輝度(粗さ → mip の補間を見る)
		float irradiance{ 1.0f };                   // SH の放射照度(一様)
	};

	/**
	* GI プローブボリューム(1 セル = 1 ブリック = 4×4×4 プローブ、全部レベル 0)。セル寸 cellSize、プローブ間隔 cellSize / 3。
	* 隣のブリックとは境界のプローブ位置を共有する(焼いたものと同じ配置)。各プローブの値は irradianceAt(位置)で決める。
	*/
	struct GiVolumeSpec final
	{
		float origin[3]{ 0.0f, 0.0f, 0.0f };
		float cellSize{ 3.0f };
		uint32_t cellCounts[3]{ 2, 2, 2 };
		float validity{ 1.0f };      // 全プローブの validity(1 = 有効 / 0 = 全部壁の中)
		float skyVisibility{ 1.0f }; // 全プローブの空可視率
		float readiness{ 1.0f };     // 全プローブの準備度(1 = 準備済み / 0 = 未更新。幾何の validity とは別)
		float normalBias{ 0.0f };
		float shUp{ 0.0f };          // 全プローブの SH 係数 1(Y1 の y 成分。上向きに偏った光)。0 = 一様
		float shZz{ 0.0f };          // 全プローブの SH 係数 6(Y2 の 3z²−1。上下の平均では打ち消されない成分)
		float skyShZz{ 0.0f };       // 空 SH の係数 6(同上)
		// x > wallX のプローブは「全方向のすぐ近くに面がある」深度モーメント(平均 1/16)= 外の点からは壁越し。既定 = 壁なし
		float wallX{ 1.0e9f };
	};

	enum class HarnessInit : uint8_t
	{
		Ok,
		NoDevice,       // RHI デバイスが作れない(GPU の無い環境。SKIP)
		PipelineFailed, // デバイスはあるが PSO が作れない(シェーダの欠落・不正 = 失敗。SKIP にしない)
	};

	class AmbientLightingHarness final
	{
	public:
		static constexpr const char* kProbeEntry{ "CsReflectionProbeTestEvaluate" };
		static constexpr const char* kGiEntry{ "CsGiVolumeTestEvaluate" };
		static constexpr const char* kGiIsotropicEntry{ "CsGiVolumeIsotropicTestEvaluate" };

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
			for (const char* entry : { kProbeEntry, kGiEntry, kGiIsotropicEntry })
			{
				rhi::ComputePipelineDesc desc{};
				desc.computeShader = _shaders->GetBytecode("Passes.AmbientLightingTest", entry);
				desc.debugName = u8"AmbientLightingTest";
				const rhi::PipelineHandle pipeline{ _psoCache->GetOrCreate(desc) };
				if (!pipeline.IsValid())
				{
					return HarnessInit::PipelineFailed;
				}
				_pipelines[entry] = pipeline;
			}
			return HarnessInit::Ok;
		}

		~AmbientLightingHarness()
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

		/** すべての資源の index を無効にした定数(使う欄だけ呼び手が埋める)。 */
		[[nodiscard]] static AmbientLightingTestConstants MakeConstants()
		{
			AmbientLightingTestConstants constants{};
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
			return constants;
		}

		/** 反射プローブ(サイズの大きい順 = 合成の順)を置いて EvaluateAmbientIbl を評価する。first = 拡散、second = 鏡面。 */
		[[nodiscard]] std::vector<AmbientResult> EvaluateProbes(const std::vector<ProbeSpec>& probes, const std::vector<AmbientSample>& samples,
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
				const uint32_t mips{ spec.specularMips.empty() ? 1u : static_cast<uint32_t>(spec.specularMips.size()) };
				r.shapeAndMips = (spec.box ? 1u : 0u) | (mips << 8);
				const float c{ std::cos(spec.yawRadians) };
				const float s{ std::sin(spec.yawRadians) };
				r.basisRight[0] = c;  r.basisRight[1] = 0.0f;  r.basisRight[2] = -s;
				r.basisUp[0] = 0.0f;  r.basisUp[1] = 1.0f;     r.basisUp[2] = 0.0f;
				r.basisForward[0] = s; r.basisForward[1] = 0.0f; r.basisForward[2] = c;
				r.influenceRadius = spec.radius;
				r.prefilteredCubeSrv = spec.specularMips.empty() ? CreateUniformCubeSrv(*_device, spec.specular, _textures)
					: CreateMipCubeSrv(*_device, spec.specularMips, _textures);
				r.shSrv = CreateUniformShSrv(spec.irradiance);
				r.brightness = 1.0f;
				records.push_back(r);
			}
			_device->EndFrame();

			AmbientLightingTestConstants constants{ MakeConstants() };
			constants.lighting.reflectionProbeBufferIndex = records.empty() ? rhi::InvalidBindlessIndex
				: UploadRaw(records.data(), records.size() * sizeof(GpuReflectionProbe), u8"AmbientTestProbeRecords");
			constants.lighting.reflectionProbeCount = static_cast<uint32_t>(records.size());
			constants.skyIrradiance = Vector4f{ skyIrradiance, skyIrradiance, skyIrradiance, 0.0f };
			constants.skySpecular = Vector4f{ skySpecular, skySpecular, skySpecular, 0.0f };
			return Run(kProbeEntry, constants, samples);
		}

		/**
		* GI プローブボリュームと空 SH(skyIrradiance < 0 = 空 SH 無し)を置いて EvaluateAmbientDiffuseBase を評価する。
		* first = (放射照度, 空可視率)、second.x = GI の重み。irradianceAt(x, y, z) = その位置のプローブの一様な放射照度。
		* entry = kGiIsotropicEntry ならフォグの EvaluateAmbientIsotropicRadiance(first = 立体角平均の放射輝度)。
		*/
		template <class IrradianceAt>
		[[nodiscard]] std::vector<AmbientResult> EvaluateGiVolume(const GiVolumeSpec& spec, IrradianceAt irradianceAt,
			const float skyIrradiance, const std::vector<AmbientSample>& samples, const char* const entry = kGiEntry)
		{
			constexpr float kY0{ 0.282095f };
			constexpr uint32_t kRecordBytes{ 416 };
			constexpr uint16_t kHalfOne{ 0x3C00 };
			const uint32_t cells{ spec.cellCounts[0] * spec.cellCounts[1] * spec.cellCounts[2] };
			const float spacing{ spec.cellSize / 3.0f };
			std::vector<uint32_t> indexGrid(cells);
			std::vector<float> meta(static_cast<size_t>(cells) * 4);
			std::vector<uint8_t> pool(static_cast<size_t>(cells) * 64 * kRecordBytes, 0);
			for (uint32_t z = 0; z < spec.cellCounts[2]; ++z)
			{
				for (uint32_t y = 0; y < spec.cellCounts[1]; ++y)
				{
					for (uint32_t x = 0; x < spec.cellCounts[0]; ++x)
					{
						const uint32_t brick{ x + spec.cellCounts[0] * (y + spec.cellCounts[1] * z) };
						indexGrid[brick] = (brick << 2) | 0u; // レベル 0
						const float bo[3]{ spec.origin[0] + spec.cellSize * static_cast<float>(x),
							spec.origin[1] + spec.cellSize * static_cast<float>(y), spec.origin[2] + spec.cellSize * static_cast<float>(z) };
						meta[brick * 4 + 0] = bo[0];
						meta[brick * 4 + 1] = bo[1];
						meta[brick * 4 + 2] = bo[2];
						meta[brick * 4 + 3] = spacing;
						for (uint32_t k = 0; k < 4; ++k)
						{
							for (uint32_t j = 0; j < 4; ++j)
							{
								for (uint32_t i = 0; i < 4; ++i)
								{
									const uint32_t probe{ brick * 64 + i + 4 * (j + 4 * k) };
									uint8_t* record{ pool.data() + static_cast<size_t>(probe) * kRecordBytes };
									const float e{ irradianceAt(bo[0] + spacing * static_cast<float>(i),
										bo[1] + spacing * static_cast<float>(j), bo[2] + spacing * static_cast<float>(k)) };
									const float l0[4]{ e / kY0, e / kY0, e / kY0, 0.0f };
									std::memcpy(record, l0, sizeof(l0));                        // SH9 の L0
									const float l1y[3]{ spec.shUp, spec.shUp, spec.shUp };
									std::memcpy(record + 16, l1y, sizeof(l1y));                 // SH9 の係数 1(y)
									const float l2zz[3]{ spec.shZz, spec.shZz, spec.shZz };
									std::memcpy(record + 96, l2zz, sizeof(l2zz));               // SH9 の係数 6(3z²−1)。他の係数 0
									std::memcpy(record + 60, &spec.readiness, sizeof(float));   // SH[3].w = 準備度(1 = 準備済み)
									std::memcpy(record + 144, &spec.validity, sizeof(float));
									std::memcpy(record + 148, &spec.skyVisibility, sizeof(float));
									// +152 virtual offset = 0(half3 の 0)。+160 深度モーメント: 平均 1・平均² 1 = 遮蔽なし(distNorm ≤ 1)。
									// 壁の向こう(x > wallX)は平均 1/16・平均² 1/256(half 0x2C00 / 0x1C00)= 少し離れた点から見ると遮蔽
									const bool walled{ bo[0] + spacing * static_cast<float>(i) > spec.wallX };
									const uint32_t mean{ walled ? 0x2C00u : static_cast<uint32_t>(kHalfOne) };
									const uint32_t meanSq{ walled ? 0x1C00u : static_cast<uint32_t>(kHalfOne) };
									const uint32_t moments{ mean | (meanSq << 16) };
									for (uint32_t t = 0; t < 64; ++t) { std::memcpy(record + 160 + t * 4, &moments, 4); }
								}
							}
						}
					}
				}
			}
			AmbientLightingTestConstants constants{ MakeConstants() };
			auto& l{ constants.lighting };
			l.probeIndexGridIndex = UploadRaw(indexGrid.data(), indexGrid.size() * 4, u8"AmbientTestGiIndexGrid");
			l.probeIndexGridOffset = 0;
			l.probeBrickMetaIndex = UploadRaw(meta.data(), meta.size() * 4, u8"AmbientTestGiBrickMeta");
			l.probeBrickMetaOffset = 0;
			l.probePoolIndex = UploadRaw(pool.data(), pool.size(), u8"AmbientTestGiPool");
			l.probeGridOriginWs = Vector3f{ spec.origin[0], spec.origin[1], spec.origin[2] };
			l.probeCellSizeWs = spec.cellSize;
			l.probeGridCountX = spec.cellCounts[0];
			l.probeGridCountY = spec.cellCounts[1];
			l.probeGridCountZ = spec.cellCounts[2];
			l.probeNormalBiasWs = spec.normalBias;
			if (skyIrradiance >= 0.0f)
			{
				l.skyIrradianceShIndex = CreateUniformShSrv(skyIrradiance, spec.skyShZz);
			}
			return Run(entry, constants, samples);
		}

		/**
		* 一様な放射照度 E の SH9(float4 × 9。cosine 畳み込み+1/π 込みの契約 = L0 だけ E / Y0)。
		* zz = 係数 6(3z²−1)の値(0 = 一様)。
		*/
		[[nodiscard]] uint32_t CreateUniformShSrv(const float irradiance, const float zz = 0.0f)
		{
			constexpr float kY0{ 0.282095f };
			float coefficients[9 * 4]{};
			coefficients[0] = irradiance / kY0;
			coefficients[1] = irradiance / kY0;
			coefficients[2] = irradiance / kY0;
			coefficients[6 * 4 + 0] = zz;
			coefficients[6 * 4 + 1] = zz;
			coefficients[6 * 4 + 2] = zz;
			return UploadRaw(coefficients, sizeof(coefficients), u8"AmbientTestSh");
		}

		[[nodiscard]] uint32_t UploadRaw(const void* data, const size_t bytes, const char8_t* name)
		{
			const rhi::BufferHandle buffer{ _device->CreateBuffer({ .sizeInBytes = static_cast<uint32_t>(bytes),
				.usage = rhi::BufferUsage::ShaderResource, .memory = rhi::MemoryAccess::Upload, .debugName = name }) };
			std::memcpy(_device->GetMappedAddress(buffer), data, bytes);
			_buffers.push_back(buffer);
			return _device->GetSrvIndex(buffer);
		}

	private:
		[[nodiscard]] std::vector<AmbientResult> Run(const char* entry, AmbientLightingTestConstants constants,
			const std::vector<AmbientSample>& samples)
		{
			const uint32_t count{ static_cast<uint32_t>(samples.size()) };
			constants.samplesSrv = UploadRaw(samples.data(), samples.size() * sizeof(AmbientSample), u8"AmbientTestSamples");
			constants.count = count;
			const uint32_t bytes{ count * static_cast<uint32_t>(sizeof(AmbientResult)) };
			const rhi::BufferDesc resultDesc{ .sizeInBytes = bytes, .usage = rhi::BufferUsage::UnorderedAccess | rhi::BufferUsage::CopySrc,
				.memory = rhi::MemoryAccess::GpuOnly, .debugName = u8"AmbientTestResult" };
			const rhi::BufferHandle resultBuffer{ _device->CreateBuffer(resultDesc) };
			const rhi::BufferDesc readbackDesc{ .sizeInBytes = bytes, .usage = rhi::BufferUsage::CopyDst,
				.memory = rhi::MemoryAccess::Readback, .debugName = u8"AmbientTestReadback" };
			const rhi::BufferHandle readback{ _device->CreateBuffer(readbackDesc) };
			_buffers.push_back(resultBuffer);
			_buffers.push_back(readback);

			_device->BeginFrame();
			{
				RenderGraph graph{ *_device, *_pool };
				const RGBufferHandle result{ graph.ImportBuffer(u8"AmbientTestResult", resultBuffer, resultDesc,
					rhi::PipelineAccess::UavCompute, rhi::PipelineAccess::UavCompute) };
				const RGBufferHandle readbackHandle{ graph.ImportBuffer(u8"AmbientTestReadback", readback, readbackDesc,
					rhi::PipelineAccess::CopyDst, rhi::PipelineAccess::CopyDst) };
				rhi::Device* const device{ _device.get() };
				const rhi::PipelineHandle pipeline{ _pipelines.at(entry) };
				struct EvalData final { RGBufferWriteAccess result{}; };
				(void)graph.AddComputePass<EvalData>(u8"AmbientTestEvaluate",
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
				(void)graph.AddComputePass<CopyData>(u8"AmbientTestCopy",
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

			std::vector<AmbientResult> results(count);
			std::memcpy(results.data(), _device->GetMappedAddress(readback), bytes);
			return results;
		}

		std::unique_ptr<rhi::Device> _device{};
		std::unique_ptr<RenderGraphResourcePool> _pool{};
		std::unique_ptr<ShaderLibrary> _shaders{};
		std::unique_ptr<PsoCache> _psoCache{};
		std::map<std::string, rhi::PipelineHandle> _pipelines{};
		std::vector<rhi::BufferHandle> _buffers{};
		std::vector<rhi::TextureHandle> _textures{};
	};
}
