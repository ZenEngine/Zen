#pragma once
#include <ZnAppCore/AppCoreApi.h>
#include <ZnAppCore/PlatformBase/PlatformBaseWindow.h>

namespace zen
{
	/**
	* ヘッドレス(Linux)ウィンドウ。実ウィンドウは持たず、サイズ等の値だけ保持する no-op 実装。
	* NullRHI と組み合わせて build+link+起動を成立させるためのもの。
	*/
	class ZNAPPCORE_API LinuxWindow final : public PlatformBaseWindow
	{
	public:
		static std::shared_ptr<LinuxWindow> Make();

		bool InitializeWindow(const WindowCreateInfo& createInfo);

		void Show() override {}
		void Hide() override {}
		[[nodiscard]] void* GetWindowHandle() const noexcept override { return nullptr; }

		void GetClientSize(uint32_t& outWidth, uint32_t& outHeight) const override
		{
			outWidth = _width;
			outHeight = _height;
		}

		[[nodiscard]] float GetDpiScale() const override { return 1.0f; }
		void SetCursorShape(CursorShape) override {}

	private:
		LinuxWindow() = default;

		uint32_t _width{ 1280 };
		uint32_t _height{ 720 };
	};

	using PlatformWindow = LinuxWindow;
}
