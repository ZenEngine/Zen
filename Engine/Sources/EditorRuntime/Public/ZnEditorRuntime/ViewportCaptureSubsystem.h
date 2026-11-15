#pragma once

#include <ZnEditorRuntime/EditorRuntimeApi.h>
#include <ZnEditorRuntime/EditorSubsystem.h>
#include <ZnEngine/Tick/TickScheduler.h>
#include <ZnEngine/ViewportId.h>

#include <cstdint>
#include <deque>

namespace zen
{
	class EditorLinkSubsystem;
	class IViewportClient;
	class SceneViewportSubsystem;

	/**
	* エディタからの viewport キャプチャ要求(CaptureViewportMsg → PNG → ViewportCaptureReadyMsg)。
	* sessionId=0 はメインビューポート、1.. はシーンペイン(SceneViewportSubsystem のセッション)。窓に描かれた
	* viewport は再描画せず描画済みの色から readback し(UiRenderer)、
	* CPU で上限(既定 1920x1080)へダウンスケールして PNG(stb_image_write、メモリ出力)にし、requestId で返す。
	* 同時処理は 1 件(キューは上限付き)。タイムアウト/切断は ok=0 で応答。
	* 真実は Docs/Design/Operations.md §5/Step 6。
	*/
	ZNCLASS()
	class ZNEDITORRUNTIME_API ViewportCaptureSubsystem final : public EditorSubsystem
	{
		ZEN_REFLECT_BODY()

	public:
		ViewportCaptureSubsystem(EditorEngine& editor, IViewportClient& mainViewport, ViewportContextRegistry& viewports,
			TickScheduler& tickScheduler);
		~ViewportCaptureSubsystem() override;

		void DeclareDependencies(EditorSubsystemDependencyBuilder& builder) const override;
		void Initialize(EditorSubsystemCollection& collection) override;
		void Deinitialize() override;

	private:
		struct Request final
		{
			uint64_t requestId{ 0 };
			uint64_t sessionId{ 0 };
			uint32_t maxWidth{ 1920 };
			uint32_t maxHeight{ 1080 };
			uint32_t source{ 0 }; // 0 = シーンのビューポート / 1 = アセットプレビュー窓(CaptureViewportMsg::source)
		};

		enum class Phase : uint8_t
		{
			Idle,
			CaptureWait,
		};

		static constexpr size_t kMaxQueued{ 4 };
		static constexpr uint32_t kCaptureTimeoutFrames{ 300 };
		static constexpr size_t kMaxPngBytes{ 8u * 1024u * 1024u };

		void Update();
		void Fail(const Request& request, const char8_t* reason);

		IViewportClient& _mainViewport;
		ViewportContextRegistry& _viewports; // 撮影の要求を置く先・結果を受け取る先(viewport ごと)
		TickScheduler& _tickScheduler;
		EditorLinkSubsystem* _link{ nullptr };
		SceneViewportSubsystem* _panes{ nullptr }; // sessionId → viewport(Required 依存=初期化済み保証)
		ViewportId _currentViewport{ ViewportId::invalid() };
		std::deque<Request> _queue{};
		Request _current{};
		Phase _phase{ Phase::Idle };
		uint32_t _framesInPhase{ 0 };
		TickFunction _updateTick{};
	};
}
