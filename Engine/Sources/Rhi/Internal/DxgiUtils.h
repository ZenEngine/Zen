#pragma once
#include <dxgi.h>
namespace zen
{
	namespace DxgiUtils
	{

		inline constexpr DXGI_FORMAT ToSwapChainDxgiFormat(TextureFormat format)
		{
			// @TODO:
			switch (format)
			{
			case zen::TextureFormat::Undefined:
				return DXGI_FORMAT_UNKNOWN;
			case zen::TextureFormat::R8_Unorm:
				return DXGI_FORMAT_R8_UNORM;
			case zen::TextureFormat::R8_Uint:
				return DXGI_FORMAT_R8_UINT;
			case zen::TextureFormat::R8_Sint:
				break;
			case zen::TextureFormat::R16_Uint:
				break;
			case zen::TextureFormat::R16_Sint:
				break;
			case zen::TextureFormat::R16_Float:
				break;
			case zen::TextureFormat::R8G8_Unorm:
				return DXGI_FORMAT_R8G8_UNORM;
			case zen::TextureFormat::R8G8_Uint:
				break;
			case zen::TextureFormat::R32_Uint:
				break;
			case zen::TextureFormat::R32_Sint:
				break;
			case zen::TextureFormat::R32_Float:
				break;
			case zen::TextureFormat::R16G16_Uint:
				break;
			case zen::TextureFormat::R16G16_Sint:
				break;
			case zen::TextureFormat::R8G8B8A8_Unorm:
				break;
			case zen::TextureFormat::R8G8B8A8_Uint:
				break;
			case zen::TextureFormat::R8G8B8A8_Snorm:
				break;
			case zen::TextureFormat::B8G8R8A8_Unorm:
				break;
			case zen::TextureFormat::R9G9B9E5_Ufloat:
				break;
			case zen::TextureFormat::R32G32_Uint:
				break;
			case zen::TextureFormat::Bc1Rgba_Unorm:
				break;
			case zen::TextureFormat::Bc2Rgba_Unorm:
				break;
			case zen::TextureFormat::Bc3Rgba_Unorm:
				break;
			case zen::TextureFormat::Bc4R_Unorm:
				return DXGI_FORMAT_BC4_UNORM;
			case zen::TextureFormat::Bc5Rg_Unorm:
				break;
			case zen::TextureFormat::Bc6hRgb_Float:
				return DXGI_FORMAT_BC6H_UF16;
			case zen::TextureFormat::Bc7Rgba_Unorm:
				return DXGI_FORMAT_BC7_UNORM;
			case zen::TextureFormat::Count:
				break;
			default:
				break;
			}
			return DXGI_FORMAT_B8G8R8A8_TYPELESS;
		}
	}
}