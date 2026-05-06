#pragma once
#include <ZnRhi/Rhi.h>
#include <ZnCore/Memory/RefCountPtr.h>
#include <dxgi1_6.h>
#include <memory>

namespace zen::rhi
{
	class InstanceD3D12;
	class DeviceD3D12;

	class AdapterD3D12 final : public Adapter
	{
	public:
		explicit AdapterD3D12(InstanceD3D12& instance);

		AdapterD3D12(const AdapterD3D12&) = delete;
		AdapterD3D12& operator=(const AdapterD3D12&) = delete;

		/**
		* IDXGIAdapter1 からアダプタを初期化します。
		* @param dxgiAdapter DXGIアダプタ。
		* @return 成功した場合はtrue。
		*/
		bool Init(IDXGIAdapter1* dxgiAdapter);

		// ~Adapter
		const AdapterInfo& GetInfo() const override { return _info; }
		// ~Adapter

		IDXGIAdapter3* GetDxgiAdapter() const { return _dxgiAdapter.Get(); }

		InstanceD3D12& GetInstance() { return _instance; }

		DeviceD3D12* GetDevice() const { return _device.get(); }

		/**
		* このアダプタ上にD3D12デバイスを作成します。
		* @param outDevice 作成されたデバイスへのポインタ。アダプタが破棄されるまで有効です。
		* @return 成功した場合はtrue。
		*/
		bool CreateDevice(Device** outDevice);

	private:
		InstanceD3D12& _instance;
		TRefCountPtr<IDXGIAdapter3> _dxgiAdapter{};
		AdapterInfo _info{};
		std::unique_ptr<DeviceD3D12> _device{};
	};
}