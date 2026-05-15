#include "TextureD3D12.h"
#include "DeviceD3D12.h"
#include "ViewsD3D12.h"

namespace zen::rhi
{
	TextureD3D12::TextureD3D12(DeviceD3D12& device, const TextureDesc& desc)
		: _device{ device }
		, _desc{ desc }
	{
	}

	void TextureD3D12::ResizeRtv(std::size_t size)
	{
		_renderTargetViews.resize(size);
	}

	void TextureD3D12::EmplaceRtv(const D3D12_RENDER_TARGET_VIEW_DESC& rtvDesc, int32_t index)
	{
		_renderTargetViews[index] = std::make_shared<RenderTargetViewD3D12>(_device, rtvDesc);
		_renderTargetViews[index]->Init(_resource.Get());
	}

	RenderTargetViewD3D12* TextureD3D12::GetRenderTargetView(uint8_t mipLevel, int32_t /*arraySliceIndex*/) const
	{
		if (mipLevel < _renderTargetViews.size())
		{
			return _renderTargetViews[mipLevel].get();
		}
		return nullptr;
	}

	void TextureD3D12::SetDebugName(const char* name)
	{
		// @TODO Must
		///_resource->SetName();
	}

	ResultCode TextureD3D12::InitAsSwapChainTexture(ID3D12Resource* swapChainTexture)
	{
		if (!swapChainTexture)
		{
			return ResultCode::InvalidArgument;
		}

		if (_resource)
		{
			return ResultCode::InvalidOperation;
		}
		_resource = swapChainTexture;

		const D3D12_RESOURCE_DESC resourceDesc{ _resource->GetDesc() };
	
		ResizeRtv(1);
		EmplaceRtv(D3D12_RENDER_TARGET_VIEW_DESC
			{
				.Format = resourceDesc.Format,
				.ViewDimension = D3D12_RTV_DIMENSION_TEXTURE2D,
				.Texture2D{.MipSlice = 0 }
			},
			0);

		return ResultCode::Success;
	}

	void TextureD3D12::DeferDestroy()
	{
		_device.EnqueDeferRelease(this);
	}
}

