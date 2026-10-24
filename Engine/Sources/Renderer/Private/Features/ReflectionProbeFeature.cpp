#include <ZnRenderer/ReflectionProbeFeature.h>
#include "../Common/Bc6hCompressPass.h"
#include <ZnRenderCore/RenderGraph/RenderGraphRegistry.h>
#include <ZnRenderer/PsoCache.h>
#include <ZnRenderer/ShaderLibrary.h>
#include <ZnRenderCore/PassConstants.h>
#include <ZnRenderCore/RenderGraph/RenderGraph.h>
#include <ZnRhi/Rhi.h>
#include <ZnCore/Console/Console.h>
#include <ZnCore/Logging/Log.h>
#include <algorithm>
#include <cmath>

// ZenShaderCompiler 生成のパス定数ミラー(レイアウトは .g.h の static_assert が保証)。
// SH/プリフィルタは SkyLightCapture.slang の CS を共用する(ミラーもそちらの .g.h)。
#include <Passes/ReflectionProbeCapture.CsProbeFaceCopy.g.h>
#include <Passes/SkyLightCapture.CsSkyIrradianceSh.g.h>
#include <Passes/SkyLightCapture.CsPrefilterEnvMap.g.h>

namespace zen
{
	ZEN_DEFINE_LOG_CATEGORY_STATIC(LogReflectionProbe, Info, All);

	// キャプチャ解像度(2 の冪 32〜512。変更は次フレームに全プローブ再生成+再キャプチャで反映)。
	static CVarInt GCVarProbeResolution(u8"r.ReflectionProbe.Resolution", 128,
		u8"反射プローブのキューブ解像度(2の冪 32-512。変更で全プローブ再キャプチャ)");
	namespace shadergen = generated::targets::windows_dx12;

	namespace
	{
		/** 解像度のサニタイズ(2 の冪へ丸め・32〜512)と、末端 mip 4px 固定の mip 数。 */
		[[nodiscard]] uint32_t SanitizeResolution(int32_t value)
		{
			uint32_t resolution{ 32 };
			while (resolution * 2 <= static_cast<uint32_t>((std::max)(value, 32)) && resolution < 512)
			{
				resolution *= 2;
			}
			return resolution;
		}

		[[nodiscard]] uint32_t MipCountForResolution(uint32_t resolution)
		{
			uint32_t mips{ 1 };
			while ((resolution >> mips) >= 4)
			{
				++mips;
			}
			return mips; // 例: 128 → 6(末端 4px)、32 → 4
		}
	}

	ReflectionProbeFeature::ReflectionProbeFeature(rhi::Device& device, ShaderLibrary& shaders, PsoCache& psoCache)
		: _device{ device }
		, _gpu{ device }
	{
		const auto makeComputePipeline = [&](const char* package, const char* entryPoint, const char8_t* debugName)
		{
			rhi::ComputePipelineDesc desc{};
			desc.computeShader = shaders.GetBytecode(package, entryPoint);
			desc.debugName = debugName;
			return psoCache.GetOrCreate(desc);
		};
		_faceCopyPipeline = makeComputePipeline("Passes.ReflectionProbeCapture", "CsProbeFaceCopy", u8"ProbeFaceCopyPipeline");
		_irradianceShPipeline = makeComputePipeline("Passes.SkyLightCapture", "CsSkyIrradianceSh", u8"ProbeIrradianceShPipeline");
		_prefilterPipeline = makeComputePipeline("Passes.SkyLightCapture", "CsPrefilterEnvMap", u8"ProbePrefilterPipeline");

		_cubemapSize = SanitizeResolution(GCVarProbeResolution.Get());
		_prefilteredMipCount = MipCountForResolution(_cubemapSize);
		CreateSharedCaptureResources();

		_bc6hCompress = std::make_unique<Bc6hCompressPass>(device, shaders, psoCache);
	}

	void ReflectionProbeFeature::CreateSharedCaptureResources()
	{
		// キャプチャ中間(全プローブ共有): ソースキューブ(面レンダリング + スカイ補完の書き込み先)と
		// RGBA16F プリフィルタスクラッチ(BC は UAV に書けないため、prefilter はここへ書き BC6H 圧縮の入力にする)。
		rhi::TextureCreateDesc cubeDesc{};
		cubeDesc.width = _cubemapSize;
		cubeDesc.height = _cubemapSize;
		cubeDesc.depthOrArraySize = 6;
		cubeDesc.format = rhi::TextureFormat::R16G16B16A16_Float;
		cubeDesc.usage = rhi::TextureUsage::UnorderedAccess | rhi::TextureUsage::ShaderResource;
		cubeDesc.debugName = u8"ReflectionProbeSourceCubemap";
		_sourceCubemap = _device.CreateTexture(cubeDesc);

		const rhi::TextureViewDesc cubeView{ .dimension = rhi::TextureViewDimension::TextureCube };
		_sourceCubemapSrv = _device.GetSrvIndex(_sourceCubemap, cubeView);

		cubeDesc.numMipLevels = static_cast<uint8_t>(_prefilteredMipCount);
		cubeDesc.debugName = u8"ReflectionProbePrefilterScratch";
		_prefilteredScratch = _device.CreateTexture(cubeDesc);
	}

	ReflectionProbeFeature::~ReflectionProbeFeature()
	{
		for (ReflectionProbeEntry& entry : _probes)
		{
			DestroyEntryResources(entry);
		}
		if (_prefilteredScratch.IsValid()) { _device.DestroyTexture(_prefilteredScratch); }
		if (_sourceCubemap.IsValid()) { _device.DestroyTexture(_sourceCubemap); }
	}

	void ReflectionProbeFeature::DestroyEntryResources(ReflectionProbeEntry& entry)
	{
		if (entry.irradianceSh.IsValid())
		{
			_device.DestroyBuffer(entry.irradianceSh);
			entry.irradianceSh = {};
		}
		if (entry.prefilteredCubemapBc6h.IsValid())
		{
			_device.DestroyTexture(entry.prefilteredCubemapBc6h);
			entry.prefilteredCubemapBc6h = {};
		}
	}

	void ReflectionProbeFeature::CreateEntryResources(ReflectionProbeEntry& entry)
	{
		// per-probe 永続リソース: BC6H キューブ(ライティングが読む正本)+ SH9。
		rhi::TextureCreateDesc bc6hDesc{};
		bc6hDesc.width = _cubemapSize;
		bc6hDesc.height = _cubemapSize;
		bc6hDesc.depthOrArraySize = 6;
		bc6hDesc.numMipLevels = static_cast<uint8_t>(_prefilteredMipCount);
		bc6hDesc.format = rhi::TextureFormat::Bc6HRgb_Ufloat;
		bc6hDesc.usage = rhi::TextureUsage::ShaderResource | rhi::TextureUsage::CopyDestination;
		bc6hDesc.debugName = u8"ReflectionProbePrefilteredCubemapBc6h";
		entry.prefilteredCubemapBc6h = _device.CreateTexture(bc6hDesc);
		entry.prefilteredSrv = _device.GetSrvIndex(entry.prefilteredCubemapBc6h,
			rhi::TextureViewDesc{ .dimension = rhi::TextureViewDimension::TextureCube });

		rhi::BufferDesc shDesc{};
		shDesc.sizeInBytes = 9 * 16; // float4 × 9
		shDesc.usage = rhi::BufferUsage::UnorderedAccess | rhi::BufferUsage::ShaderResource;
		shDesc.memory = rhi::MemoryAccess::GpuOnly;
		shDesc.debugName = u8"ReflectionProbeIrradianceSh";
		entry.irradianceSh = _device.CreateBuffer(shDesc);
		entry.shSrv = _device.GetSrvIndex(entry.irradianceSh);
	}

	ReflectionProbeHandle ReflectionProbeFeature::AcquireProbe(const ReflectionProbeDesc& desc)
	{
		if (_probes.size() >= kMaxProbes)
		{
			ZEN_LOG(LogReflectionProbe, Warning,
				u8"ReflectionProbe が上限({Max})を超えた。超過分は無視される", kMaxProbes);
			return ReflectionProbeHandle{};
		}

		ReflectionProbeEntry entry{};
		entry.desc = desc;
		CreateEntryResources(entry);

		entry.capturePending = true;
		const ReflectionProbeHandle handle{ _probes.emplace(std::move(entry)) };
		_captureQueue.push_back(handle);
		return handle;
	}

	void ReflectionProbeFeature::UpdateProbe(ReflectionProbeHandle handle, const ReflectionProbeDesc& desc,
		const bool requestCapture)
	{
		ReflectionProbeEntry* entry{ _probes.get(handle) };
		if (entry == nullptr)
		{
			return;
		}
		entry->desc = desc;
		if (requestCapture && !entry->capturePending)
		{
			entry->capturePending = true;
			_captureQueue.push_back(handle);
		}
	}

	void ReflectionProbeFeature::ReleaseProbe(ReflectionProbeHandle handle)
	{
		if (ReflectionProbeEntry* entry{ _probes.get(handle) })
		{
			DestroyEntryResources(*entry);
			_probes.erase(handle);
			// FIFO に残った stale ハンドルは TryBeginPendingCapture が読み飛ばす(ここでは掃除しない)。
		}
	}

	bool ReflectionProbeFeature::WillBeginCapture(const uint64_t frameIndex) const
	{
		if (_captureStartedFrame == frameIndex + 1)
		{
			return false; // このフレームは開始済み(TryBeginPendingCapture と同じ判定)
		}
		// このフレームの UpdateReady(キャプチャの前に呼ばれる)が解像度の変更を反映すると、全プローブが FIFO へ積み直される
		// (ApplyResolutionCVar)。照会はその前に来るので、変更待ちもキャプチャありとみなす(Codex 実装レビュー 2 巡目)。
		if (_readyUpdatedFrame != frameIndex + 1 && SanitizeResolution(GCVarProbeResolution.Get()) != _cubemapSize
			&& _probes.size() > 0)
		{
			return true;
		}
		for (const ReflectionProbeHandle handle : _captureQueue)
		{
			if (_probes.get(handle) != nullptr)
			{
				return true; // 解放済み(stale)は TryBeginPendingCapture も読み飛ばす
			}
		}
		return false;
	}

	bool ReflectionProbeFeature::TryBeginPendingCapture(const uint64_t frameIndex,
		ReflectionProbeHandle& outHandle, Vector3f& outPosition)
	{
		if (_captureStartedFrame == frameIndex + 1)
		{
			return false; // このフレームは開始済み(2 つ目以降の view が FIFO を進めないようにする)
		}
		while (!_captureQueue.empty())
		{
			const ReflectionProbeHandle handle{ _captureQueue.front() };
			_captureQueue.erase(_captureQueue.begin());
			if (ReflectionProbeEntry* entry{ _probes.get(handle) })
			{
				entry->capturePending = false;
				_captureStartedFrame = frameIndex + 1;
				outHandle = handle;
				// キャプチャ点 = 影響中心 + ローカルオフセット(回転追従)。パララックス補正の視点と一致させる。
				outPosition = entry->desc.position + entry->desc.rotation.RotateVector(entry->desc.captureOffset);
				return true;
			}
			// 解放済み(stale)は読み飛ばして次へ。
		}
		return false;
	}

	void ReflectionProbeFeature::ApplyResolutionCVar()
	{
		const uint32_t resolution{ SanitizeResolution(GCVarProbeResolution.Get()) };
		if (resolution == _cubemapSize)
		{
			return;
		}
		ZEN_LOG(LogReflectionProbe, Info,
			u8"ReflectionProbe 解像度を {Old} → {New} へ変更(全プローブ再キャプチャ)", _cubemapSize, resolution);
		_cubemapSize = resolution;
		_prefilteredMipCount = MipCountForResolution(resolution);

		// 共有中間 + 全 per-probe リソースを作り直し、全プローブを再キャプチャ FIFO へ積み直す。
		// 破棄はデバイスの遅延破棄に任せる(直前フレームの GPU 読み取りと衝突しない)。
		if (_prefilteredScratch.IsValid()) { _device.DestroyTexture(_prefilteredScratch); }
		if (_sourceCubemap.IsValid()) { _device.DestroyTexture(_sourceCubemap); }
		CreateSharedCaptureResources();

		_captureQueue.clear();
		std::vector<ReflectionProbeHandle> handles{};
		for (const auto& kv : _probes.items())
		{
			handles.push_back(kv.first);
		}
		for (const ReflectionProbeHandle handle : handles)
		{
			ReflectionProbeEntry* entry{ _probes.get(handle) };
			DestroyEntryResources(*entry);
			CreateEntryResources(*entry);
			entry->captured = false;
			entry->ready = false;
			entry->capturePending = true;
			_captureQueue.push_back(handle);
		}
	}

	GpuReflectionProbe ReflectionProbeFeature::BuildGpuRecord(const ReflectionProbeEntry& entry) const
	{
		const ReflectionProbeDesc& desc{ entry.desc };
		const auto store3 = [](float (&out)[3], const Vector3f& v)
		{
			out[0] = v.GetX();
			out[1] = v.GetY();
			out[2] = v.GetZ();
		};

		GpuReflectionProbe record{};
		store3(record.position, desc.position);
		record.invTransition = 1.0f / (std::max)(desc.transitionDistance, 0.01f);
		store3(record.boxHalfExtents, desc.boxHalfExtents);
		record.shapeAndMips = static_cast<uint32_t>(desc.shape) | (_prefilteredMipCount << 8);
		record.influenceRadius = desc.influenceRadius;
		// Box のワールド→ローカル基底 = 回転で写したローカル軸(シェーダは dot(basis*, p - position) で
		// ローカル座標を得る)。
		store3(record.basisRight, desc.rotation.RotateVector(Vector3f{ 1.0f, 0.0f, 0.0f }));
		store3(record.basisUp, desc.rotation.RotateVector(Vector3f{ 0.0f, 1.0f, 0.0f }));
		store3(record.basisForward, desc.rotation.RotateVector(Vector3f{ 0.0f, 0.0f, 1.0f }));
		record.prefilteredCubeSrv = entry.prefilteredSrv;
		record.shSrv = entry.shSrv;
		store3(record.captureOffsetWorld, desc.rotation.RotateVector(desc.captureOffset));
		record.brightness = desc.brightness;
		return record;
	}

	void ReflectionProbeFeature::UpdateReady(const uint64_t frameIndex)
	{
		if (_readyUpdatedFrame == frameIndex + 1)
		{
			return; // 内容は view 非依存。同じフレームの 2 つ目以降の view では作り直さない
		}
		_readyUpdatedFrame = frameIndex + 1;
		ApplyResolutionCVar();

		// captured → ready の 1 フレーム遅延ラッチ(import 終端遷移がグラフ末尾のため。SkyLight と同じ)+
		// ready プローブの GPU レコード再構築。件数が高々 kMaxProbes × 96B なので毎フレーム upload で足りる
		// (TGpuUploadArray はリング多重化済み = 毎フレームでも安全)。
		_packed.clear();
		for (ReflectionProbeEntry& entry : _probes)
		{
			entry.ready = entry.captured;
			if (entry.ready)
			{
				_packed.push_back(BuildGpuRecord(entry));
			}
		}

		// **影響サイズ降順**にソートする(ネスト対応)。シェーダは配列順にペインターズ合成
		// (lerp で後勝ち)するので、大きいプローブ→小さいプローブの順に置けば「部屋プローブの内側の
		// 小プローブが勝つ」が自然に成立する。サイズ = 概算包含半径(Sphere=influenceRadius /
		// Box=halfExtents の長さ)。
		const auto boundingRadius = [](const GpuReflectionProbe& probe)
		{
			if ((probe.shapeAndMips & 0xFF) == 0)
			{
				return probe.influenceRadius;
			}
			const float x{ probe.boxHalfExtents[0] };
			const float y{ probe.boxHalfExtents[1] };
			const float z{ probe.boxHalfExtents[2] };
			return std::sqrt(x * x + y * y + z * z);
		};
		std::sort(_packed.begin(), _packed.end(),
			[&](const GpuReflectionProbe& a, const GpuReflectionProbe& b)
			{
				return boundingRadius(a) > boundingRadius(b);
			});
		_gpu.Upload(_packed.data(), static_cast<uint32_t>(_packed.size()));
	}

	RGTextureHandle ReflectionProbeFeature::BeginCapture(RenderGraph& graph)
	{
		return graph.ImportTexture(u8"ReflectionProbeSourceCubemap", _sourceCubemap,
			_device.GetTextureDesc(_sourceCubemap), rhi::PipelineAccess::Undefined, rhi::PipelineAccess::SrvCompute);
	}

	RGTextureHandle ReflectionProbeFeature::AddFaceCopyPass(RenderGraph& graph, uint32_t faceIndex,
		RGTextureHandle litColor, RGTextureHandle depth, uint32_t skyCubeSrv, RGTextureHandle sourceCube)
	{
		struct FaceCopyPassData
		{
			RGTextureSRV litColor{};
			RGTextureSRV depth{};
			RGTextureUAV outputCube{};
		};
		(void)graph.AddComputePass<FaceCopyPassData>(
			u8"ReflectionProbeFaceCopy",
			[&](ComputePassBuilder& builder, FaceCopyPassData& passData)
			{
				passData.litColor = builder.Read(graph.CreateSRV(litColor));
				passData.depth = builder.Read(graph.CreateSRV(depth));
				passData.outputCube = builder.Write(graph.CreateUAV(sourceCube));
			},
			[device = &_device, pipeline = _faceCopyPipeline, faceIndex, skyCubeSrv, faceSize = _cubemapSize](
				const RenderGraphRegistry& registry, const FaceCopyPassData& passData, rhi::CommandContext& commandContext)
			{
				shadergen::gProbeFaceCopyCB constants{};
				constants.litColorIndex = registry.GetSrvIndex(passData.litColor);
				constants.depthIndex = registry.GetSrvIndex(passData.depth);
				constants.skyCubeIndex = skyCubeSrv;
				constants.outputUavIndex = registry.GetUavIndex(passData.outputCube);
				constants.faceIndex = faceIndex;
				constants.faceSize = faceSize;
				commandContext.SetPipeline(pipeline);
				UploadPassConstants(*device, commandContext, constants);
				commandContext.Dispatch((faceSize + 7) / 8, (faceSize + 7) / 8, 1);
			});
		return sourceCube;
	}

	void ReflectionProbeFeature::FinishCapture(RenderGraph& graph, RGTextureHandle sourceCube,
		const ReflectionProbeHandle handle)
	{
		ReflectionProbeEntry* entry{ _probes.get(handle) };
		if (entry == nullptr)
		{
			return; // キャプチャ中に解放された(パスは積まず捨てる)
		}

		// スクラッチは全 mip を書き換えるので Undefined import。圧縮 CS が SrvCompute で読むだけ。
		const RGTextureHandle prefiltered{ graph.ImportTexture(u8"ReflectionProbePrefilterScratch", _prefilteredScratch,
			_device.GetTextureDesc(_prefilteredScratch), rhi::PipelineAccess::Undefined, rhi::PipelineAccess::SrvCompute) };
		const RGBufferHandle shBuffer{ graph.ImportBuffer(u8"ReflectionProbeIrradianceSh", entry->irradianceSh,
			_device.GetBufferDesc(entry->irradianceSh), rhi::PipelineAccess::Undefined, rhi::PipelineAccess::SrvPixel) };

		// ---- SH9(単一グループの縮約。SkyLightCapture の CS を共用)。 ----
		struct IrradiancePassData
		{
			RGTextureSRV sourceCube{};
			RGBufferWriteAccess outputSh{};
		};
		(void)graph.AddComputePass<IrradiancePassData>(
			u8"ReflectionProbeIrradianceSh",
			[&](ComputePassBuilder& builder, IrradiancePassData& passData)
			{
				passData.sourceCube = builder.Read(graph.CreateSRV(sourceCube));
				passData.outputSh = builder.Write(shBuffer, rhi::PipelineAccess::UavCompute);
			},
			[device = &_device, pipeline = _irradianceShPipeline, sourceCubeSrv = _sourceCubemapSrv](
				const RenderGraphRegistry& registry, const IrradiancePassData& passData, rhi::CommandContext& commandContext)
			{
				shadergen::gSkyCaptureCB constants{};
				constants.sourceCubeSrvIndex = sourceCubeSrv;
				constants.sourceScale = 1.0f; // 回転なし・等倍(0 のままだと SH が全部 0 = プローブが真っ黒)
				constants.outputUavIndex = registry.GetUavIndex(passData.outputSh);
				commandContext.SetPipeline(pipeline);
				UploadPassConstants(*device, commandContext, constants);
				commandContext.Dispatch(1, 1, 1);
			});

		// ---- GGX プリフィルタ(ミップごとに 1 パス。roughness = mip/(mips-1))→ スクラッチへ。 ----
		struct PrefilterPassData
		{
			RGTextureSRV sourceCube{};
			RGTextureUAV outputCube{};
		};
		for (uint32_t mip{ 0 }; mip < _prefilteredMipCount; ++mip)
		{
			(void)graph.AddComputePass<PrefilterPassData>(
				u8"ReflectionProbePrefilter",
				[&](ComputePassBuilder& builder, PrefilterPassData& passData)
				{
					passData.sourceCube = builder.Read(graph.CreateSRV(sourceCube));
					passData.outputCube = builder.Write(graph.CreateUAV(prefiltered,
						RGTextureSubresourceRange::Mip(static_cast<uint16_t>(mip))));
				},
				[device = &_device, pipeline = _prefilterPipeline, mip, sourceCubeSrv = _sourceCubemapSrv,
				cubemapSize = _cubemapSize, mipCount = _prefilteredMipCount](
					const RenderGraphRegistry& registry, const PrefilterPassData& passData, rhi::CommandContext& commandContext)
				{
					const uint32_t mipSize{ cubemapSize >> mip };
					shadergen::gSkyCaptureCB constants{};
					constants.sourceCubeSrvIndex = sourceCubeSrv;
					constants.sourceScale = 1.0f; // 同上(プリフィルタも sourceScale を掛ける)
					constants.outputUavIndex = registry.GetUavIndex(passData.outputCube);
					constants.mipSize = mipSize;
					constants.roughness = static_cast<float>(mip) / static_cast<float>(mipCount - 1);
					commandContext.SetPipeline(pipeline);
					UploadPassConstants(*device, commandContext, constants);
					commandContext.Dispatch((mipSize + 7) / 8, (mipSize + 7) / 8, 6);
				});
		}

		// ---- スクラッチ → このプローブの BC6H キューブへ圧縮(one-shot = 品質プリセット)。 ----
		(void)_bc6hCompress->AddCubeCompressPasses(graph, prefiltered,
			entry->prefilteredCubemapBc6h, _cubemapSize, _prefilteredMipCount, /*highQuality*/ true);

		entry->captured = true;
	}
}
