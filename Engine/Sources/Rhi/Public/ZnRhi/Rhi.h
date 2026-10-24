#pragma once
// Rhi.h は RHI 公開 API のファサード(umbrella)。ここで束ねるサブヘッダは意図的な再エクスポートなので
// IWYU pragma: export を付け、include-cleaner に「Rhi.h 1 本がこれらの型を提供する」と認識させる
// (Rhi.h だけを include する利用側で rhi:: 型が "no header providing" 扱いにならないようにする)。
#include "RhiApi.h"        // IWYU pragma: export
#include "RhiTypes.h"      // IWYU pragma: export
#include "RhiFwd.h"        // IWYU pragma: export
#include "GpuCapture.h"    // IWYU pragma: export
#include "PipelineLibraryStore.h" // IWYU pragma: export
#include "PipelineDescHash.h"     // IWYU pragma: export

#if defined(ZEN_RHI_D3D12)
#include "D3D12/DeviceD3D12.h"           // IWYU pragma: export
#include "D3D12/CommandContextD3D12.h"   // IWYU pragma: export
#include "D3D12/SwapChainD3D12.h"        // IWYU pragma: export
#elif defined(ZEN_RHI_NULL)
#include "Null/DeviceNull.h"             // IWYU pragma: export
#include "Null/CommandContextNull.h"     // IWYU pragma: export
#include "Null/SwapChainNull.h"          // IWYU pragma: export
#endif

#include <memory>

namespace zen::rhi
{
	/** ビルドに組み込んだバックエンドの名前(診断の出力に載せる表示用。読み手は値で分岐しない)。 */
#if defined(ZEN_RHI_D3D12)
	inline constexpr const char8_t* kBackendName{ u8"d3d12" };
#elif defined(ZEN_RHI_NULL)
	inline constexpr const char8_t* kBackendName{ u8"null" };
#else
	inline constexpr const char8_t* kBackendName{ u8"unknown" };
#endif

	/**
	* デバイスを作成します。
	* アダプタ列挙はバックエンド内部で行われ、最も高性能なものが選択されます。
	* 機能フロア(D3D12: SM6.6 / ResourceBindingTier3 / EnhancedBarriers)を満たさない場合はnullptrを返します。
	*/
	[[nodiscard]] ZNRHI_API std::unique_ptr<Device> CreateDevice(const DeviceDesc& desc);
}
