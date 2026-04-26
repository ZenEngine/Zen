#pragma once
#include <ZnCore/Memory/RefCountPtr.h>

namespace zen
{
	class SwapChain;

	/**
	* OSのウィンドウとRHIのスワップチェーンを管理するクラス。
	*/
	class Viewport
	{
	public:

	private:
		TRefCountPtr<SwapChain> _swapChain{};
	};
}