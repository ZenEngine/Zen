#pragma once
#include <ZnEngine/CameraState.h>
#include <ZnEngine/ViewportId.h>

namespace zen
{
	class IWindowEventListener;

	/**
	* ビューポートの操作主体(UE FViewportClient 相当)。CameraState を所有し、入力(InputListener 経由)と
	* 毎フレームの Update で視点を更新する。担当する ViewportContext は ViewportId で疎結合に紐づく
	* (render 側=EngineLoop が id でこの client と context を対応付け、CameraState から RenderView を作る)。
	*/
	class IViewportClient
	{
	public:
		virtual ~IViewportClient() = default;

		/** 毎フレームの更新(押下中キーでの移動など)。 */
		virtual void Update(float deltaSeconds) { (void)deltaSeconds; }

		/** この client が持つ視点状態(render 側が RenderView 合成に読む)。 */
		[[nodiscard]] virtual CameraState& Camera() = 0;
		[[nodiscard]] virtual const CameraState& Camera() const = 0;

		/** 担当する ViewportContext の id(疎結合の紐づけ)。 */
		[[nodiscard]] virtual ViewportId Viewport() const = 0;
		virtual void SetViewport(ViewportId id) = 0;

		/** 入力を受ける具象は自身の IWindowEventListener を返す(ViewportClientList が fan-out)。既定 nullptr。 */
		[[nodiscard]] virtual IWindowEventListener* InputListener() { return nullptr; }
	};
}
