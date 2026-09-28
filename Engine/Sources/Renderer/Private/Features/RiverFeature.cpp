#include <ZnRenderer/RiverFeature.h>
#include <ZnRenderer/ShaderLibrary.h>
#include <ZnRenderer/PsoCache.h>
#include <ZnRenderer/MaterialShaderCache.h>
#include <ZnRenderer/MaterialSystem.h>
#include <ZnRenderCore/GpuUploadManager.h>
#include <ZnMeshCook/RenderMesh.h>
#include <ZnRhi/Rhi.h>
#include <ZnCore/Logging/Log.h>
#include <ZnCore/Tasks/TaskSystem.h>
#include <algorithm>
#include <atomic>
#include <chrono>
#include <cfloat>
#include <cmath>
#include <cstring>

namespace zen
{
	/** 流れの焼き 1 回分(ワーカーが結果を書き、done を立てる。feature が消えてもジョブは自分の入力を持つので安全)。 */
	struct RiverFlowBakeJob final
	{
		RiverFlowDomain domain{};
		std::vector<RiverRibbonSample> samples{};
		std::atomic<bool> cancel{ false };
		std::atomic<bool> done{ false };
		RiverFlowTexture texture{};
		uint32_t steps{ 0 };
		uint32_t fluidCells{ 0 };
		bool unstable{ false };
		float meanFoam{ 0.0f }, shearActive{ 0.0f }, steepActive{ 0.0f }, maxShear{ 0.0f }, maxSteep{ 0.0f };
		double milliseconds{ 0.0 };
		TaskHandle task{};

		void Run()
		{
			const auto start{ std::chrono::steady_clock::now() };
			const RiverFlowBakeSettings& settings{ RiverFeature::FlowBakeSettings() };
			const RiverFlowField field{ SolveRiverFlow(domain, settings, &cancel) };
			if (!field.cancelled && !field.Empty())
			{
				texture = ResampleRiverFlow(domain, field, Span<const RiverRibbonSample>{ samples.data(), samples.size() }, settings);
			}
			steps = field.steps;
			fluidCells = field.fluidCells;
			unstable = field.unstable;
			meanFoam = field.meanFoam;
			shearActive = field.shearActive;
			steepActive = field.steepActive;
			maxShear = field.maxShear;
			maxSteep = field.maxSteep;
			milliseconds = std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - start).count();
			done.store(true, std::memory_order_release);
		}
	};

	namespace
	{
		ZEN_DEFINE_LOG_CATEGORY_STATIC(LogRiver, Info, All);

		[[nodiscard]] bool SameSamples(const std::vector<RiverRibbonSample>& a, Span<const RiverRibbonSample> b)
		{
			if (a.size() != b.size())
			{
				return false;
			}
			for (size_t i = 0; i < a.size(); ++i)
			{
				if (std::memcmp(&a[i], &b[i], sizeof(RiverRibbonSample)) != 0)
				{
					return false;
				}
			}
			return true;
		}
	}

	RenderMeshData RiverFeature::BuildRibbon(const Span<const RiverRibbonSample> samples)
	{
		RenderMeshData data{};
		if (samples.size() < 2)
		{
			return data;
		}
		constexpr uint32_t kAcross{ kAcrossSegments + 1 };
		const uint32_t sections{ static_cast<uint32_t>(samples.size()) };
		data.vertices.resize(static_cast<size_t>(sections) * kAcross);
		data.indices.reserve(static_cast<size_t>(sections - 1) * kAcrossSegments * 6);
		float boundsMin[3]{ FLT_MAX, FLT_MAX, FLT_MAX };
		float boundsMax[3]{ -FLT_MAX, -FLT_MAX, -FLT_MAX };
		for (uint32_t s = 0; s < sections; ++s)
		{
			const RiverRibbonSample& sample{ samples[s] };
			// 流向(XZ)を正規化。退化(0)は前の断面の向き、それも無ければ +X。
			float fx{ sample.flowDir.GetX() }, fz{ sample.flowDir.GetZ() };
			float len{ std::sqrt(fx * fx + fz * fz) };
			if (len < 1.0e-6f)
			{
				if (s > 0)
				{
					const StaticMeshVertex& prev{ data.vertices[static_cast<size_t>(s - 1) * kAcross] };
					fx = prev.tangent[0];
					fz = prev.tangent[2];
				}
				else
				{
					fx = 1.0f;
					fz = 0.0f;
				}
				len = std::sqrt(fx * fx + fz * fz);
				if (len < 1.0e-6f) { fx = 1.0f; fz = 0.0f; len = 1.0f; }
			}
			fx /= len;
			fz /= len;
			// right = Y × flow = (flow.z, 0, −flow.x)。flow × right = +Y = 地形格子と同じ巻きで表が上。
			const float rx{ fz }, rz{ -fx };
			const float cx{ sample.position.GetX() }, cy{ sample.position.GetY() }, cz{ sample.position.GetZ() };
			const float half{ (std::max)(sample.halfWidth, 0.0f) };
			for (uint32_t a = 0; a < kAcross; ++a)
			{
				const float u{ -1.0f + 2.0f * static_cast<float>(a) / static_cast<float>(kAcrossSegments) };
				StaticMeshVertex& v{ data.vertices[static_cast<size_t>(s) * kAcross + a] };
				v.position[0] = cx + rx * (u * half);
				v.position[1] = cy;
				v.position[2] = cz + rz * (u * half);
				v.normal[0] = 0.0f;
				v.normal[1] = 1.0f;
				v.normal[2] = 0.0f;
				v.uv[0] = u;
				v.uv[1] = sample.distance;
				v.tangent[0] = fx;
				v.tangent[1] = 0.0f;
				v.tangent[2] = fz;
				v.tangent[3] = 1.0f;
				for (int k = 0; k < 3; ++k)
				{
					boundsMin[k] = (std::min)(boundsMin[k], v.position[k]);
					boundsMax[k] = (std::max)(boundsMax[k], v.position[k]);
				}
			}
		}
		for (uint32_t s = 0; s + 1 < sections; ++s)
		{
			for (uint32_t a = 0; a < kAcrossSegments; ++a)
			{
				// i0 = (across a, section s)、i1 = +across(= +x 側)、i2 = +section(= 流向 = +z 側)。
				// (i0, i2, i3) / (i0, i3, i1) = 地形格子(GridTopology)と同じ巻き = 表が +Y。
				const uint32_t i0{ s * kAcross + a };
				const uint32_t i1{ i0 + 1 };
				const uint32_t i2{ i0 + kAcross };
				const uint32_t i3{ i2 + 1 };
				data.indices.push_back(i0);
				data.indices.push_back(i2);
				data.indices.push_back(i3);
				data.indices.push_back(i0);
				data.indices.push_back(i3);
				data.indices.push_back(i1);
			}
		}
		// 量子化の範囲(位置 int16。高さは断面で一定なので Y の範囲が 0 でもよいが、step が 0 にならないよう少し持つ)。
		for (int k = 0; k < 3; ++k)
		{
			if (boundsMax[k] - boundsMin[k] < 0.01f)
			{
				boundsMin[k] -= 0.5f;
				boundsMax[k] += 0.5f;
			}
		}
		data.boundsMin = Vector3f{ boundsMin[0], boundsMin[1], boundsMin[2] };
		data.boundsMax = Vector3f{ boundsMax[0], boundsMax[1], boundsMax[2] };
		StaticMeshSubMesh subMesh{};
		subMesh.firstIndex = 0;
		subMesh.indexCount = static_cast<uint32_t>(data.indices.size());
		subMesh.materialSlot = 0;
		data.subMeshes.push_back(subMesh);
		return data;
	}

	RiverFeature::RiverFeature(rhi::Device& device, GpuUploadManager& uploads, ShaderLibrary& shaders, PsoCache& /*psoCache*/,
		MaterialShaderCache& materialShaders, MaterialSystem& materials, MeshFeature& meshFeature)
		: _device{ device }
		, _uploads{ uploads }
		, _materials{ materials }
		, _meshFeature{ meshFeature }
	{
		_forwardPipeline = materialShaders.GetOrCreate("zen-river-forward",
			shaders.GetBytecode("Passes.RiverForward", "PsRiverForward"), MaterialVertexPath::WaterForward,
			shaders.GetBytecode("Passes.RiverForward", "VsRiverWater"));

		rhi::BufferDesc bufferDesc{};
		bufferDesc.sizeInBytes = kParamsBufferBytes;
		bufferDesc.usage = rhi::BufferUsage::ShaderResource | rhi::BufferUsage::CopyDst;
		bufferDesc.memory = rhi::MemoryAccess::GpuOnly;
		bufferDesc.debugName = u8"RiverParams";
		_paramsBuffer = _device.CreateBuffer(bufferDesc);
		_paramsSrv = _device.GetSrvIndex(_paramsBuffer);

		// スロットブロックは全部ここで登録する(海と同じ理由: Flush 後の追記になるとそのフレームの PS が magic 不一致)。
		_slotParamOffsets.reserve(kMaxRivers);
		_slotUsed.assign(kMaxRivers, false);
		for (uint32_t slotIndex{ 0 }; slotIndex < kMaxRivers; ++slotIndex)
		{
			OceanSlotParamsGpu params{};
			params.slot = slotIndex;
			params.paramsSrv = _paramsSrv;
			params.magic = kRiverSlotMagic;
			_slotParamOffsets.push_back(_materials.RegisterBlock(
				Span<const std::byte>{ reinterpret_cast<const std::byte*>(&params), sizeof(params) }));
		}
	}

	RiverFeature::~RiverFeature()
	{
		for (RiverInstance& instance : _instances)
		{
			CancelFlowBake(instance);
			ReleaseMesh(instance);
			ReleaseFlowTexture(instance);
		}
		if (_paramsBuffer.IsValid())
		{
			_device.DestroyBuffer(_paramsBuffer);
		}
	}

	uint32_t RiverFeature::AcquireSlot()
	{
		for (uint32_t i = 0; i < kMaxRivers; ++i)
		{
			if (!_slotUsed[i])
			{
				_slotUsed[i] = true;
				return i;
			}
		}
		return 0xFFFFFFFFu;
	}

	const RiverFlowBakeSettings& RiverFeature::FlowBakeSettings() noexcept
	{
		static const RiverFlowBakeSettings settings{};
		return settings;
	}

	RiverHandle RiverFeature::Acquire(const RiverSettings& settings, const Span<const RiverRibbonSample> samples, const uint32_t pickingId,
		RiverFlowDomain flowDomain)
	{
		const uint32_t slot{ AcquireSlot() };
		if (slot == 0xFFFFFFFFu)
		{
			ZEN_LOG(LogRiver, Warning, u8"川の予算({Max} 本)を超えたので描画しません", kMaxRivers);
			return RiverHandle{};
		}
		RiverInstance instance{};
		instance.settings = settings;
		instance.samples.assign(samples.begin(), samples.end());
		instance.slot = slot;
		instance.pickingId = pickingId;
		const RiverHandle handle{ _instances.emplace(std::move(instance)) };
		if (RiverInstance* stored{ _instances.get(handle) })
		{
			RebuildMesh(*stored);
			RequestFlowBake(*stored, std::move(flowDomain));
		}
		return handle;
	}

	void RiverFeature::SetSettings(const RiverHandle handle, const RiverSettings& settings)
	{
		if (RiverInstance* instance{ _instances.get(handle) })
		{
			instance->settings = settings; // パラメータはヘッダ upload(毎グラフ)で届く = メッシュは触らない
		}
	}

	void RiverFeature::SetRibbon(const RiverHandle handle, const Span<const RiverRibbonSample> samples, RiverFlowDomain flowDomain)
	{
		RiverInstance* instance{ _instances.get(handle) };
		if (instance == nullptr)
		{
			return;
		}
		if (!SameSamples(instance->samples, samples))
		{
			instance->samples.assign(samples.begin(), samples.end());
			RebuildMesh(*instance);
		}
		// 帯が同じでも川底(岩を盛った等)が変われば焼き直す。指紋が同じなら何もしない。
		RequestFlowBake(*instance, std::move(flowDomain));
	}

	void RiverFeature::SetSelected(const RiverHandle handle, const bool selected)
	{
		if (RiverInstance* instance{ _instances.get(handle) })
		{
			instance->selected = selected;
			_meshFeature.SetSelected(instance->mesh, selected);
		}
	}

	void RiverFeature::Release(const RiverHandle handle)
	{
		if (RiverInstance* instance{ _instances.get(handle) })
		{
			CancelFlowBake(*instance);
			ReleaseMesh(*instance);
			ReleaseFlowTexture(*instance);
			if (instance->slot < kMaxRivers)
			{
				_slotUsed[instance->slot] = false;
			}
			_instances.erase(handle);
		}
	}

	void RiverFeature::ReleaseMesh(RiverInstance& instance)
	{
		_meshFeature.ReleaseMesh(instance.mesh);
		instance.mesh = MeshHandle{};
		if (instance.resourceValid)
		{
			instance.resource.Destroy(_device);
			instance.resourceValid = false;
		}
	}

	void RiverFeature::RebuildMesh(RiverInstance& instance)
	{
		// 先に古い帯を外す(参照中の GPU バッファは RHI の遅延破棄に任せる = 海のトポロジ差し替えと同じ)。
		ReleaseMesh(instance);
		const RenderMeshData data{ BuildRibbon(Span<const RiverRibbonSample>{ instance.samples.data(), instance.samples.size() }) };
		if (data.vertices.empty() || data.indices.empty())
		{
			return;
		}
		instance.resource = StaticMeshRenderResource::Create(_device, _uploads, data, u8"RiverRibbon");
		instance.resourceValid = instance.resource.IsValid();
		if (!instance.resourceValid)
		{
			return;
		}
		MeshMaterialBinding binding{};
		binding.water = true;
		binding.forwardPipeline = _forwardPipeline;
		binding.paramOffset = _slotParamOffsets[instance.slot];
		std::vector<MeshMaterialBinding> slots{ binding };
		instance.mesh = _meshFeature.AcquireMesh(instance.resource, std::move(slots), Matrix44f::Identity);
		_meshFeature.SetPickingId(instance.mesh, instance.pickingId);
		_meshFeature.SetSelected(instance.mesh, instance.selected);
	}

	void RiverFeature::RequestFlowBake(RiverInstance& instance, RiverFlowDomain&& domain)
	{
		if (domain.Empty())
		{
			return; // 入力なし = 今の流れ(あれば)のまま
		}
		const uint64_t hash{ domain.Hash() };
		if (hash == instance.flowHash)
		{
			return;
		}
		CancelFlowBake(instance); // 古い入力の焼きは捨てる(走っていれば 32 ステップ以内に抜ける)
		instance.flowHash = hash;
		auto job{ std::make_shared<RiverFlowBakeJob>() };
		job->domain = std::move(domain);
		job->samples = instance.samples;
		instance.bake = job;
		if (_tasks != nullptr)
		{
			job->task = _tasks->Launch(TaskDesc{ .name = u8"RiverFlowBake" }, [job]() { job->Run(); });
		}
		else
		{
			job->Run();
		}
	}

	void RiverFeature::CancelFlowBake(RiverInstance& instance)
	{
		if (instance.bake)
		{
			instance.bake->cancel.store(true, std::memory_order_relaxed);
			instance.bake.reset();
		}
		instance.flowHash = 0;
	}

	void RiverFeature::ReleaseFlowTexture(RiverInstance& instance)
	{
		if (instance.flowTexture.IsValid())
		{
			_uploads.CancelPendingTexture(instance.flowTexture);
			_device.DestroyTexture(instance.flowTexture);
		}
		instance.flowTexture = {};
		instance.flowSrv = 0xFFFFFFFFu;
	}

	void RiverFeature::PumpFlowBakes()
	{
		for (RiverInstance& instance : _instances)
		{
			if (!instance.bake || !instance.bake->done.load(std::memory_order_acquire))
			{
				continue;
			}
			const std::shared_ptr<RiverFlowBakeJob> job{ std::move(instance.bake) };
			instance.bake.reset();
			const RiverFlowTexture& texture{ job->texture };
			ZEN_LOG(LogRiver, Info, u8"River flow bake: {Cells} cells x {Steps} steps -> {Columns}x{Rows} ({Ms} ms) unstable={Unstable}"
				u8" foam mean={Foam} shear>min={Shear} (max {MaxShear}/m) steep>min={Steep} (max {MaxSteep})",
				job->fluidCells, job->steps, texture.columns, texture.rows, static_cast<uint32_t>(job->milliseconds), job->unstable ? 1 : 0,
				job->meanFoam, job->shearActive, job->maxShear, job->steepActive, job->maxSteep);
			if (texture.Empty())
			{
				continue; // 流体セルなし = 解析の流れのまま
			}
			ReleaseFlowTexture(instance);
			rhi::TextureCreateDesc desc{};
			desc.width = texture.columns;
			desc.height = texture.rows;
			desc.format = rhi::TextureFormat::R32G32B32A32_Float;
			desc.usage = rhi::TextureUsage::ShaderResource | rhi::TextureUsage::CopyDestination;
			desc.debugName = u8"RiverFlow";
			instance.flowTexture = _device.CreateTexture(desc);
			if (!instance.flowTexture.IsValid())
			{
				continue;
			}
			instance.flowSrv = _device.GetSrvIndex(instance.flowTexture);
			instance.flowUScale = texture.uScale;
			instance.flowVScale = texture.vScale;
			instance.flowVBias = texture.vBias;
			_uploads.UploadTexture(instance.flowTexture, 0, 0, Span<const std::byte>{
				reinterpret_cast<const std::byte*>(texture.texels.data()), texture.texels.size() * sizeof(float) });
		}
	}

	void RiverFeature::WaitForFlowBakes()
	{
		for (RiverInstance& instance : _instances)
		{
			if (instance.bake && instance.bake->task.IsValid())
			{
				instance.bake->task.Wait();
			}
		}
		PumpFlowBakes();
	}

	bool RiverFeature::HasFlowTexture(const RiverHandle handle) const
	{
		const RiverInstance* instance{ _instances.get(handle) };
		return instance != nullptr && instance->flowSrv != 0xFFFFFFFFu;
	}

	void RiverFeature::UploadParams()
	{
		if (_instances.empty())
		{
			return;
		}
		PumpFlowBakes();
		std::byte bytes[kParamsBufferBytes]{};
		OceanParamsHeaderGpu header{};
		// FFT の SRV は無効(川は SampleOceanSurface を呼ばない)。forward 入力は海と同じ。
		header.derivsSrv0 = header.derivsSrv1 = header.derivsSrv2 = header.derivsSrv3 = 0xFFFFFFFFu;
		header.displacementSrv0 = header.displacementSrv1 = header.displacementSrv2 = header.displacementSrv3 = 0xFFFFFFFFu;
		header.foamSrv = 0xFFFFFFFFu;
		header.invPatch0 = header.invPatch1 = header.invPatch2 = header.invPatch3 = 1.0f;
		header.patch0 = 1.0f;
		header.simResolution = 1.0f;
		header.simResolution3 = 1.0f;
		header.slotCount = kMaxRivers;
		header.debugView = 0;
		header.sceneColorCopySrv = _forwardInputs.sceneColorCopySrv;
		header.sceneDepthCopySrv = _forwardInputs.sceneDepthCopySrv;
		header.dirLightBufferSrv = _forwardInputs.dirLightBufferSrv;
		header.dirLightCount = _forwardInputs.dirLightCount;
		header.skyShSrv = _forwardInputs.skyShSrv;
		header.prefilteredEnvSrv = _forwardInputs.prefilteredEnvSrv;
		header.envBrdfLutSrv = _forwardInputs.envBrdfLutSrv;
		header.prefilteredMipCount = _forwardInputs.prefilteredMipCount;
		header.cameraNear = _forwardInputs.cameraNear;
		header.refractionStrength = 1.0f;
		header.absorptionScale = 1.0f;
		header.sssStrength = 1.0f;
		header.materialParamOffset = 0xFFFFFFFFu;
		header.sunTransmittance[0] = _forwardInputs.sunTransmittance[0];
		header.sunTransmittance[1] = _forwardInputs.sunTransmittance[1];
		header.sunTransmittance[2] = _forwardInputs.sunTransmittance[2];
		header.foamCoverage = 1.0f;
		header.foamInvCoverage = 1.0f;
		header.foamThreshold = 1.0f;
		header.foamSoftness = 1.0f;
		header.foamInvHeightBound = 0.0f; // crest = 0.5(平均)固定
		header.foamValid = 0;
		header.orthoFar = _forwardInputs.orthoFar;
		header.orthoRange = _forwardInputs.orthoRange;
		header.fogVolumeSrv = _forwardInputs.fogVolumeSrv;
		header.fogMaxDistance = _forwardInputs.fogMaxDistance;
		header.windDirX = 1.0f;
		header.windDirZ = 0.0f;
		header.foamSharpen = 1.0f;
		header.foamCrestBias = 0.0f;
		std::memcpy(bytes, &header, sizeof(header));
		for (const RiverInstance& instance : _instances)
		{
			if (instance.slot >= kMaxRivers)
			{
				continue;
			}
			const RiverSettings& s{ instance.settings };
			RiverParamsGpu params{};
			params.scatterR = s.scatterColor[0];
			params.scatterG = s.scatterColor[1];
			params.scatterB = s.scatterColor[2];
			params.roughness = s.roughness;
			params.absorptionR = s.absorption[0];
			params.absorptionG = s.absorption[1];
			params.absorptionB = s.absorption[2];
			params.flowSpeed = s.flowSpeed;
			params.rippleScale = s.rippleScale;
			params.rippleStrength = s.rippleStrength;
			params.foamBankWidth = s.foamBankWidth;
			params.foamStrength = s.foamStrength;
			params.refractionStrength = s.refractionStrength;
			params.sssStrength = s.sssStrength;
			params.rapidsSpeed = s.rapidsSpeed;
			params.flowSrv = _flowBakeEnabled ? instance.flowSrv : 0xFFFFFFFFu;
			params.flowUScale = instance.flowUScale;
			params.flowVScale = instance.flowVScale;
			params.flowVBias = instance.flowVBias;
			params.debugView = _debugView;
			std::memcpy(bytes + sizeof(OceanParamsHeaderGpu) + static_cast<size_t>(instance.slot) * sizeof(RiverParamsGpu), &params, sizeof(params));
		}
		_uploads.UploadBuffer(_paramsBuffer, 0, Span<const std::byte>{ bytes, sizeof(bytes) });
	}
}
