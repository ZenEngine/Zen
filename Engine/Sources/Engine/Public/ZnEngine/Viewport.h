#pragma once
#include <ZnCore/Memory/RefCountPtr.h>

namespace zen
{
	class SwapChain;

	/**
	* OSのウィンドウとRHIのスワップチェーンを管理するクラス。
	* O3DEのViewportContextに相当する。
	*/
	class Viewport
	{
	public:

	private:
		TRefCountPtr<SwapChain> _swapChain{};
	};
}