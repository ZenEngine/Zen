#include "TextureD3D12.h"
#include "DeviceD3D12.h"
#include "ViewsD3D12.h"

namespace zen
{

	TextureD3D12::TextureD3D12(DeviceD3D12& device)
		: _device{ device }
	{
	}

	bool TextureD3D12::CreateRenderTargetView(const TextureViewDesc& desc)
	{
		const D3D12_RENDER_TARGET_VIEW_DESC rtvDesc
		{
			.Format = DXGI_FORMAT_R8G8B8A8_UNORM, // @TODO
			.ViewDimension = D3D12_RTV_DIMENSION_TEXTURE2D, // @TODO
			.Texture2D = { .MipSlice = 0, .PlaneSlice = 0 } // @TODO
		};

		std::shared_ptr<RenderTargetViewD3D12> renderTargetView{ new RenderTargetViewD3D12(_device) };

		if (renderTargetView->Init())
		//{
		//	return renderTargetView;

		//}
		_device.GetDevice()->CreateRenderTargetView(
			_resource.Get(),
			&rtvDesc,
			_device.GetRtvDescriptorHeap().AllocateHeapSlot()); // @TODO: D3D12_CPU_DESCRIPTOR_HANDLEを指定する必要がある。DescriptorHeapD3D12から取得する必要がある。

		return false;
	}
}

