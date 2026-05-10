#pragma once
#include <ZnRhi/Rhi.h>
#include <dxgi.h>

namespace zen::rhi
{
	namespace DxgiUtils
	{
		static DXGI_FORMAT s_FormatTable[]
		{
			DXGI_FORMAT_UNKNOWN,               // Undefined
			DXGI_FORMAT_R8_UNORM,              // R8_Unorm
			DXGI_FORMAT_R8_UINT,               // R8_Uint
			DXGI_FORMAT_R8_SINT,               // R8_Sint
			DXGI_FORMAT_R16_UINT,              // R16_Uint
			DXGI_FORMAT_R16_SINT,              // R16_Sint
			DXGI_FORMAT_R16_FLOAT,             // R16_Float
			DXGI_FORMAT_R8G8_UNORM,            // R8G8_Unorm
			DXGI_FORMAT_R8G8_UINT,             // R8G8_Uint
			DXGI_FORMAT_R32_UINT,              // R32_Uint
			DXGI_FORMAT_R32_SINT,              // R32_Sint
			DXGI_FORMAT_R32_FLOAT,             // R32_Float
			DXGI_FORMAT_R16G16_UINT,           // R16G16_Uint
			DXGI_FORMAT_R16G16_SINT,           // R16G16_Sint
			DXGI_FORMAT_R16G16_FLOAT,          // R16G16_Float
			DXGI_FORMAT_R8G8B8A8_UNORM,        // R8G8B8A8_Unorm
			DXGI_FORMAT_R8G8B8A8_UINT,         // R8G8B8A8_Uint
			DXGI_FORMAT_R8G8B8A8_SNORM,        // R8G8B8A8_Snorm
			DXGI_FORMAT_B8G8R8A8_UNORM,        // B8G8R8A8_Unorm
			DXGI_FORMAT_R9G9B9E5_SHAREDEXP,    // R9G9B9E5_Ufloat
			DXGI_FORMAT_R32G32_UINT,           // R32G32_Uint
			DXGI_FORMAT_BC1_UNORM,             // Bc1Rgba_Unorm
			DXGI_FORMAT_BC2_UNORM,             // Bc2Rgba_Unorm
			DXGI_FORMAT_BC3_UNORM,             // Bc3Rgba_Unorm
			DXGI_FORMAT_BC4_UNORM,             // Bc4R_Unorm
			DXGI_FORMAT_BC5_UNORM,             // Bc5Rg_Unorm
			DXGI_FORMAT_BC6H_SF16,             // Bc6hRgb_Float
			DXGI_FORMAT_BC7_UNORM,             // Bc7Rgba_Unorm
		};
		static_assert(std::size(s_FormatTable) == static_cast<size_t>(TextureFormat::Count),
			"TextureFormat table size mismatch");

		inline constexpr DXGI_FORMAT ToSwapChainDxgiFormat(TextureFormat format)
		{
			return s_FormatTable[static_cast<int32_t>(format)];
		}
	}
}