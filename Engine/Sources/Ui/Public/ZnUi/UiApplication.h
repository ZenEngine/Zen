#pragma once

#include <memory>

namespace zen
{
	class UiWindow;
	class UiRenderer;
	class UiApplication final
	{
	public:
		static UiApplication& GetInstance()
		{
			static UiApplication instance{};
			return instance;
		}

		void Tick();

		void AddWindow(std::shared_ptr<UiWindow> window)
		{
			_window = window;
		}

		UiRenderer* GetRenderer() const { return _renderer.get(); }

	private:
		void DrawWindows();

		UiApplication() = default;
		~UiApplication() = default;
		UiApplication(const UiApplication&) = delete;
		UiApplication& operator=(const UiApplication&) = delete;

		std::shared_ptr<UiWindow> _window;
		std::shared_ptr<UiRenderer> _renderer;
	};
}