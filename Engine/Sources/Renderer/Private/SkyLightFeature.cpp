#include <ZnRenderer/SkyLightFeature.h>
#include <ZnRenderer/ShaderLibrary.h>
#include <ZnRenderCore/PassConstants.h>
#include <ZnRenderCore/RenderGraph/RenderGraph.h>
#include <ZnRhi/Rhi.h>
// パス定数(b2)の生成ミラー(レイアウトは static_assert 済み)。
#include <Passes/EnvBrdfLut.CsEnvBrdfLut.g.h>
#include <Passes/SkyLightCapture.CsEquirectToCube.g.h>
#include <Passes/SkyLightCapture.CsSkyIrradianceSh.g.h>
#include <Passes/SkyLightCapture.CsPrefilterEnvMap.g.h>
#include <Passes/SkyLightCapture.CsSkyViewToCube.g.h>
#include <cstring>

namespace zen
{
	SkyLightFeature::SkyLightFeature(rhi::Device& device, ShaderLibrary& shaders)
		: _device{ device }
	{
		const auto makeComputePipeline = [&](const char* package, const char* entryPoint, const char8_t* debugName)
		{
			rhi::ComputePipelineDesc desc{};
			desc.computeShader = shaders.GetBytecode(package, entryPoint);
			desc.debugName = debugName;
			return device.CreateComputePipeline(desc);
		};
		_envBrdfPipeline = makeComputePipeline("Passes.EnvBrdfLut", "CsEnvBrdfLut", u8"EnvBrdfLutPipeline");
		_equirectToCubePipeline = makeComputePipeline("Passes.SkyLightCapture", "CsEquirectToCube", u8"SkyLightEquirectToCubePipeline");
		_irradianceShPipeline = makeComputePipeline("Passes.SkyLightCapture", "CsSkyIrradianceSh", u8"SkyLightIrradianceShPipeline");
	_skyViewToCubePipeline = makeComputePipeline("Passes.SkyLightCapture", "CsSkyViewToCube", u8"SkyLightSkyViewToCubePipeline");
		_prefilterPipeline = makeComputePipeline("Passes.SkyLightCapture", "CsPrefilterEnvMap", u8"SkyLightPrefilterPipeline");

		// 環境 BRDF LUT(永続。初回フレームに一度だけ焼き、以後は bindless SRV で読むだけ)。
		rhi::TextureCreateDesc lutDesc{};
		lutDesc.width = kEnvBrdfLutWidth;
		lutDesc.height = kEnvBrdfLutHeight;
		lutDesc.format = rhi::TextureFormat::R16G16_Float;
		lutDesc.usage = rhi::TextureUsage::UnorderedAccess | rhi::TextureUsage::ShaderResource;
		lutDesc.debugName = u8"Passes.EnvBrdfLut";
		_envBrdfLut = device.CreateTexture(lutDesc);

		// 環境キューブマップ(equirect からの変換先。SH/プリフィルタのソース)。
		rhi::TextureCreateDesc cubeDesc{};
		cubeDesc.width = kEnvCubemapSize;
		cubeDesc.height = kEnvCubemapSize;
		cubeDesc.depthOrArraySize = 6;
		cubeDesc.format = rhi::TextureFormat::R16G16B16A16_Float;
		cubeDesc.usage = rhi::TextureUsage::UnorderedAccess | rhi::TextureUsage::ShaderResource;
		cubeDesc.debugName = u8"SkyLightSourceCubemap";
		_sourceCubemap = device.CreateTexture(cubeDesc);

		// TextureCube ビュー(既定 SRV は 2DArray)。永続テクスチャなのでビュー index は安定=一度取得して保持。
		const rhi::TextureViewDesc cubeView{ .dimension = rhi::TextureViewDimension::TextureCube };
		_sourceCubemapSrv = device.GetSrvIndex(_sourceCubemap, cubeView);

		// GGX プリフィルタ済みキューブマップ(ミップ = roughness)。
		cubeDesc.numMipLevels = static_cast<uint8_t>(kPrefilteredMipCount);
		cubeDesc.debugName = u8"SkyLightPrefilteredCubemap";
		_prefilteredCubemap = device.CreateTexture(cubeDesc);
		_prefilteredCubemapSrv = device.GetSrvIndex(_prefilteredCubemap, cubeView);

		// 放射照度 SH9(float4 × 9 = 144B。raw UAV 書き・raw SRV 読み)。
		rhi::BufferDesc shDesc{};
		shDesc.sizeInBytes = 9 * 16;
		shDesc.usage = rhi::BufferUsage::UnorderedAccess | rhi::BufferUsage::ShaderResource;
		shDesc.memory = rhi::MemoryAccess::GpuOnly;
		shDesc.debugName = u8"SkyLightIrradianceSh";
		_irradianceSh = device.CreateBuffer(shDesc);
	}

	SkyLightFeature::~SkyLightFeature()
	{
		if (_irradianceSh.IsValid()) { _device.DestroyBuffer(_irradianceSh); }
		if (_prefilteredCubemap.IsValid()) { _device.DestroyTexture(_prefilteredCubemap); }
		if (_sourceCubemap.IsValid()) { _device.DestroyTexture(_sourceCubemap); }
		if (_envBrdfLut.IsValid()) { _device.DestroyTexture(_envBrdfLut); }
		if (_prefilterPipeline.IsValid()) { _device.DestroyPipeline(_prefilterPipeline); }
		if (_irradianceShPipeline.IsValid()) { _device.DestroyPipeline(_irradianceShPipeline); }
		if (_skyViewToCubePipeline.IsValid()) { _device.DestroyPipeline(_skyViewToCubePipeline); }
		if (_equirectToCubePipeline.IsValid()) { _device.DestroyPipeline(_equirectToCubePipeline); }
		if (_envBrdfPipeline.IsValid()) { _device.DestroyPipeline(_envBrdfPipeline); }
	}

	void SkyLightFeature::AddPasses(RenderGraph& graph)
	{
		// キャプチャ翌フレームからサンプル可能(終端 SRV 遷移がグラフ末尾のため。ヘッダ参照)。
		_readyForSampling = _captured;

		if (_envBrdfBaked)
		{
			return; // 焼き込み済み(LUT はビュー/シーン非依存。SrvPixel 状態で安定)
		}
		_envBrdfBaked = true;

		// 永続テクスチャを import して 1 回だけ焼く。終了状態を SrvPixel にしておけば、
		// 以後の消費(ライティング PS)は import もバリアも不要で bindless 読みできる。
		const RGTextureHandle lut{ graph.ImportTexture(u8"Passes.EnvBrdfLut", _envBrdfLut,
			_device.GetTextureDesc(_envBrdfLut), rhi::PipelineAccess::Undefined, rhi::PipelineAccess::SrvPixel) };

		struct EnvBrdfPassData
		{
			RGTextureHandle output{};
		};
		(void)graph.AddComputePass<EnvBrdfPassData>(
			u8"Passes.EnvBrdfLut",
			[&](RenderGraphBuilder& builder, EnvBrdfPassData& passData)
			{
				passData.output = builder.Write(lut, rhi::PipelineAccess::UavCompute);
				builder.SideEffect(); // 出力はグラフ内で消費されない(永続 LUT)= カリングさせない
			},
			[device = &_device, pipeline = _envBrdfPipeline](
				const RenderGraphRegistry& registry, const EnvBrdfPassData& passData, rhi::CommandContext& commandContext)
			{
				generated::targets::windows_dx12::gEnvBrdfConstantsCB constants{};
				constants.outputUavIndex = device->GetUavIndex(registry.GetTexture(passData.output));
				constants.lutWidth = kEnvBrdfLutWidth;
				constants.lutHeight = kEnvBrdfLutHeight;
				commandContext.SetPipeline(pipeline);
				UploadPassConstants(*device, commandContext, constants);
				commandContext.Dispatch(
					(kEnvBrdfLutWidth + 7) / 8,
					(kEnvBrdfLutHeight + 7) / 8, 1);
			});
	}

	void SkyLightFeature::CaptureFromEquirect(RenderGraph& graph, uint32_t equirectSrv)
	{
		_captured = true;

		// 永続リソースを import(キャプチャ時のみ graph 管理下でバリアを引く。終了状態は SRV 安定)。
		const RGTextureHandle sourceCube{ graph.ImportTexture(u8"SkyLightSourceCubemap", _sourceCubemap,
			_device.GetTextureDesc(_sourceCubemap), rhi::PipelineAccess::Undefined, rhi::PipelineAccess::SrvCompute) };
		const RGTextureHandle prefiltered{ graph.ImportTexture(u8"SkyLightPrefilteredCubemap", _prefilteredCubemap,
			_device.GetTextureDesc(_prefilteredCubemap), rhi::PipelineAccess::Undefined, rhi::PipelineAccess::SrvPixel) };
		const RGBufferHandle shBuffer{ graph.ImportBuffer(u8"SkyLightIrradianceSh", _irradianceSh,
			_device.GetBufferDesc(_irradianceSh), rhi::PipelineAccess::Undefined, rhi::PipelineAccess::SrvPixel) };

		// ---- 1) equirect → 環境キューブマップ。 ----
		struct EquirectPassData
		{
			RGTextureHandle outputCube{};
		};
		const EquirectPassData& equirectPass{ graph.AddComputePass<EquirectPassData>(
			u8"SkyLightEquirectToCube",
			[&](RenderGraphBuilder& builder, EquirectPassData& passData)
			{
				// 入力 equirect は graph 管理外の永続テクスチャ(SRV 状態で安定)なのでバリア不要。
				passData.outputCube = builder.Write(sourceCube, rhi::PipelineAccess::UavCompute);
			},
			[device = &_device, pipeline = _equirectToCubePipeline, equirectSrv](
				const RenderGraphRegistry& registry, const EquirectPassData& passData, rhi::CommandContext& commandContext)
			{
				generated::targets::windows_dx12::gEquirectToCubeCB constants{};
				constants.equirectSrvIndex = equirectSrv;
				constants.outputUavIndex = device->GetUavIndex(registry.GetTexture(passData.outputCube));
				constants.faceSize = kEnvCubemapSize;
				commandContext.SetPipeline(pipeline);
				UploadPassConstants(*device, commandContext, constants);
				commandContext.Dispatch((kEnvCubemapSize + 7) / 8, (kEnvCubemapSize + 7) / 8, 6);
			}) };

		// ---- 2) ディフューズ放射照度 SH9(単一グループの縮約)。 ----
		struct IrradiancePassData
		{
			RGTextureHandle sourceCube{};
			RGBufferHandle outputSh{};
		};
		(void)graph.AddComputePass<IrradiancePassData>(
			u8"SkyLightIrradianceSh",
			[&](RenderGraphBuilder& builder, IrradiancePassData& passData)
			{
				passData.sourceCube = builder.Read(equirectPass.outputCube, rhi::PipelineAccess::SrvCompute);
				passData.outputSh = builder.Write(shBuffer, rhi::PipelineAccess::UavCompute);
				builder.SideEffect(); // 出力はグラフ内で消費されない(永続バッファ)
			},
			[device = &_device, pipeline = _irradianceShPipeline, sourceCubeSrv = _sourceCubemapSrv](
				const RenderGraphRegistry& registry, const IrradiancePassData& passData, rhi::CommandContext& commandContext)
			{
				generated::targets::windows_dx12::gIrradianceShCB constants{};
				constants.sourceCubeSrvIndex = sourceCubeSrv;
				constants.outputUavIndex = device->GetUavIndex(registry.GetBuffer(passData.outputSh));
				commandContext.SetPipeline(pipeline);
				UploadPassConstants(*device, commandContext, constants);
				commandContext.Dispatch(1, 1, 1);
			});

		// ---- 3) GGX プリフィルタ(ミップごとに 1 パス。roughness = mip/(mips-1))。 ----
		struct PrefilterPassData
		{
			RGTextureHandle sourceCube{};
			RGTextureHandle outputCube{};
		};
		RGTextureHandle prefilterTarget{ prefiltered };
		for (uint32_t mip{ 0 }; mip < kPrefilteredMipCount; ++mip)
		{
			const PrefilterPassData& pass{ graph.AddComputePass<PrefilterPassData>(
				u8"SkyLightPrefilterEnvMap",
				[&](RenderGraphBuilder& builder, PrefilterPassData& passData)
				{
					passData.sourceCube = builder.Read(equirectPass.outputCube, rhi::PipelineAccess::SrvCompute);
					passData.outputCube = builder.Write(prefilterTarget, rhi::PipelineAccess::UavCompute);
					builder.SideEffect(); // 出力はグラフ内で消費されない(永続キューブ)
				},
				[device = &_device, pipeline = _prefilterPipeline, mip, sourceCubeSrv = _sourceCubemapSrv](
					const RenderGraphRegistry& registry, const PrefilterPassData& passData, rhi::CommandContext& commandContext)
				{
					const uint32_t mipSize{ kEnvCubemapSize >> mip };
					generated::targets::windows_dx12::gPrefilterEnvMapCB constants{};
					constants.sourceCubeSrvIndex = sourceCubeSrv;
					constants.outputUavIndex = device->GetUavIndex(registry.GetTexture(passData.outputCube), mip);
					constants.mipSize = mipSize;
					constants.roughness = static_cast<float>(mip) / static_cast<float>(kPrefilteredMipCount - 1);
					commandContext.SetPipeline(pipeline);
					UploadPassConstants(*device, commandContext, constants);
					commandContext.Dispatch((mipSize + 7) / 8, (mipSize + 7) / 8, 6);
				}) };
			prefilterTarget = pass.outputCube; // 次ミップは新バージョンへ書く(WAW をグラフに追跡させる)
		}
	}


	void SkyLightFeature::CaptureFromSkyView(RenderGraph& graph, RGTextureHandle skyViewLut,
		Span<const std::byte> atmosphereConstants)
	{
		generated::targets::windows_dx12::gSkyViewToCubeCB constants{};
		if (atmosphereConstants.size() != sizeof(constants.atmosphere))
		{
			return; // レイアウト不一致(生成ミラーの版ずれ)。安全側の no-op
		}
		std::memcpy(&constants.atmosphere, atmosphereConstants.data(), sizeof(constants.atmosphere));
		_captured = true;

		const RGTextureHandle sourceCube{ graph.ImportTexture(u8"SkyLightSourceCubemap", _sourceCubemap,
			_device.GetTextureDesc(_sourceCubemap), rhi::PipelineAccess::Undefined, rhi::PipelineAccess::SrvCompute) };
		const RGTextureHandle prefiltered{ graph.ImportTexture(u8"SkyLightPrefilteredCubemap", _prefilteredCubemap,
			_device.GetTextureDesc(_prefilteredCubemap), rhi::PipelineAccess::Undefined, rhi::PipelineAccess::SrvPixel) };
		const RGBufferHandle shBuffer{ graph.ImportBuffer(u8"SkyLightIrradianceSh", _irradianceSh,
			_device.GetBufferDesc(_irradianceSh), rhi::PipelineAccess::Undefined, rhi::PipelineAccess::SrvPixel) };

		// ---- 1) SkyView LUT → 環境キューブマップ(Procedural)。 ----
		struct SkyViewPassData
		{
			RGTextureHandle skyViewLut{};
			RGTextureHandle outputCube{};
		};
		const SkyViewPassData& skyViewPass{ graph.AddComputePass<SkyViewPassData>(
			u8"SkyLightSkyViewToCube",
			[&](RenderGraphBuilder& builder, SkyViewPassData& passData)
			{
				passData.skyViewLut = builder.Read(skyViewLut, rhi::PipelineAccess::SrvCompute);
				passData.outputCube = builder.Write(sourceCube, rhi::PipelineAccess::UavCompute);
			},
			[device = &_device, pipeline = _skyViewToCubePipeline, constants](
				const RenderGraphRegistry& registry, const SkyViewPassData& passData, rhi::CommandContext& commandContext) mutable
			{
				constants.skyViewLutIndex = device->GetSrvIndex(registry.GetTexture(passData.skyViewLut));
				constants.outputUavIndex = device->GetUavIndex(registry.GetTexture(passData.outputCube));
				constants.faceSize = kEnvCubemapSize;
				commandContext.SetPipeline(pipeline);
				UploadPassConstants(*device, commandContext, constants);
				commandContext.Dispatch((kEnvCubemapSize + 7) / 8, (kEnvCubemapSize + 7) / 8, 6);
			}) };

		// ---- 2) SH9 / 3) プリフィルタ(CaptureFromEquirect と同型の尾部。共通化は将来の整理)。 ----
		struct IrradiancePassData
		{
			RGTextureHandle sourceCube{};
			RGBufferHandle outputSh{};
		};
		(void)graph.AddComputePass<IrradiancePassData>(
			u8"SkyLightIrradianceSh",
			[&](RenderGraphBuilder& builder, IrradiancePassData& passData)
			{
				passData.sourceCube = builder.Read(skyViewPass.outputCube, rhi::PipelineAccess::SrvCompute);
				passData.outputSh = builder.Write(shBuffer, rhi::PipelineAccess::UavCompute);
				builder.SideEffect();
			},
			[device = &_device, pipeline = _irradianceShPipeline, sourceCubeSrv = _sourceCubemapSrv](
				const RenderGraphRegistry& registry, const IrradiancePassData& passData, rhi::CommandContext& commandContext)
			{
				generated::targets::windows_dx12::gIrradianceShCB shConstants{};
				shConstants.sourceCubeSrvIndex = sourceCubeSrv;
				shConstants.outputUavIndex = device->GetUavIndex(registry.GetBuffer(passData.outputSh));
				commandContext.SetPipeline(pipeline);
				UploadPassConstants(*device, commandContext, shConstants);
				commandContext.Dispatch(1, 1, 1);
			});

		struct PrefilterPassData
		{
			RGTextureHandle sourceCube{};
			RGTextureHandle outputCube{};
		};
		RGTextureHandle prefilterTarget{ prefiltered };
		for (uint32_t mip{ 0 }; mip < kPrefilteredMipCount; ++mip)
		{
			const PrefilterPassData& pass{ graph.AddComputePass<PrefilterPassData>(
				u8"SkyLightPrefilterEnvMap",
				[&](RenderGraphBuilder& builder, PrefilterPassData& passData)
				{
					passData.sourceCube = builder.Read(skyViewPass.outputCube, rhi::PipelineAccess::SrvCompute);
					passData.outputCube = builder.Write(prefilterTarget, rhi::PipelineAccess::UavCompute);
					builder.SideEffect();
				},
				[device = &_device, pipeline = _prefilterPipeline, mip, sourceCubeSrv = _sourceCubemapSrv](
					const RenderGraphRegistry& registry, const PrefilterPassData& passData, rhi::CommandContext& commandContext)
				{
					const uint32_t mipSize{ kEnvCubemapSize >> mip };
					generated::targets::windows_dx12::gPrefilterEnvMapCB prefilterConstants{};
					prefilterConstants.sourceCubeSrvIndex = sourceCubeSrv;
					prefilterConstants.outputUavIndex = device->GetUavIndex(registry.GetTexture(passData.outputCube), mip);
					prefilterConstants.mipSize = mipSize;
					prefilterConstants.roughness = static_cast<float>(mip) / static_cast<float>(kPrefilteredMipCount - 1);
					commandContext.SetPipeline(pipeline);
					UploadPassConstants(*device, commandContext, prefilterConstants);
					commandContext.Dispatch((mipSize + 7) / 8, (mipSize + 7) / 8, 6);
				}) };
			prefilterTarget = pass.outputCube;
		}
	}
	uint32_t SkyLightFeature::EnvBrdfLutSrv() const
	{
		return _envBrdfLut.IsValid() ? _device.GetSrvIndex(_envBrdfLut) : rhi::InvalidBindlessIndex;
	}

	uint32_t SkyLightFeature::IrradianceShSrv() const
	{
		return _irradianceSh.IsValid() ? _device.GetSrvIndex(_irradianceSh) : rhi::InvalidBindlessIndex;
	}

	uint32_t SkyLightFeature::PrefilteredCubemapSrv() const
	{
		return _prefilteredCubemapSrv;
	}
}
