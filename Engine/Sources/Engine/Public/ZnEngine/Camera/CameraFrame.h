#pragma once
#include <ZnEngine/CameraState.h>
#include <ZnEngine/Entity/EntityHandle.h>
#include <cstdint>

namespace zen
{
	/**
	* CameraDirector が 1 回の Advance で確定した視点(不変の値)。消費側(GameViewportClient → ViewportContext)
	* はこれだけを読む。state は描画へそのまま渡せる CameraState。
	*
	* discontinuitySerial は View 内で単調に増える「不連続の通し番号」。Cut(ゼロ時間の切替)・明示 Cut()・
	* 最初の source 出現・source 消失時のカットで進む。連続ブレンド中の source 切替では進まない
	* (Docs/Design/CameraModel.md §9-2: 「選択が変わること」と「出力が不連続になること」は別)。
	* 出力側(ViewportContext::ConsumeCameraDiscontinuity)は最後に消費した番号と比べて一度だけ履歴を無効化する。
	*/
	struct CameraFrame final
	{
		CameraState state{};
		uint32_t discontinuitySerial{ 0 };
		bool hasSource{ false };        // false = source が無く fallback 視点を出している
		EntityHandle sourceEntity{};     // 入側(選択中)の source Entity(hasSource=false なら無効)
	};
}
