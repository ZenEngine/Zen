#pragma once

namespace zen
{
	/**
	* テクスチャ内のピクセルの構成を表す列挙型.
	* @note sRGBはどうかはここには含まれません。
	*/
	enum class PixelFormat
	{
		R8Unorm,
		R8Uint,
		R8Sint,
		Rgba8Unorm,
		Bc1Unorm,
		Bc2,
		Bc3,
		Bc4,
		Bc5,
		Bc6,
		Bc7,
	};
}