#include "UiClipboardBridge.h"

#include <ZnAppCore/PlatformBase/PlatformBaseApplication.h>

namespace zen
{
	bool UiClipboardBridge::GetText(String& out)
	{
		return _application != nullptr && _application->GetClipboardText(out);
	}

	void UiClipboardBridge::SetText(const StringView text)
	{
		if (_application != nullptr)
		{
			(void)_application->SetClipboardText(text);
		}
	}
}
