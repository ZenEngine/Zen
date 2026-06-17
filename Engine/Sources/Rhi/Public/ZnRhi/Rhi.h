#pragma once
#include "RhiApi.h"
#include "RhiTypes.h"
#include "RhiFwd.h"
#include "GpuCapture.h"

#if defined(ZEN_RHI_D3D12)
#include "D3D12/DeviceD3D12.h"
#include "D3D12/CommandContextD3D12.h"
#include "D3D12/SwapChainD3D12.h"
#elif defined(ZEN_RHI_NULL)
#include "Null/DeviceNull.h"
#include "Null/CommandContextNull.h"
#include "Null/SwapChainNull.h"
#endif

#include <memory>

namespace zen::rhi
{
	/**
	* デバイスを作成します。
	* アダプタ列挙はバックエンド内部で行われ、最も高性能なものが選択されます。
	* 機能フロア(D3D12: SM6.6 / ResourceBindingTier3 / EnhancedBarriers)を満たさない場合はnullptrを返します。
	*/
	[[nodiscard]] ZNRHI_API std::unique_ptr<Device> CreateDevice(const DeviceDesc& desc);
}
