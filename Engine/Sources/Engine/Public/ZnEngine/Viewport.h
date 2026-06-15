#pragma once
#include <ZnEngine/EngineApi.h>
#include <ZnCore/Memory/RefCountPtr.h>

namespace zen
{
	class SwapChain;

	/**
	* OSのウィンドウとRHIのスワップチェーンを管理するクラス。
	* O3DEのViewportContextに相当する。
	*/
	class ZNENGINE_API Viewport
	{
	public:

	private:
		TRefCountPtr<SwapChain> _swapChain{};
	};
}