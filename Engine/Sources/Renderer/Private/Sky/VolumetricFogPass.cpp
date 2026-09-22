#include "VolumetricFogPass.h"
#include "../Translucency/TranslucentPass.h" // kSceneColorHdrFormat(合成ターゲットの契約を共有)
#include <ZnRenderer/PsoCache.h>
#include <ZnRenderer/ShaderLibrary.h>
#include <ZnRhi/Rhi.h>

namespace zen
{
	VolumetricFogPass::VolumetricFogPass(rhi::Device& device, ShaderLibrary& shaders, PsoCache& psoCache)
		: _device{ device }
	{
		const auto makeCompute{ [&](const char* entry, const char8_t* debugName) {
			rhi::ComputePipelineDesc desc{};
			desc.computeShader = shaders.GetBytecode("Passes.VolumetricFog", entry);
			desc.debugName = debugName;
			return psoCache.GetOrCreate(desc);
		} };
		_inject = makeCompute("CsFogInject", u8"VolumetricFogInject");
		_scatter = makeCompute("CsFogScatter", u8"VolumetricFogScatter");
		_integrate = makeCompute("CsFogIntegrate", u8"VolumetricFogIntegrate");

		// 合成: premultiplied(rgb = in-scatter、a = 1 − T)。雲の合成 PSO と同じ契約。
		rhi::GraphicsPipelineDesc desc{};
		desc.vertexShader = shaders.GetBytecode("Passes.VolumetricFog", "VsFogComposite");
		desc.pixelShader = shaders.GetBytecode("Passes.VolumetricFog", "PsFogComposite");
		desc.raster.cullMode = rhi::CullMode::None;
		desc.depthStencil.depthTestEnable = false;
		desc.depthStencil.depthWriteEnable = false;
		desc.blend[0].blendEnable = true;
		desc.blend[0].srcColor = rhi::BlendFactor::One;
		desc.blend[0].dstColor = rhi::BlendFactor::InvSrcAlpha;
		desc.blend[0].colorOp = rhi::BlendOp::Add;
		desc.blend[0].srcAlpha = rhi::BlendFactor::Zero;
		desc.blend[0].dstAlpha = rhi::BlendFactor::One;
		desc.blend[0].alphaOp = rhi::BlendOp::Add;
		desc.numColorTargets = 1;
		desc.colorFormats[0] = kSceneColorHdrFormat;
		desc.debugName = u8"VolumetricFogComposite";
		_composite = psoCache.GetOrCreate(desc);
	}

	VolumetricFogPass::~VolumetricFogPass()
	{
		for (uint32_t i = 0; i < _viewCount; ++i)
		{
			if (_views[i].integrated.IsValid())
			{
				_device.DestroyTexture(_views[i].integrated);
			}
		}
	}

	VolumetricFogPass::ViewResources* VolumetricFogPass::Find(const ViewportHistory& state) noexcept
	{
		for (uint32_t i = 0; i < _viewCount; ++i)
		{
			if (_views[i].key == &state)
			{
				return &_views[i];
			}
		}
		return nullptr;
	}

	const VolumetricFogPass::ViewResources* VolumetricFogPass::Find(const ViewportHistory& state) const noexcept
	{
		for (uint32_t i = 0; i < _viewCount; ++i)
		{
			if (_views[i].key == &state)
			{
				return &_views[i];
			}
		}
		return nullptr;
	}

	uint32_t VolumetricFogPass::PrepareView(const ViewportHistory& state, const uint32_t width, const uint32_t height)
	{
		const uint32_t gridX{ GridX(width) };
		const uint32_t gridY{ GridY(height) };
		ViewResources* view{ Find(state) };
		if (view == nullptr)
		{
			if (_viewCount >= kMaxViews)
			{
				// 空きが無ければ最古を捨てる(ビューは通常 1〜4 個)。
				if (_views[0].integrated.IsValid())
				{
					_device.DestroyTexture(_views[0].integrated);
				}
				for (uint32_t i = 1; i < _viewCount; ++i)
				{
					_views[i - 1] = _views[i];
				}
				--_viewCount;
			}
			view = &_views[_viewCount++];
			*view = ViewResources{};
			view->key = &state;
		}
		if (!view->integrated.IsValid() || view->gridX != gridX || view->gridY != gridY)
		{
			if (view->integrated.IsValid())
			{
				_device.DestroyTexture(view->integrated); // 遅延破棄(GPU 参照中でも安全)
			}
			rhi::TextureCreateDesc desc{};
			desc.width = gridX;
			desc.height = gridY;
			desc.depthOrArraySize = static_cast<uint16_t>(kSlices);
			desc.dimension = rhi::TextureDimension::Texture3D;
			desc.format = rhi::TextureFormat::R16G16B16A16_Float;
			desc.numMipLevels = 1;
			desc.usage = rhi::TextureUsage::UnorderedAccess | rhi::TextureUsage::ShaderResource;
			desc.debugName = u8"VolumetricFogIntegrated";
			view->integrated = _device.CreateTexture(desc);
			view->srv = _device.GetSrvIndex(view->integrated);
			view->gridX = gridX;
			view->gridY = gridY;
			view->written = false;
		}
		return view->srv;
	}

	rhi::TextureHandle VolumetricFogPass::IntegratedTexture(const ViewportHistory& state) const noexcept
	{
		const ViewResources* view{ Find(state) };
		return view != nullptr ? view->integrated : rhi::TextureHandle{};
	}

	bool VolumetricFogPass::IntegratedWritten(const ViewportHistory& state) const noexcept
	{
		const ViewResources* view{ Find(state) };
		return view != nullptr && view->written;
	}

	void VolumetricFogPass::MarkIntegratedWritten(const ViewportHistory& state) noexcept
	{
		if (ViewResources* view{ Find(state) })
		{
			view->written = true;
		}
	}
}
