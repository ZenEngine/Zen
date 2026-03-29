#pragma once
#include <ZnMinimalCore/Memory/RefCountPtr.h>
#include <d3d12.h>
#include <cstdint>
#include <Windows.h>

namespace zen
{
	class DeviceD3D12;
	class CommandQueueD3D12;

	class FenceD3D12 final
	{
	public:
		FenceD3D12() = default;
		~FenceD3D12();

		FenceD3D12(const FenceD3D12&) = delete;
		FenceD3D12& operator=(const FenceD3D12&) = delete;

		bool Init(DeviceD3D12& device);

		/// コマンドキューにシグナルを送信し、フェンス値をインクリメントします。
		void Signal(CommandQueueD3D12& queue);

		/// GPU の処理が完了するまで CPU で待ちます。
		void WaitForGpu();

	private:
		TRefCountPtr<ID3D12Fence> _fence{};
		uint64_t _fenceValue{ 0 };
		HANDLE _fenceEvent{ nullptr };
	};
}