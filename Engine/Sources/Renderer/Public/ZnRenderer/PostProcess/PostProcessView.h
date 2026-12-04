#pragma once
#include <ZnRenderer/PostProcess/PostProcessSnapshot.h>
#include <ZnRenderCore/RenderView.h>

namespace zen
{
	/**
	* view の解決済みポストプロセス(ノードの読み口)。結線層が SetPostProcess した Snapshot、
	* 未設定(ミニ view / テスト)は登録既定値。描画中は不変。
	*/
	[[nodiscard]] inline const PostProcessSnapshot& PostProcessOf(const RenderView& view) noexcept
	{
		const PostProcessSnapshot* snapshot{ view.GetPostProcessOrNull() };
		return snapshot != nullptr ? *snapshot : PostProcessSnapshot::Defaults();
	}
}
