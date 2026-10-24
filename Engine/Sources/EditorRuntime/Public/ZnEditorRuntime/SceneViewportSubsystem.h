#pragma once
#include <ZnEditorRuntime/EditorRuntimeApi.h>
#include <ZnEditorRuntime/EditorSubsystem.h>
#include <ZnEngine/Tick/TickScheduler.h>
#include <ZnEngine/ViewportContext.h> // ViewportContextRegistry(完全型が要る)

#include <cstdint>
#include <functional>
#include <memory>
#include <unordered_map>
#include <vector>

namespace zen
{
	class EditorLinkSubsystem;
	class RenderScene;
	class RenderSystem;
	class SceneViewportSession;
	class ViewportClientList;

	/**
	* シーンビューポートペインのセッション管理(エディタ側スプリッタ分割の追加ペイン窓)。
	* PreviewSessionSubsystem と同型: エディタが sessionId を採番して Open/Close を送り、
	* 窓はプール再利用(Close=Hide+free リスト)、生成/再表示後に SceneViewportReady(hwnd)を返す。
	* 表示対象は Active World のシーン(activeSceneProvider が毎フレーム解決=play 切替へ追従)。
	* per-view 設定は SetSceneViewportSettingsMsg(宣言的全量)で受ける。
	*/
	ZNCLASS()
	class ZNEDITORRUNTIME_API SceneViewportSubsystem final : public EditorSubsystem
	{
		ZEN_REFLECT_BODY()
	public:
		SceneViewportSubsystem(EditorEngine& editor, RenderSystem& renderSystem,
			ViewportContextRegistry& viewports, ViewportClientList& clients,
			std::function<RenderScene*()> activeSceneProvider, TickScheduler& tickScheduler);
		~SceneViewportSubsystem() override;

		void DeclareDependencies(EditorSubsystemDependencyBuilder& builder) const override;
		void Initialize(EditorSubsystemCollection& collection) override;
		void Deinitialize() override;

		/** 表示中ペイン(sessionId)の viewport。開いていなければ invalid(viewport.screenshot の解決用)。 */
		[[nodiscard]] ViewportId FindViewport(uint64_t sessionId) const noexcept;

	private:
		struct Op final
		{
			enum class Kind : uint8_t
			{
				Open,
				Close,
				Settings,
			};
			Kind kind{ Kind::Open };
			uint64_t sessionId{ 0 };
			// Settings 用(宣言的全量)。
			uint8_t viewMode{ 0 };
			bool showGrid{ true };
			bool showEditorIcons{ false };
			bool showViewAxes{ true };
			uint8_t axisView{ 0 }; // 0=自由透視、1..6=Top/Bottom/Front/Back/Left/Right(正射影・軸固定)
			ShowFlags showFlags{ ShowFlags::Default }; // 描画機能のショーフラグ(ポストプロセス等)
		};

		void ProcessRequests();            // FrameBegin: 受信済み ops の適用(Open/Close/Settings)
		void UpdateAndDraw();              // PreRender: シーン追従+draw item 発行
		SceneViewportSession& AcquireSession(uint64_t sessionId); // 再利用 or 生成

		RenderSystem& _renderSystem;
		ViewportContextRegistry& _viewports;
		ViewportClientList& _clients;
		std::function<RenderScene*()> _activeSceneProvider;
		TickScheduler& _tickScheduler;
		EditorLinkSubsystem* _link{ nullptr }; // Initialize で解決(Required 依存=初期化済み保証)

		std::vector<Op> _ops{};
		std::vector<std::unique_ptr<SceneViewportSession>> _sessionPool{}; // 所有(破棄しない=プール)
		std::unordered_map<uint64_t, SceneViewportSession*> _active{};    // sessionId → 表示中セッション
		std::vector<SceneViewportSession*> _free{};                       // Hide 済みの再利用候補

		TickFunction _processTick{};
		TickFunction _drawTick{};
	};
}
