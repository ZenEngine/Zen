#pragma once
#include <ZnAppCore/AppCoreApi.h>
#include <memory>

namespace zen
{
	class PlatformBaseWindow;
	struct WindowCreateInfo;

	class ZNAPPCORE_API PlatformBaseApplication
	{
	public:
		virtual ~PlatformBaseApplication() = default;

		virtual std::shared_ptr<PlatformBaseWindow> MakeWindow(const WindowCreateInfo& createInfo) = 0;

		/** OSのメッセージキューを処理する。毎フレーム呼ぶこと。 */
		virtual void PumpMessages() = 0;

		/** ウィンドウクローズ等によりアプリケーションの終了が要求されているか。 */
		[[nodiscard]] bool IsExitRequested() const noexcept { return _exitRequested; }

	protected:
		bool _exitRequested{ false };
	};
}
