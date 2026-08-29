#pragma once

#include <ZnCore/Containers/String.h>
#include <ZnCore/Containers/StringView.h>
#include <ZnUiCore/UiCoreApi.h>

namespace zen::ui
{
	/**
	* OS クリップボードへの境界(UiCore は OS を知らない)。UiRoot に 1 つ設定する(非所有)。
	* 未設定(ヘッドレス/テスト)ではウィジェットはコピー/貼り付けを no-op にする。
	*/
	class ZNUICORE_API IUiClipboard
	{
	public:
		virtual ~IUiClipboard() = default;

		/** テキストを取得(無ければ false)。 */
		[[nodiscard]] virtual bool GetText(String& out) = 0;
		virtual void SetText(StringView text) = 0;
	};
}
