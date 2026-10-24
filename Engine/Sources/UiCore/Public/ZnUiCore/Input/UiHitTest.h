#pragma once

#include <ZnCore/Math/Vector2.h>
#include <ZnUiCore/UiCoreApi.h>

namespace zen::ui
{
	class UiWidget;

	namespace UiHitTest
	{
		/**
		* 最前面のヒット対象を返す(なければ nullptr)。
		* 手前優先 = 後の兄弟(paint 順で上)を先に探索し、子は親より手前。
		* 可視性の解釈は UiVisibility の表に従う: 自分ヒット=Visible のみ、
		* HitTestInvisible/Hidden/Collapsed はサブツリーごと透過(ヒットは半開区間の矩形判定)。
		*/
		[[nodiscard]] ZNUICORE_API UiWidget* Query(UiWidget& root, Vector2f position);
	}
}
