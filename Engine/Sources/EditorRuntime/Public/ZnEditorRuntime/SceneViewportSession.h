#pragma once
#include <ZnEditorRuntime/EditorRuntimeApi.h>
#include <ZnEngine/ViewportContext.h> // ViewportContextRegistry(完全型が要る)
#include <ZnEngine/ViewportId.h>
#include <ZnRenderCore/RenderViewSettings.h> // ViewMode
#include <cstdint>
#include <memory>

namespace zen
{
	class RenderScene;
	class RenderSystem;
	class ViewportClientList;

	/**
	* シーンビューポートペイン窓(エディタ側スプリッタ分割の 1 ペイン = 1 埋め込み窓)。
	* PreviewViewportSession と同じ「第 2 OS 窓+per-window 全面 1 draw item」の経路だが、
	* 表示対象は **Active World のシーン**(所有しない=毎フレーム UpdateAndDraw で受け取る)で、
	* カメラはペイン専属の EditorViewportClient(フライ/オービット)。
	*
	* client は ViewportClientList へ登録する(表示中のみ): Update 駆動・EditorPickingSubsystem の
	* pending 消費(ピック/Ctrl+Z/F)・ギズモのフォーカスゲート(SetFocus)がメインと同じ機構に乗る。
	* 入力は窓イベント直結(座標=窓ローカル=viewport ローカル。全面 1 枚なので変換不要)。
	*/
	class ZNEDITORRUNTIME_API SceneViewportSession final
	{
	public:
		SceneViewportSession(RenderSystem& renderSystem, ViewportContextRegistry& viewports,
			ViewportClientList& clients);
		~SceneViewportSession();

		SceneViewportSession(const SceneViewportSession&) = delete;
		SceneViewportSession& operator=(const SceneViewportSession&) = delete;

		/** 窓を開く(既に開いていれば再表示)。client を ViewportClientList へ(再)登録する。 */
		void EnsureWindowOpen();

		/** 窓を隠してプールへ返せる状態にする(client は ViewportClientList から外す=休眠)。 */
		void Hide();

		/** 埋め込み用のネイティブウィンドウハンドル(未生成は 0)。 */
		[[nodiscard]] uint64_t WindowHandle() const;
		/** このペインの viewport(未生成なら invalid)。viewport.screenshot の sessionId 解決に使う。 */
		[[nodiscard]] ViewportId Viewport() const noexcept;

		/** per-view 設定の宣言的全量適用(SetSceneViewportSettingsMsg)。axisView は軸固定ビュー(0=自由透視)。 */
		void ApplySettings(ViewMode viewMode, ShowFlags showFlags, bool showGrid, bool showEditorIcons, bool showViewAxes,
			uint8_t axisView);

		/** 毎フレーム(PreRender): シーン追従+全面 1 item の発行(非表示なら no-op)。 */
		void UpdateAndDraw(RenderScene* activeScene);

		/** シャットダウン前に入力リスナーを外す(UiApplication 破棄前)。 */
		void DetachInput();

	private:
		struct State;

		RenderSystem& _renderSystem;
		ViewportContextRegistry& _viewports;
		ViewportClientList& _clients;
		std::unique_ptr<State> _state{};
	};
}
