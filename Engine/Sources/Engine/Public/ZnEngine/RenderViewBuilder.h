#pragma once
#include <ZnEngine/EngineApi.h>
#include <ZnRenderCore/IRenderFeature.h> // RenderView
#include <cstdint>

namespace zen
{
	struct CameraState;

	/**
	* CameraState + ビューポート寸法から描画用 RenderView(viewProj + size)を合成する(毎フレーム生成)。
	* 投影は reverse-Z(現状は無限遠。CameraState::farPlane は将来の有限 reverse-Z 用に保持)。
	*/
	[[nodiscard]] ZNENGINE_API RenderView BuildRenderView(const CameraState& camera, uint32_t width, uint32_t height);
}
