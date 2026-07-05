#include <ZnRenderer/SkyAtmosphereFeature.h>
#include <ZnRenderer/ShaderLibrary.h>
#include <ZnRhi/Rhi.h>

namespace zen
{
	SkyAtmosphereFeature::SkyAtmosphereFeature(rhi::Device& device, ShaderLibrary& shaders)
		: _device{ device }
	{
		// LUT 生成はすべて CS(Sky*.slang)。PSO はここで一度だけ作る。
		const auto makeComputePipeline = [&](const char* shaderName, const char* entryPoint, const char8_t* debugName)
		{
			rhi::ComputePipelineDesc desc{};
			desc.computeShader = shaders.GetBytecode(shaderName, entryPoint);
			desc.debugName = debugName;
			return device.CreateComputePipeline(desc);
		};
		_transmittanceLutPipeline = makeComputePipeline("ZnShaders.SkyAtmosphere.SkyTransmittanceLut", "CsSkyTransmittanceLut", u8"SkyTransmittanceLutPipeline");
		_multiScatteringLutPipeline = makeComputePipeline("ZnShaders.SkyAtmosphere.SkyMultiScatteringLut", "CsSkyMultiScatteringLut", u8"SkyMultiScatteringLutPipeline");
		_skyViewLutPipeline = makeComputePipeline("ZnShaders.SkyAtmosphere.SkyViewLut", "CsSkyViewLut", u8"SkyViewLutPipeline");
		_aerialPerspectiveLutPipeline = makeComputePipeline("ZnShaders.SkyAtmosphere.SkyAerialPerspectiveLut", "CsSkyAerialPerspectiveLut", u8"SkyAerialPerspectiveLutPipeline");

		// スカイ最終描画: フルスクリーン、深度なし、HDR シーンカラー(RGBA16F)へ premultiplied alpha で合成
		// (シェーダ出力 = float4(輝度, 1-平均透過率)。SrcBlend=One, DestBlend=InvSrcAlpha)。
		rhi::GraphicsPipelineDesc desc{};
		desc.vertexShader = shaders.GetBytecode("ZnShaders.SkyAtmosphere.SkyRayMarching", "VsSkyRayMarching");
		desc.pixelShader = shaders.GetBytecode("ZnShaders.SkyAtmosphere.SkyRayMarching", "PsSkyRayMarching");
		desc.topology = rhi::PrimitiveTopology::TriangleList;
		desc.raster.cullMode = rhi::CullMode::None;
		desc.depthStencil.depthTestEnable = false;
		desc.depthStencil.depthWriteEnable = false;
		desc.numColorTargets = 1;
		desc.colorFormats[0] = rhi::TextureFormat::R16G16B16A16_Float;
		desc.depthFormat = rhi::TextureFormat::Undefined;
		desc.blend[0].blendEnable = true;
		desc.blend[0].srcColor = rhi::BlendFactor::One;
		desc.blend[0].dstColor = rhi::BlendFactor::InvSrcAlpha;
		desc.blend[0].colorOp = rhi::BlendOp::Add;
		desc.blend[0].srcAlpha = rhi::BlendFactor::One;
		desc.blend[0].dstAlpha = rhi::BlendFactor::InvSrcAlpha;
		desc.blend[0].alphaOp = rhi::BlendOp::Add;
		desc.debugName = u8"SkyRayMarchingPipeline";
		_rayMarchingPipeline = device.CreateGraphicsPipeline(desc);
	}

	SkyAtmosphereFeature::~SkyAtmosphereFeature()
	{
		if (_rayMarchingPipeline.IsValid()) { _device.DestroyPipeline(_rayMarchingPipeline); }
		if (_aerialPerspectiveLutPipeline.IsValid()) { _device.DestroyPipeline(_aerialPerspectiveLutPipeline); }
		if (_skyViewLutPipeline.IsValid()) { _device.DestroyPipeline(_skyViewLutPipeline); }
		if (_multiScatteringLutPipeline.IsValid()) { _device.DestroyPipeline(_multiScatteringLutPipeline); }
		if (_transmittanceLutPipeline.IsValid()) { _device.DestroyPipeline(_transmittanceLutPipeline); }
	}

	void SkyAtmosphereFeature::SetParameters(const SkyAtmosphereParams& params) noexcept
	{
		_params = params;
		_active = true;
	}

	void SkyAtmosphereFeature::ClearParameters() noexcept
	{
		_params = SkyAtmosphereParams{};
		_active = false;
	}
}
