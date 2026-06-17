#pragma once
#include <ZnAppCore/AppCoreApi.h>
#include <ZnAppCore/PlatformBase/PlatformBaseApplication.h>
#include <ZnAppCore/Linux/LinuxWindow.h>

namespace zen
{
	/**
	* ヘッドレス(Linux)アプリケーション。OS のウィンドウ/メッセージループを持たない no-op 実装。
	* MakeWindow は LinuxWindow(非表示)を返し、PumpMessages は何もしない。
	*/
	class ZNAPPCORE_API LinuxApplication final : public PlatformBaseApplication
	{
	public:
		static std::unique_ptr<LinuxApplication> CreateApplication();

		std::shared_ptr<PlatformBaseWindow> MakeWindow(const WindowCreateInfo& createInfo) override;
		void PumpMessages() override {}
	};

	using PlatformApplication = LinuxApplication;
}
