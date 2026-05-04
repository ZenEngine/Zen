#include "TextureD3D12.h"
#include "DeviceD3D12.h"
#include "ViewsD3D12.h"

namespace zen::rhi
{
	TextureD3D12::TextureD3D12(DeviceD3D12& device)
		: _device{ device }
	{
	}

	void TextureD3D12::Destroy()
	{
		_device.EnqueDeferRelease(this);
	}

	void TextureD3D12::EmplaceRtv(const D3D12_RENDER_TARGET_VIEW_DESC& rtvDesc, int32_t index)
	{
		_renderTargetViews[index] = std::make_shared<RenderTargetViewD3D12>(_device);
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

	std::shared_ptr<RenderTargetViewD3D12> TextureD3D12::CreateRenderTargetView()
	{
		const D3D12_RENDER_TARGET_VIEW_DESC rtvDesc
		{
			.Format = DXGI_FORMAT_R8G8B8A8_UNORM, // @TODO
			.ViewDimension = D3D12_RTV_DIMENSION_TEXTURE2D, // @TODO
			.Texture2D = { .MipSlice = 0, .PlaneSlice = 0 } // @TODO
		};

		std::shared_ptr<RenderTargetViewD3D12> renderTargetView{ std::make_shared<RenderTargetViewD3D12>(_device) };

		if (renderTargetView->Init(_resource.Get()))
		{
			return renderTargetView;
		}

		return nullptr;
	}
}

