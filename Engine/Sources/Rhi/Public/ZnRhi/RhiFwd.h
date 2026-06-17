#pragma once

/**
* RHI型の前方宣言。
* ヘッダではこれをincludeし、実装(.cpp)では<ZnRhi/Rhi.h>をincludeする。
*
* バックエンドはコンパイル時に1つだけ選択される。仮想インターフェースは存在せず、
* Device等はバックエンド具象クラスへのエイリアスになる。
*/
#if defined(ZEN_RHI_D3D12)

namespace zen::rhi
{
	class DeviceD3D12;
	class CommandContextD3D12;
	class CommandQueueD3D12;
	class SwapChainD3D12;

	using Device = DeviceD3D12;
	using CommandContext = CommandContextD3D12;
	using CommandQueue = CommandQueueD3D12;
	using SwapChain = SwapChainD3D12;
}

#elif defined(ZEN_RHI_NULL)

namespace zen::rhi
{
	class DeviceNull;
	class CommandContextNull;
	class CommandQueueNull;
	class SwapChainNull;

	using Device = DeviceNull;
	using CommandContext = CommandContextNull;
	using CommandQueue = CommandQueueNull;
	using SwapChain = SwapChainNull;
}

#else
#error "No RHI backend selected. Define ZEN_RHI_D3D12 or ZEN_RHI_NULL."
#endif
