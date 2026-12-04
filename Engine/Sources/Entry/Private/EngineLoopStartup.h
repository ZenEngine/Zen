#pragma once
#include <string_view>

namespace zen
{
	/**
	* 起動時 CVar 設定(--cvars="name=value,name2=value2,...")を設定元 CommandLine で適用する。
	* only が空でなければその名前だけ、skip が空でなければその名前を飛ばす(r.SetRes だけ窓を作る前に先に適用するため)。
	*/
	void ApplyCommandLineCVars(std::string_view only, std::string_view skip);

	/** r.SetRes の変更通知(EngineLoop を捕まえている)を外す。CVar は静的寿命なので、EngineLoop の Shutdown で呼ぶ。 */
	void ClearMainWindowResolutionHandler();
}
