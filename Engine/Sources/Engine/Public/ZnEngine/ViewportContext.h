#pragma once
#include <ZnEngine/Viewport.h>
#include <ZnEngine/ViewportId.h>

namespace zen
{
	struct CameraState;
	class RenderScene;

	/**
	* ビューポートの「視点記述子」: `ViewportId` + 出力(`Viewport` サイズ) + 視点(`CameraState*`, client 所有)
	* + 描画対象(`RenderScene*`)。**「何をどこから描くか」だけを持ち、「どう描くか」(技術/PSO=RenderSystem)は
	* 持たない**(描画は `RenderViewport` が RenderSystem を受けて行い、feature は `RenderScene` が担当)。
	* レジストリ(dod::slot_map)が所有する。
	*/
	class ViewportContext final
	{
	public:
		ViewportContext() = default;

		void SetId(ViewportId id) { _id = id; }
		[[nodiscard]] ViewportId Id() const { return _id; }

		[[nodiscard]] Viewport& GetViewport() { return _viewport; }
		[[nodiscard]] const Viewport& GetViewport() const { return _viewport; }

		/** 視点状態(client 所有)を関連付ける。RenderView は描画時に RenderViewport が生成する。 */
		void SetCamera(const CameraState* camera) { _camera = camera; }
		[[nodiscard]] const CameraState* Camera() const { return _camera; }

		/** 描画対象のシーンを関連付ける(所有しない)。 */
		void SetScene(RenderScene* scene) { _scene = scene; }
		[[nodiscard]] RenderScene* Scene() const { return _scene; }

	private:
		ViewportId _id{};
		Viewport _viewport{};
		const CameraState* _camera{ nullptr };
		RenderScene* _scene{ nullptr };
	};
}
