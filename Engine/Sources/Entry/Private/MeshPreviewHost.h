#pragma once
#include <ZnEngine/ViewportContext.h> // ViewportContextRegistry / ViewportId(メンバで完全型が要る)
#include <ZnCore/Misc/Guid.h>
#include <functional>
#include <memory>
#include <cstdint>

namespace zen
{
	class IViewportClient;
	class RenderSystem;
	class ResourceManager;

	/**
	* アセットプレビュー窓(第 2 OS ウィンドウ)の自己完結ホスト。
	* {2 個目ウィンドウ + PreviewScene + open/close 要求処理 + client factory + ready コールバック +
	*  コンソールコマンド} を 1 個に束ね、EngineLoop からは汎用フックだけで駆動する
	* (EngineLoop は個別機能を知らない=既存方針)。UE の FStaticMeshEditor(FPreviewScene+client+tab を
	* 所有)/ O3DE の AtomTools プレビュー(Scene+pipeline+view をツールが所有)と同じ切り分け。
	*
	* 駆動(EngineLoop::Tick から順に):
	*  - ProcessRequests(): Tick 冒頭。コンソール/エディタ要求を適用(窓の生成/破棄/メッシュ差し替え)。
	*  - UpdateAndDraw(): 描画発行時。カメラ更新+ロード完了反映+全面 1 item を per-window 経路へ発行。
	*  - EndFrame(): フレーム末。プレビュー World の retire 前進(非表示中も安全)。
	*  - DetachInput(): teardown 前段(UiApplication 破棄前に生ポインタ listener を外す)。
	*    窓+PreviewScene の破棄は本ホストの dtor(=EngineLoop が unique_ptr を reset する遅い時点)。
	*/
	class MeshPreviewHost final
	{
	public:
		MeshPreviewHost(RenderSystem& renderSystem, ResourceManager& resources, ViewportContextRegistry& viewports);
		~MeshPreviewHost();

		MeshPreviewHost(const MeshPreviewHost&) = delete;
		MeshPreviewHost& operator=(const MeshPreviewHost&) = delete;

		/** プレビュー窓の viewport client ファクトリ(具象=orbit の EditorViewportClient)。未注入なら固定視点。 */
		void SetClientFactory(std::function<std::unique_ptr<IViewportClient>()> factory);

		/** 窓の準備完了通知の届け先(sessionId, hwnd)。合成ルートが EditorLink へ配線する。 */
		void SetReadyCallback(std::function<void(uint64_t sessionId, uint64_t hwnd)> callback);

		/** プレビュー窓を開き meshGuid を表示する(適用は次フレーム ProcessRequests)。 */
		void RequestOpen(const Guid& meshGuid, uint64_t requestId, uint64_t sessionId);

		/** プレビュー窓を閉じる(非表示。窓/スワップチェーンは保持)。 */
		void RequestClose();

		void ProcessRequests();                 // Tick 冒頭: 要求適用
		void UpdateAndDraw(float deltaSeconds);  // 描画発行: カメラ更新+draw item
		void EndFrame();                         // フレーム末: retire 前進
		void DetachInput();                      // teardown 前段: listener 切り離し

	private:
		struct Window;
		void EnsureWindow();

		RenderSystem& _renderSystem;
		ResourceManager& _resources;
		ViewportContextRegistry& _viewports; // 非所有(EngineLoop 所有)。viewport の emplace/get に使う
		std::unique_ptr<Window> _window;
		std::function<std::unique_ptr<IViewportClient>()> _clientFactory;
		std::function<void(uint64_t, uint64_t)> _readyCallback;
	};
}
