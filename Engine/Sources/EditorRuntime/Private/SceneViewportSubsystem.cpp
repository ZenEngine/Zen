#include <ZnEditorRuntime/SceneViewportSubsystem.h>

#include <ZnEditorRuntime/EditorLinkMessages.h>
#include <ZnEditorRuntime/EditorRuntime.products.generated.h> // ProductTraits(バージョンハッシュ)
#include <ZnEditorRuntime/EditorLinkSubsystem.h>
#include <ZnEditorRuntime/SceneViewportSession.h>
#include <ZnEditorRuntime/SceneSyncSubsystem.h>

#include <ZnCore/Logging/Log.h>

#include <utility>

namespace zen
{
	namespace
	{
		ZEN_DEFINE_LOG_CATEGORY_STATIC(LogSceneViewportSubsystem, Info, All);
	}

	SceneViewportSubsystem::SceneViewportSubsystem(EditorEngine& editor, RenderSystem& renderSystem,
		ViewportContextRegistry& viewports, ViewportClientList& clients,
		std::function<RenderScene*()> activeSceneProvider, TickScheduler& tickScheduler)
		: EditorSubsystem{ editor }
		, _renderSystem{ renderSystem }
		, _viewports{ viewports }
		, _clients{ clients }
		, _activeSceneProvider{ std::move(activeSceneProvider) }
		, _tickScheduler{ tickScheduler }
	{
	}

	SceneViewportSubsystem::~SceneViewportSubsystem() = default;

	void SceneViewportSubsystem::DeclareDependencies(EditorSubsystemDependencyBuilder& builder) const
	{
		builder.Required<EditorLinkSubsystem>(); // Ready 送信先
		builder.Required<SceneSyncSubsystem>();  // 受信ポンプ(FrameBegin 冒頭で Dispatch)より後に適用
	}

	void SceneViewportSubsystem::Initialize(EditorSubsystemCollection& collection)
	{
		_link = &collection.GetRequired<EditorLinkSubsystem>();

		// 受信ハンドラは ops へ積むだけ(適用は FrameBegin=同フレームの受信ポンプ直後)。
		EditorMessageDispatcher& messages{ _link->Messages() };
		messages.Register<OpenSceneViewportMsg>(
			[this](const OpenSceneViewportMsg& msg, const ProductView<OpenSceneViewportMsg>&)
			{
				_ops.push_back(Op{ .kind = Op::Kind::Open, .sessionId = msg.sessionId });
			});
		messages.Register<CloseSceneViewportMsg>(
			[this](const CloseSceneViewportMsg& msg, const ProductView<CloseSceneViewportMsg>&)
			{
				_ops.push_back(Op{ .kind = Op::Kind::Close, .sessionId = msg.sessionId });
			});
		messages.Register<SetSceneViewportSettingsMsg>(
			[this](const SetSceneViewportSettingsMsg& msg, const ProductView<SetSceneViewportSettingsMsg>&)
			{
				// showFlags == 0 は未設定(旧エディタ)= 既定の全部 ON。0 を「全部 OFF」と解釈すると
				// ポストプロセスが黙って全滅するので、ここで既定へ倒すのが唯一の解釈点。
				const ShowFlags showFlags{ msg.showFlags == 0
					? ShowFlags::Default : static_cast<ShowFlags>(msg.showFlags) };
				_ops.push_back(Op{ .kind = Op::Kind::Settings, .sessionId = msg.sessionId,
					.viewMode = msg.viewMode, .showGrid = msg.showGrid != 0,
					.showEditorIcons = msg.showEditorIcons != 0, .showViewAxes = msg.showViewAxes != 0,
					.axisView = msg.axisView, .showFlags = showFlags });
			});

		_processTick.BindLambda([this](const TickInfo&) { ProcessRequests(); });
		_processTick.SetGroup(TickGroup::FrameBegin);
		_processTick.SetDebugName(u8"SceneViewport.ProcessRequests");
		_tickScheduler.Register(_processTick);

		_drawTick.BindLambda([this](const TickInfo&) { UpdateAndDraw(); });
		_drawTick.SetGroup(TickGroup::PreRender);
		_drawTick.SetDebugName(u8"SceneViewport.UpdateAndDraw");
		_tickScheduler.Register(_drawTick);
	}

	void SceneViewportSubsystem::Deinitialize()
	{
		_link->Messages().Unregister<SetSceneViewportSettingsMsg>();
		_link->Messages().Unregister<CloseSceneViewportMsg>();
		_link->Messages().Unregister<OpenSceneViewportMsg>();
		_tickScheduler.Unregister(_drawTick);
		_tickScheduler.Unregister(_processTick);
		for (const std::unique_ptr<SceneViewportSession>& session : _sessionPool)
		{
			session->DetachInput(); // UiApplication 破棄前に listener を外す
		}
		_link = nullptr;
	}

	SceneViewportSession& SceneViewportSubsystem::AcquireSession(const uint64_t sessionId)
	{
		if (const auto found{ _active.find(sessionId) }; found != _active.end())
		{
			return *found->second; // 同一 sessionId の再 Open = 再表示
		}
		SceneViewportSession* session{ nullptr };
		if (!_free.empty())
		{
			session = _free.back();
			_free.pop_back();
		}
		else
		{
			session = _sessionPool.emplace_back(
				std::make_unique<SceneViewportSession>(_renderSystem, _viewports, _clients)).get();
		}
		_active.emplace(sessionId, session);
		return *session;
	}

	ViewportId SceneViewportSubsystem::FindViewport(const uint64_t sessionId) const noexcept
	{
		const auto found{ _active.find(sessionId) };
		return found != _active.end() && found->second != nullptr ? found->second->Viewport() : ViewportId::invalid();
	}

	void SceneViewportSubsystem::ProcessRequests()
	{
		for (const Op& op : _ops)
		{
			switch (op.kind)
			{
			case Op::Kind::Open:
			{
				SceneViewportSession& session{ AcquireSession(op.sessionId) };
				session.EnsureWindowOpen();
				// Ready(hwnd)は Open 適用のたびに送る(再表示/再接続でもエディタが再アタッチできる)。
				SceneViewportReadyMsg ready{};
				ready.sessionId = op.sessionId;
				ready.hwnd = session.WindowHandle();
				_link->Send(ready);
				break;
			}
			case Op::Kind::Close:
			{
				if (const auto found{ _active.find(op.sessionId) }; found != _active.end())
				{
					found->second->Hide(); // 破棄しない=プールへ(swapchain の GPU idle 破棄を避ける)
					_free.push_back(found->second);
					_active.erase(found);
				}
				break;
			}
			case Op::Kind::Settings:
			{
				if (const auto found{ _active.find(op.sessionId) }; found != _active.end())
				{
					const auto viewMode{ op.viewMode < static_cast<uint8_t>(ViewMode::Count)
						? static_cast<ViewMode>(op.viewMode) : ViewMode::Lit };
					found->second->ApplySettings(viewMode, op.showFlags, op.showGrid, op.showEditorIcons,
						op.showViewAxes, op.axisView);
				}
				break;
			}
			}
		}
		_ops.clear();
	}

	void SceneViewportSubsystem::UpdateAndDraw()
	{
		if (_active.empty())
		{
			return;
		}
		RenderScene* const activeScene{ _activeSceneProvider ? _activeSceneProvider() : nullptr };
		for (const auto& [sessionId, session] : _active)
		{
			session->UpdateAndDraw(activeScene);
		}
	}
}
