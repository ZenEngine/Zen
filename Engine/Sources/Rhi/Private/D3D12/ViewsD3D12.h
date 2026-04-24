#pragma once
#include <d3d12.h>

namespace zen
{
	class DeviceD3D12;

	class ViewBaseD3D12
	{
	public:
		D3D12_CPU_DESCRIPTOR_HANDLE GetOfflineCpuHandle() const { return _offlineCpuHandle; }

	protected:
		//ViewBaseD3D12(DeviceD3D12& device);
		virtual ~ViewBaseD3D12() = default;

		D3D12_CPU_DESCRIPTOR_HANDLE _offlineCpuHandle{};
	};

	template<typename T, typename TDesc>
	class TViewD3D12 : public ViewBaseD3D12
	{
	public:
		const TDesc& GetD3D12Desc() const { return _d3d12Desc; }

	protected:
		TDesc _d3d12Desc{};
	};


	class RenderTargetViewD3D12 final : public TViewD3D12<RenderTargetViewD3D12, D3D12_RENDER_TARGET_VIEW_DESC>
	{
	public:
		RenderTargetViewD3D12(DeviceD3D12& device);

		bool Init()
		{
			return false;
		}
	};

	inline RenderTargetViewD3D12::RenderTargetViewD3D12(DeviceD3D12& device)
	{
	}
}