#pragma once

namespace zen
{
	class DeviceD3D12;

	class ViewBaseD3D12
	{
	public:
		ViewBaseD3D12(DeviceD3D12& device);
	};

	class RenderTargetViewD3D12 final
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