#pragma once
#include <d3d12.h>

namespace zen::rhi
{
	class DeviceD3D12;

	class ViewBaseD3D12
	{
	public:
		D3D12_CPU_DESCRIPTOR_HANDLE GetOfflineCpuHandle() const { return _offlineCpuHandle; }

		ViewBaseD3D12(const ViewBaseD3D12&) = delete;
		ViewBaseD3D12& operator=(const ViewBaseD3D12&) = delete;

	protected:
		ViewBaseD3D12(DeviceD3D12& device)
			: _device{ device }
		{
		}
		virtual ~ViewBaseD3D12() = default;

		DeviceD3D12& _device;
		D3D12_CPU_DESCRIPTOR_HANDLE _offlineCpuHandle{};
		UINT _descriptorHeapIndex{};
	};

	template<typename T, typename TDesc>
	class TViewD3D12 : public ViewBaseD3D12
	{
	public:
		const TDesc& GetD3D12Desc() const { return _d3d12Desc; }

	protected:
		TViewD3D12(DeviceD3D12& device, const TDesc& desc)
			: ViewBaseD3D12{ device }
			, _d3d12Desc{ desc }
		{
		}

		TDesc _d3d12Desc{};
	};


	class RenderTargetViewD3D12 final : public TViewD3D12<RenderTargetViewD3D12, D3D12_RENDER_TARGET_VIEW_DESC>
	{
	public:
		RenderTargetViewD3D12(DeviceD3D12& device, const D3D12_RENDER_TARGET_VIEW_DESC& desc);
		~RenderTargetViewD3D12();

		bool Init(ID3D12Resource* resource);
	};

	inline RenderTargetViewD3D12::RenderTargetViewD3D12(DeviceD3D12& device, const D3D12_RENDER_TARGET_VIEW_DESC& desc)
		: TViewD3D12{ device, desc }
	{
	}
}