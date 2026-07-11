#pragma once

#include <ZnUiCore/UiCoreApi.h>

namespace zen::ui::UiSignalThread
{
	/**
	* signal 群の所有スレッド検証。UIツリーと binding はゲームスレッド専用で、
	* UiState::Set のスレッド違反をデバッグビルドで検出するために使う。
	* 未設定(既定)なら検証は素通し(ヘッドレステストや単発ツールはそのまま動く)。
	*/

	/** 所有スレッドを現在のスレッドに固定する(UiSystem 初期化時に呼ぶ)。 */
	ZNUICORE_API void SetOwningThreadToCurrent() noexcept;

	/** 所有スレッドの固定を解除する(テスト/シャットダウン用)。 */
	ZNUICORE_API void ResetOwningThread() noexcept;

	/** 現在のスレッドが所有スレッドか(未設定なら常に true)。 */
	[[nodiscard]] ZNUICORE_API bool IsOwningThread() noexcept;
}
