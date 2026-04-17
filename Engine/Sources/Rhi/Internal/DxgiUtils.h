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
			case zen::TextureFormat::R8Unorm:
				return DXGI_FORMAT_R8_UNORM;
			case zen::TextureFormat::R8Uint:
				return DXGI_FORMAT_R8_UINT;
			case zen::TextureFormat::R8Sint:
				break;
			case zen::TextureFormat::R16Uint:
				break;
			case zen::TextureFormat::R16Sint:
				break;
			case zen::TextureFormat::R16Float:
				break;
			case zen::TextureFormat::Rg8Unorm:
				return DXGI_FORMAT_R8G8_UNORM;
			case zen::TextureFormat::Rg8Uint:
				break;
			case zen::TextureFormat::R32Uint:
				break;
			case zen::TextureFormat::R32Sint:
				break;
			case zen::TextureFormat::R32Float:
				break;
			case zen::TextureFormat::Rg16Uint:
				break;
			case zen::TextureFormat::Rg16Sint:
				break;
			case zen::TextureFormat::Rgba8Unorm:
				break;
			case zen::TextureFormat::Rgba8Uint:
				break;
			case zen::TextureFormat::Rgba8Snorm:
				break;
			case zen::TextureFormat::Bgra8Unorm:
				break;
			case zen::TextureFormat::Rgb9E5Ufloat:
				break;
			case zen::TextureFormat::Rg32Uint:
				break;
			case zen::TextureFormat::Bc1RgbaUnorm:
				break;
			case zen::TextureFormat::Bc2RgbaUnorm:
				break;
			case zen::TextureFormat::Bc3RgbaUnorm:
				break;
			case zen::TextureFormat::Bc4RUnorm:
				return DXGI_FORMAT_BC4_UNORM;
			case zen::TextureFormat::Bc5RgUnorm:
				break;
			case zen::TextureFormat::Bc6hRgbFloat:
				return DXGI_FORMAT_BC6H_UF16;
			case zen::TextureFormat::Bc7RgbaUnorm:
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