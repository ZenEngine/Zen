#pragma once

#include <ZnUiCore/Input/UiClipboard.h>

namespace zen
{
	class PlatformBaseApplication;

	/** UiCore のクリップボード境界 → プラットフォーム層(PlatformBaseApplication)への橋渡し。 */
	class UiClipboardBridge final : public ui::IUiClipboard
	{
	public:
		explicit UiClipboardBridge(PlatformBaseApplication* application) noexcept
			: _application{ application }
		{
		}

		[[nodiscard]] bool GetText(String& out) override;
		void SetText(StringView text) override;

	private:
		PlatformBaseApplication* _application;	// 非所有(UiApplication が所有)
	};
}
