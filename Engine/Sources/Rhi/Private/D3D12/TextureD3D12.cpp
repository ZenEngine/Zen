#include "TextureD3D12.h"
#include "DeviceD3D12.h"
#include "ViewsD3D12.h"

namespace zen
{
	TextureD3D12::TextureD3D12(DeviceD3D12& device)
		: _device{ device }
	{
	}

	void TextureD3D12::EmplaceRtv(const D3D12_RENDER_TARGET_VIEW_DESC& rtvDesc, int32_t index)
	{
		_renderTargetViews[index] = std::make_shared<RenderTargetViewD3D12>(_device);
		_renderTargetViews[index]->Init();
	}

	RenderTargetViewD3D12* TextureD3D12::GetRenderTargetView(int32_t arraySliceIndex) const
	{
		if (arraySliceIndex < _renderTargetViews.size())
		{
			return _renderTargetViews[arraySliceIndex].get();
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

		if (renderTargetView->Init())
		{
			return renderTargetView;
		}

		return nullptr;
	}
}

