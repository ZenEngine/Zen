#pragma once
#include <ZnEngine/EngineApi.h>
#include <ZnRenderCore/RenderView.h>
#include <cstdint>

namespace zen
{
	struct CameraState;

	/**
	* CameraState + ビューポート寸法から描画用 RenderView(viewProj + size)を合成する(毎フレーム生成)。
	* 投影は reverse-Z。透視は無限遠(CameraState::farPlane は将来の有限 reverse-Z 用に保持)。
	* 正射影は有限: farPlane>0 なら [nearPlane, farPlane]、farPlane=0 ならカメラ平面の前後に既定の幅(CameraState の注意書き)。
	*/
	[[nodiscard]] ZNENGINE_API RenderView BuildRenderView(const CameraState& camera, uint32_t width, uint32_t height);
}
