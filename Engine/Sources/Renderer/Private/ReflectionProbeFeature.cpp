#include <ZnRenderer/ReflectionProbeFeature.h>
#include <ZnRenderer/ShaderLibrary.h>
#include <ZnRenderCore/PassConstants.h>
#include <ZnRenderCore/RenderGraph/RenderGraph.h>
#include <ZnRhi/Rhi.h>

// ZenShaderCompiler 生成のパス定数ミラー(レイアウトは .g.h の static_assert が保証)。
// SH/プリフィルタは SkyLightCapture.slang の CS を共用する(ミラーもそちらの .g.h)。
#include <Passes/ReflectionProbeCapture.CsProbeFaceCopy.g.h>
#include <Passes/SkyLightCapture.CsSkyIrradianceSh.g.h>
#include <Passes/SkyLightCapture.CsPrefilterEnvMap.g.h>

namespace zen
{
	namespace shadergen = generated::targets::windows_dx12;

	ReflectionProbeFeature::ReflectionProbeFeature(rhi::Device& device, ShaderLibrary& shaders)
		: _device{ device }
	{
		const auto makeComputePipeline = [&](const char* package, const char* entryPoint, const char8_t* debugName)
		{
			rhi::ComputePipelineDesc desc{};
			desc.computeShader = shaders.GetBytecode(package, entryPoint);
			desc.debugName = debugName;
			return device.CreateComputePipeline(desc);
		};
		_faceCopyPipeline = makeComputePipeline("Passes.ReflectionProbeCapture", "CsProbeFaceCopy", u8"ProbeFaceCopyPipeline");
		_irradianceShPipeline = makeComputePipeline("Passes.SkyLightCapture", "CsSkyIrradianceSh", u8"ProbeIrradianceShPipeline");
		_prefilterPipeline = makeComputePipeline("Passes.SkyLightCapture", "CsPrefilterEnvMap", u8"ProbePrefilterPipeline");

		// ソースキューブ(面レンダリング結果 + スカイ補完の書き込み先。SH/プリフィルタの入力)。
		rhi::TextureCreateDesc cubeDesc{};
		cubeDesc.width = kCubemapSize;
		cubeDesc.height = kCubemapSize;
		cubeDesc.depthOrArraySize = 6;
		cubeDesc.format = rhi::TextureFormat::R16G16B16A16_Float;
		cubeDesc.usage = rhi::TextureUsage::UnorderedAccess | rhi::TextureUsage::ShaderResource;
		cubeDesc.debugName = u8"ReflectionProbeSourceCubemap";
		_sourceCubemap = device.CreateTexture(cubeDesc);

		const rhi::TextureViewDesc cubeView{ .dimension = rhi::TextureViewDimension::TextureCube };
		_sourceCubemapSrv = device.GetSrvIndex(_sourceCubemap, cubeView);

		cubeDesc.numMipLevels = static_cast<uint8_t>(kPrefilteredMipCount);
		cubeDesc.debugName = u8"ReflectionProbePrefilteredCubemap";
		_prefilteredCubemap = device.CreateTexture(cubeDesc);
		_prefilteredCubemapSrv = device.GetSrvIndex(_prefilteredCubemap, cubeView);

		rhi::BufferDesc shDesc{};
		shDesc.sizeInBytes = 9 * 16; // float4 × 9
		shDesc.usage = rhi::BufferUsage::UnorderedAccess | rhi::BufferUsage::ShaderResource;
		shDesc.memory = rhi::MemoryAccess::GpuOnly;
		shDesc.debugName = u8"ReflectionProbeIrradianceSh";
		_irradianceSh = device.CreateBuffer(shDesc);
	}

	ReflectionProbeFeature::~ReflectionProbeFeature()
	{
		if (_irradianceSh.IsValid()) { _device.DestroyBuffer(_irradianceSh); }
		if (_prefilteredCubemap.IsValid()) { _device.DestroyTexture(_prefilteredCubemap); }
		if (_sourceCubemap.IsValid()) { _device.DestroyTexture(_sourceCubemap); }
		if (_prefilterPipeline.IsValid()) { _device.DestroyPipeline(_prefilterPipeline); }
		if (_irradianceShPipeline.IsValid()) { _device.DestroyPipeline(_irradianceShPipeline); }
		if (_faceCopyPipeline.IsValid()) { _device.DestroyPipeline(_faceCopyPipeline); }
	}

	RGTextureHandle ReflectionProbeFeature::BeginCapture(RenderGraph& graph)
	{
		_captured = true;
		return graph.ImportTexture(u8"ReflectionProbeSourceCubemap", _sourceCubemap,
			_device.GetTextureDesc(_sourceCubemap), rhi::PipelineAccess::Undefined, rhi::PipelineAccess::SrvCompute);
	}

	RGTextureHandle ReflectionProbeFeature::AddFaceCopyPass(RenderGraph& graph, uint32_t faceIndex,
		RGTextureHandle litColor, RGTextureHandle depth, uint32_t skyCubeSrv, RGTextureHandle sourceCube)
	{
		struct FaceCopyPassData
		{
			RGTextureHandle litColor{};
			RGTextureHandle depth{};
			RGTextureHandle outputCube{};
		};
		const FaceCopyPassData& pass{ graph.AddComputePass<FaceCopyPassData>(
			u8"ReflectionProbeFaceCopy",
			[&](RenderGraphBuilder& builder, FaceCopyPassData& passData)
			{
				passData.litColor = builder.Read(litColor, rhi::PipelineAccess::SrvCompute);
				passData.depth = builder.Read(depth, rhi::PipelineAccess::SrvCompute);
				passData.outputCube = builder.Write(sourceCube, rhi::PipelineAccess::UavCompute);
			},
			[device = &_device, pipeline = _faceCopyPipeline, faceIndex, skyCubeSrv](
				const RenderGraphRegistry& registry, const FaceCopyPassData& passData, rhi::CommandContext& commandContext)
			{
				shadergen::gProbeFaceCopyCB constants{};
				constants.litColorIndex = device->GetSrvIndex(registry.GetTexture(passData.litColor));
				constants.depthIndex = device->GetSrvIndex(registry.GetTexture(passData.depth));
				constants.skyCubeIndex = skyCubeSrv;
				constants.outputUavIndex = device->GetUavIndex(registry.GetTexture(passData.outputCube));
				constants.faceIndex = faceIndex;
				constants.faceSize = kCubemapSize;
				commandContext.SetPipeline(pipeline);
				UploadPassConstants(*device, commandContext, constants);
				commandContext.Dispatch((kCubemapSize + 7) / 8, (kCubemapSize + 7) / 8, 1);
			}) };
		return pass.outputCube;
	}

	void ReflectionProbeFeature::FinishCapture(RenderGraph& graph, RGTextureHandle sourceCube)
	{
		const RGTextureHandle prefiltered{ graph.ImportTexture(u8"ReflectionProbePrefilteredCubemap", _prefilteredCubemap,
			_device.GetTextureDesc(_prefilteredCubemap), rhi::PipelineAccess::Undefined, rhi::PipelineAccess::SrvPixel) };
		const RGBufferHandle shBuffer{ graph.ImportBuffer(u8"ReflectionProbeIrradianceSh", _irradianceSh,
			_device.GetBufferDesc(_irradianceSh), rhi::PipelineAccess::Undefined, rhi::PipelineAccess::SrvPixel) };

		// ---- SH9(単一グループの縮約。SkyLightCapture の CS を共用)。 ----
		struct IrradiancePassData
		{
			RGTextureHandle sourceCube{};
			RGBufferHandle outputSh{};
		};
		(void)graph.AddComputePass<IrradiancePassData>(
			u8"ReflectionProbeIrradianceSh",
			[&](RenderGraphBuilder& builder, IrradiancePassData& passData)
			{
				passData.sourceCube = builder.Read(sourceCube, rhi::PipelineAccess::SrvCompute);
				passData.outputSh = builder.Write(shBuffer, rhi::PipelineAccess::UavCompute);
				builder.SideEffect(); // 出力はグラフ内で消費されない(永続バッファ)
			},
			[device = &_device, pipeline = _irradianceShPipeline, sourceCubeSrv = _sourceCubemapSrv](
				const RenderGraphRegistry& registry, const IrradiancePassData& passData, rhi::CommandContext& commandContext)
			{
				shadergen::gIrradianceShCB constants{};
				constants.sourceCubeSrvIndex = sourceCubeSrv;
				constants.outputUavIndex = device->GetUavIndex(registry.GetBuffer(passData.outputSh));
				commandContext.SetPipeline(pipeline);
				UploadPassConstants(*device, commandContext, constants);
				commandContext.Dispatch(1, 1, 1);
			});

		// ---- GGX プリフィルタ(ミップごとに 1 パス。roughness = mip/(mips-1))。 ----
		struct PrefilterPassData
		{
			RGTextureHandle sourceCube{};
			RGTextureHandle outputCube{};
		};
		RGTextureHandle prefilterTarget{ prefiltered };
		for (uint32_t mip{ 0 }; mip < kPrefilteredMipCount; ++mip)
		{
			const PrefilterPassData& pass{ graph.AddComputePass<PrefilterPassData>(
				u8"ReflectionProbePrefilter",
				[&](RenderGraphBuilder& builder, PrefilterPassData& passData)
				{
					passData.sourceCube = builder.Read(sourceCube, rhi::PipelineAccess::SrvCompute);
					passData.outputCube = builder.Write(prefilterTarget, rhi::PipelineAccess::UavCompute);
					builder.SideEffect(); // 出力はグラフ内で消費されない(永続キューブ)
				},
				[device = &_device, pipeline = _prefilterPipeline, mip, sourceCubeSrv = _sourceCubemapSrv](
					const RenderGraphRegistry& registry, const PrefilterPassData& passData, rhi::CommandContext& commandContext)
				{
					const uint32_t mipSize{ kCubemapSize >> mip };
					shadergen::gPrefilterEnvMapCB constants{};
					constants.sourceCubeSrvIndex = sourceCubeSrv;
					constants.outputUavIndex = device->GetUavIndex(registry.GetTexture(passData.outputCube), mip);
					constants.mipSize = mipSize;
					constants.roughness = static_cast<float>(mip) / static_cast<float>(kPrefilteredMipCount - 1);
					commandContext.SetPipeline(pipeline);
					UploadPassConstants(*device, commandContext, constants);
					commandContext.Dispatch((mipSize + 7) / 8, (mipSize + 7) / 8, 6);
				}) };
			prefilterTarget = pass.outputCube;
		}
	}

	uint32_t ReflectionProbeFeature::IrradianceShSrv() const
	{
		return _irradianceSh.IsValid() ? _device.GetSrvIndex(_irradianceSh) : rhi::InvalidBindlessIndex;
	}

	uint32_t ReflectionProbeFeature::PrefilteredCubemapSrv() const
	{
		return _prefilteredCubemapSrv;
	}
}
