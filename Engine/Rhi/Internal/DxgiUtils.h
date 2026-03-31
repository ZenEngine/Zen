#pragma once

namespace zen
{
	namespace DxgiUtils
	{
		inline constexpr DXGI_FORMAT ToSwapChainDxgiFormat(TextureFormat format)
		{
			// @TODO:
			return DXGI_FORMAT_B8G8R8A8_TYPELESS;
		}
	}
}