#include <ZnRenderer/DeferredRenderer.h>
#include <ZnRenderer/GpuLight.h>
#include <ZnRenderer/ShaderLibrary.h>
#include <ZnRhi/Rhi.h>
#include <cstring>
#include <vector>

namespace zen
{
	DeferredRenderer::DeferredRenderer(rhi::Device& device, ShaderLibrary& shaders)
		: _device{ device }
	{
		// フルスクリーンのライティング PSO。深度テスト無し・単一カラー(オフスクリーン color と同形式)。
		rhi::GraphicsPipelineDesc desc{};
		desc.vertexShader = shaders.GetBytecode("DeferredLighting", "VsDeferredLighting");
		desc.pixelShader = shaders.GetBytecode("DeferredLighting", "PsDeferredLighting");
		desc.topology = rhi::PrimitiveTopology::TriangleList;
		desc.raster.cullMode = rhi::CullMode::None;
		desc.depthStencil.depthTestEnable = false;
		desc.depthStencil.depthWriteEnable = false;
		desc.numColorTargets = 1;
		desc.colorFormats[0] = rhi::TextureFormat::B8G8R8A8_Unorm;
		desc.depthFormat = rhi::TextureFormat::Undefined;
		desc.debugName = u8"DeferredLightingPipeline";
		_pipeline = device.CreateGraphicsPipeline(desc);
		// ライトバッファは最初の SetLights で確保する(ライトの収集は EngineLoop が毎フレーム行う)。
	}

	DeferredRenderer::~DeferredRenderer()
	{
		if (_lightBuffer.IsValid()) { _device.DestroyBuffer(_lightBuffer); }
		if (_pipeline.IsValid()) { _device.DestroyPipeline(_pipeline); }
	}

	void DeferredRenderer::SetLights(const GpuLight* lights, uint32_t count)
	{
		_lightCount = count;
		if (count == 0)
		{
			return; // ライト無し(buffer はそのまま。シェーダは lightCount=0 でループしない)。
		}

		// 容量不足なら拡張(再生成)。Upload ヒープ常駐マップへ毎フレーム memcpy する。
		if (count > _lightCapacity)
		{
			if (_lightBuffer.IsValid()) { _device.DestroyBuffer(_lightBuffer); }
			rhi::BufferDesc bufferDesc{};
			bufferDesc.sizeInBytes = static_cast<uint64_t>(count) * sizeof(GpuLight);
			bufferDesc.usage = rhi::BufferUsage::ShaderResource | rhi::BufferUsage::CopyDst;
			bufferDesc.memory = rhi::MemoryAccess::Upload;
			_lightBuffer = _device.CreateBuffer(bufferDesc);
			_lightBufferSrv = _device.GetSrvIndex(_lightBuffer);
			_lightCapacity = count;
		}
		std::memcpy(_device.GetMappedAddress(_lightBuffer), lights, static_cast<size_t>(count) * sizeof(GpuLight));
	}
}
