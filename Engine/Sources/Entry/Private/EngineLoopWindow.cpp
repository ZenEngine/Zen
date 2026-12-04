#include <ZnEntry/EngineLoop.h>
#include "EngineLoopLog.h"
#include "EffectConsole.h"
#include "EngineConsole.h"
#include "EngineLoopStartup.h"
#include "EngineViewPresentation.h"
#include "WorldPartitionDebugMap.h"
#include <ZnAppCore/PlatformBase/PlatformBaseWindow.h>
#include <ZnAppCore/Window.h>
#include <ZnCore/AssertionMacros.h>
#include <ZnCore/Console/Console.h>
#include <ZnCore/Logging/Log.h>
#include <ZnCore/Misc/CommandLine.h>
#include <ZnCore/Tasks/TaskSystem.h>
#include <ZnEngine/Assets/ResourceManager.h>
#include <ZnEngine/IViewportClient.h>
#include <ZnEngine/ViewPresentation.h>
#include <ZnInput/Gamepad.h>
#include <ZnInput/InputSystem.h>
#include <ZnInput/KeyboardMouseBridge.h>
#include <ZnInput/PlayerInput.h>
#include <ZnRenderIntegration/WorldRenderAttachment.h>
#include <ZnRenderer/RenderScene.h>
#include <ZnRenderer/RenderSystem.h>
#include <ZnRenderer/SkyAtmosphereFeature.h>
#include <ZnScripting/ScriptHost.h>
#include <ZnUi/UiApplication.h>
#include <ZnUi/UiRenderer.h>
#include <ZnUi/UiSystem.h>
#include <ZnUi/Widgets/UiWindow.h>
#include <ZnUiCore/Widgets/UiOverlay.h>
#include <ZnUiCore/Widgets/UiViewportSlot.h>
#include <algorithm>
#include <memory>
#include <string>

namespace zen
{
	namespace
	{
		// メインの窓のクライアント寸法(画素)。"WxH"(例 1280x720)= 枠付きの窓をその大きさにする。空 = ユーザー設定(Settings.toml の
		// [Display])と既定に任せる。コマンドライン(--cvars r.SetRes=1280x720)で立てると窓を作る前に効き、ユーザー設定より強い
		// (C# の DisplaySettings の Width / Height / Mode は Locked になる)。コンソールで打てば実行中の窓をその大きさにする。
		// 自動検証(RenderCheck)はシナリオの解像度をこれで渡す = 撮影寸法がユーザー設定に左右されない。
		CVarString GCVarSetRes{ u8"r.SetRes", u8"",
			u8"メインの窓の大きさ \"WxH\"(例 1280x720。枠付きの窓)。空 = ユーザー設定に任せる。コマンドラインで立てるとユーザー設定より強い" };

		/** "WxH" を解析する(幅 320..16384・高さ 240..16384 = DisplaySettings の範囲)。空・形式違い・範囲外は false。 */
		[[nodiscard]] bool TryParseResolution(const StringView text, int32_t& outWidth, int32_t& outHeight)
		{
			const std::string value{ reinterpret_cast<const char*>(text.GetData()), static_cast<size_t>(text.Len()) };
			const size_t separator{ value.find_first_of("xX") };
			if (separator == std::string::npos || separator == 0 || separator + 1 >= value.size())
			{
				return false;
			}
			const auto parse = [](const std::string& digits, int32_t& out) -> bool
			{
				if (digits.empty() || digits.size() > 5 || digits.find_first_not_of("0123456789") != std::string::npos)
				{
					return false;
				}
				out = static_cast<int32_t>(std::stoul(digits));
				return true;
			};
			int32_t width{ 0 };
			int32_t height{ 0 };
			if (!parse(value.substr(0, separator), width) || !parse(value.substr(separator + 1), height)
				|| width < 320 || width > 16384 || height < 240 || height > 16384)
			{
				return false;
			}
			outWidth = width;
			outHeight = height;
			return true;
		}
	}

	void ClearMainWindowResolutionHandler()
	{
		GCVarSetRes.SetOnChanged({});
	}

	void EngineLoop::CreateMainViewport()
	{
		// ViewportContext をレジストリ(slot_map)へ登録し、id を採番。context は視点記述子(scene/camera/size)のみで、
		// 「どう描くか」(RenderSystem)は UiRenderer が RenderViewport へ渡す。
		_mainViewportId = _viewports.emplace();
		ViewportContext* context{ _viewports.get(_mainViewportId) };
		context->SetId(_mainViewportId);
		context->SetScene(&_worldContext.Editor().Subsystems().GetRequired<WorldRenderAttachment>().Scene());
		// パイプライン+view 状態を viewport 生成時に明示生成する(初回フレームから FindViewportPipeline が
		// 成立=--pick-frame 等の「初回描画前は未生成」問題を消す)。
		(void)_renderSystem->GetOrCreateViewportPipeline(static_cast<uint64_t>(_mainViewportId));
		(void)_renderSystem->GetOrCreateViewState(static_cast<uint64_t>(_mainViewportId));
		ConsoleTargets().viewports = &_viewports; // viewport.grid の対象(メインビューポートの per-view 設定)
		ConsoleTargets().resources = _resourceManager.get(); // asset.reload の対象
		ConsoleTargets().worlds = &_worldContext;
		SetEffectConsoleTargets(&_worldContext, _resourceManager.get(), _viewportClient.get()); // effect.spawn の対象
		_viewPresentation = std::make_unique<EngineViewPresentation>(*_renderSystem, _viewports, _mainViewportId);
		SetViewPresentation(_viewPresentation.get()); // スクリプト(Screen / Camera.Prefetch*)の口
		ConsoleTargets().viewPresentation = _viewPresentation.get();
		ConsoleTargets().mainViewport = _mainViewportId;

		// 注入された client を id で context に疎結合し、ClientList に載せる。入力は ClientList を1つ登録。
		// context は「視点を答える client」を覚える(視点の値は持たない。Extract が client に聞いて ViewFramePacket へ写す)。
		// hit-test 矩形は毎フレーム draw item(UI layout 由来)で供給する(SetDrawItems)。
		if (_viewportClient)
		{
			_viewportClient->SetViewport(_mainViewportId);
			context->SetViewClient(_viewportClient.get());
			_clientList.Add(_viewportClient.get());
			_clientList.SetFocus(_mainViewportId);
			ConsoleTargets().viewportClient = _viewportClient.get(); // camera.set/get の対象
		}
		else
		{
			ConsoleTargets().viewportClient = nullptr;
		}
	}

	void EngineLoop::CreateMainWindow()
	{
		// メインウィンドウ(最初のウィンドウで ImGui コンテキストも初期化される)。
		// @TODO Remove: ウィンドウ生成は本来 Launcher 側。
		_mainWindow = std::make_shared<UiWindow>();
		// エディタ埋め込み時(--embedded)は画面外に生成し、SetParent 前のトップレベル・フラッシュを防ぐ。
		WindowCreateInfo mainWindowInfo{};
		mainWindowInfo.offscreen = CommandLine::Get().HasOption(u8"embedded");
		// 画面モードと大きさはユーザー設定から(Docs/Design/UserSettings.md §4。埋め込み時・設定を反映しない構成は既定のまま)。
		ScriptBootSettings bootSettings{};
		if (!mainWindowInfo.offscreen && _scriptHost != nullptr && _scriptHost->QueryBootSettings(bootSettings))
		{
			mainWindowInfo.width = bootSettings.width;
			mainWindowInfo.height = bootSettings.height;
			mainWindowInfo.displayMode = (bootSettings.windowMode == 1 ? WindowDisplayMode::Borderless : WindowDisplayMode::Windowed);
		}
		// r.SetRes(コマンドライン)はユーザー設定より強い。--cvars の他の項目より先に、窓を作る前に適用する。
		// 受け付けるのは "WxH" か空だけ(形式違いは拒否 = 値も設定元も変えない。設定元だけがコマンドラインになって
		// ユーザー設定の窓の大きさが Locked になるのを防ぐ。拒否は [cvars] の警告に出る)。
		GCVarSetRes.SetValidator([](const StringView value)
		{
			int32_t width{ 0 };
			int32_t height{ 0 };
			return value.Len() == 0 || TryParseResolution(value, width, height);
		});
		ApplyCommandLineCVars("r.SetRes", {});
		if (!mainWindowInfo.offscreen && !GCVarSetRes.Get().empty())
		{
			int32_t width{ 0 };
			int32_t height{ 0 };
			if (TryParseResolution(GCVarSetRes.Get(), width, height))
			{
				ZEN_LOG(LogEngineLoop, Info, u8"[r.SetRes] メインの窓を {Width}x{Height}(枠付き)で作ります(ユーザー設定 {UserWidth}x{UserHeight} より優先)",
					width, height, mainWindowInfo.width, mainWindowInfo.height);
				mainWindowInfo.width = width;
				mainWindowInfo.height = height;
				mainWindowInfo.displayMode = WindowDisplayMode::Windowed;
			}
			else
			{
				ZEN_LOG(LogEngineLoop, Warning, u8"[r.SetRes] 形式が違うので使いません(\"WxH\"、幅 320..16384・高さ 240..16384): {Value}",
					GCVarSetRes.Get());
			}
		}
		UiApplication::GetInstance()->AddWindow(_mainWindow, mainWindowInfo);
		// 以後の r.SetRes の変更(コンソール)は実行中の窓へ反映する。埋め込み時は窓の大きさをエディタが決めるので受けない。
		if (!mainWindowInfo.offscreen)
		{
			GCVarSetRes.SetOnChanged([this](const CVarString& cvar)
			{
				if (cvar.Get().empty())
				{
					return; // 空 = ユーザー設定に任せる(今の窓は変えない)
				}
				int32_t width{ 0 };
				int32_t height{ 0 };
				PlatformBaseWindow* const window{ _mainWindow != nullptr ? _mainWindow->GetPlatformWindow() : nullptr };
				if (!TryParseResolution(cvar.Get(), width, height))
				{
					ZEN_LOG(LogEngineLoop, Warning, u8"[r.SetRes] 形式が違うので使いません(\"WxH\"、幅 320..16384・高さ 240..16384): {Value}",
						cvar.Get());
				}
				else if (window == nullptr || !window->SetDisplayMode(WindowDisplayMode::Windowed, width, height))
				{
					ZEN_LOG(LogEngineLoop, Warning, u8"[r.SetRes] 窓を {Width}x{Height} にできませんでした", width, height);
				}
				else
				{
					ZEN_LOG(LogEngineLoop, Info, u8"[r.SetRes] 窓を {Width}x{Height}(枠付き)にしました", width, height);
				}
			});
		}
		if (_scriptHost != nullptr)
		{
			// 以後の画面の設定の変更は、実行中の窓へ反映する(ボーダーレス ⇔ 窓・大きさ)。
			_scriptHost->SetWindowModeHandler(
				[](void* user, const int32_t windowMode, const int32_t width, const int32_t height) -> int32_t
				{
					auto* const self{ static_cast<EngineLoop*>(user) };
					PlatformBaseWindow* const window{ self->_mainWindow != nullptr ? self->_mainWindow->GetPlatformWindow() : nullptr };
					return window != nullptr
						&& window->SetDisplayMode((windowMode == 1 ? WindowDisplayMode::Borderless : WindowDisplayMode::Windowed), width, height) ? 1 : 0;
				},
				this);
			_scriptHost->NotifyMainWindowCreated();
		}
	}

	void EngineLoop::CreateUiAndInput()
	{
		// ゲームUI(ZnUiCore)。ctor が入力リスナーを登録するため、viewport client(_clientList)より
		// 先に生成する(配信順: ImGui → ゲームUI → カメラ。UIがヒットした入力をカメラへ漏らさない)。
		_uiSystem = std::make_unique<UiSystem>();
		// cooked UI レイアウト(.znasset)のロード元。UI は Res* を所有しない(引くだけ)。
		_uiSystem->SetResourceManager(_resourceManager.get());

		// アクション入力ハブ。パッドのポーリングはここの 1 箇所(Tick 冒頭)だけで、消費側は
		// アクションを読むだけ。調停はマッピングコンテキストの priority+consume(UI フォーカス中は
		// UiNav が奪い、それ以外はエディタカメラへ流れる)= Unity のアクションマップ切替と同型。
		_gamepadDevice = input::CreateDefaultGamepadDevice();
		// キーボード/マウスもパッドと同じく供給元にする(状態記録のみ・イベント非消費。各プレイヤーへ配る)。
		// 配送順は下(ImGui → ゲーム UI → スクリプト状態 → ここ → viewport client)=UI が消費した入力は届かない。
		_keyboardMouseBridge = std::make_unique<input::KeyboardMouseBridge>();
		input::InputSystem& mainInput{ GetPlayerInput(0)->System() };
		_uiSystem->SetInputSystem(&mainInput);
		if (_viewportClient)
		{
			_viewportClient->BindInput(mainInput);
		}
	}

	void EngineLoop::BindScriptInput()
	{
		// C# スクリプトへのアクション入力(FrameContext 経由=毎フレーム 1 回のスナップショット)。
		// InputSystem::Tick は Update 位相より前に走るため、スクリプトは同フレームの値を見る。
		if (_scriptHost)
		{
			// 全プレイヤーのアクション状態を 1 つのバッファへ(player 欄で区別。C# は (player, nameHash) で引く)。
			_scriptHost->SetActionSnapshotProvider(
				[](void* user, ScriptHost::ScriptActionState* out, const int32_t capacity) -> int32_t
				{
					auto* const loop{ static_cast<EngineLoop*>(user) };
					int32_t written{ 0 };
					for (int32_t playerIndex{ 0 }; playerIndex < loop->GetPlayerInputCount() && written < capacity; ++playerIndex)
					{
						const input::PlayerInput* player{ loop->GetPlayerInput(playerIndex) };
						input::InputActionSnapshot buffer[128];
						const int32_t count = player->System().SnapshotActions(
							buffer, std::min<int32_t>(capacity - written, static_cast<int32_t>(std::size(buffer))));
						for (int32_t index = 0; index < count; ++index)
						{
							out[written++] = ScriptHost::ScriptActionState{
								.nameHash = buffer[index].nameHash,
								.x = buffer[index].value.x,
								.y = buffer[index].value.y,
								.z = buffer[index].value.z,
								.event = static_cast<uint8_t>(buffer[index].event),
								.active = buffer[index].active ? uint8_t{ 1 } : uint8_t{ 0 },
								.player = static_cast<uint8_t>(playerIndex),
								.padding = 0,
							};
						}
					}
					return written;
				},
				this);
			// C# PlayTestContext.Inject / input.inject → そのプレイヤーの InputSystem::Inject(GameVerificationLoop.md §4)。
			_scriptHost->SetInputInjectHandler(
				[](void* user, const int32_t playerIndex, const char* nameUtf8, const float x, const float y, const float z,
					const uint32_t delayTicks, const uint32_t holdTicks, const int32_t pressedEvent) -> int32_t
				{
					auto* const loop{ static_cast<EngineLoop*>(user) };
					input::PlayerInput* const player{ loop->GetPlayerInput(playerIndex) };
					return player != nullptr
							&& player->System().Inject(StringView{ reinterpret_cast<const char8_t*>(nameUtf8) },
								input::InputActionValue{ x, y, z }, delayTicks, holdTicks, pressedEvent != 0)
						? 1 : 0;
				},
				this);
			// C# Input.SetContextActive(name|asset, active, player) → そのプレイヤーの InputMappingSet。
			// 不明なプレイヤー/名前/id は 0(false)。
			_scriptHost->SetInputContextHandler(
				[](void* user, const int32_t playerIndex, const char* nameUtf8, const int32_t active) -> int32_t
				{
					auto* const loop{ static_cast<EngineLoop*>(user) };
					input::PlayerInput* const player{ loop->GetPlayerInput(playerIndex) };
					return player != nullptr
							&& player->Mappings().SetContextActive(StringView{ reinterpret_cast<const char8_t*>(nameUtf8) }, active != 0)
						? 1 : 0;
				},
				this);
			_scriptHost->SetInputContextByIdHandler(
				[](void* user, const int32_t playerIndex, const uint64_t guidLow, const uint64_t guidHigh, const int32_t active) -> int32_t
				{
					auto* const loop{ static_cast<EngineLoop*>(user) };
					input::PlayerInput* const player{ loop->GetPlayerInput(playerIndex) };
					return player != nullptr && player->Mappings().SetContextActive(Guid{ guidLow, guidHigh }, active != 0) ? 1 : 0;
				},
				this);
		}
	}

	void EngineLoop::BindUiRenderer()
	{
		if (UiRenderer* renderer{ UiApplication::GetInstance()->GetRenderer() })
		{
			renderer->SetRenderSystem(_renderSystem.get());
			renderer->SetTaskSystem(_taskSystem.get()); // RenderGraph の並列コマンド記録用
			renderer->SetGameUiSource(&_uiSystem->GetDrawList());
			renderer->SetGameUiFontAtlas(_uiSystem->GetFontAtlasSource()); // FreeType アトラスの GPU 反映(null=ImGui 経路)
			renderer->SetGameUiCursorProvider([]() -> CursorShape
			{
				// UiSystem はプロセスに 1 つ(g_uiSystem)。ImGui が矢印のときだけ参照される。
				return UiSystem::GetCursorForRenderer();
			});
			// メイン窓のデバッグ表示(World Partition の格子 = `wp.Debug.Map 1`)。遊んでいる間は game world を出す。
			renderer->SetWindowImGuiDraw(*_mainWindow, [](ImGuiContext* context, void* user)
			{
				EngineLoop* const self{ static_cast<EngineLoop*>(user) };
				World* const world{ self->GetGameWorld() != nullptr ? self->GetGameWorld() : &self->GetEditorWorld() };
				DrawWorldPartitionDebugMap(context, world);
			}, this);
		}
	}

	void EngineLoop::CreateDevPreview()
	{
		_previewWorld = std::make_unique<World>();
		_previewWorld->Subsystems().Register<WorldRenderAttachment>(*_renderSystem, *_resourceManager);
		const bool previewWorldSubsystemsInitialized{ _previewWorld->Subsystems().Initialize() };
		ZEN_ASSERT_MSG(previewWorldSubsystemsInitialized, u8"プレビュー World サブシステムの初期化に失敗");
		(void)previewWorldSubsystemsInitialized;
		WorldRenderAttachment& preview{ _previewWorld->Subsystems().GetRequired<WorldRenderAttachment>() };
		SkyAtmosphereParams previewSky{};
		previewSky.sunDirection[0] = 0.696f; // 低い太陽(仰角 ~10°)=夕方寄りの空でメインと色が変わる
		previewSky.sunDirection[1] = 0.174f;
		previewSky.sunDirection[2] = 0.696f;
		previewSky.sunIlluminance[0] = 10.0f;
		previewSky.sunIlluminance[1] = 8.0f;
		previewSky.sunIlluminance[2] = 6.0f;
		preview.Scene().GetSkyAtmosphereFeature().SetParameters(previewSky);

		_previewViewportId = _viewports.emplace();
		ViewportContext* previewContext{ _viewports.get(_previewViewportId) };
		previewContext->SetId(_previewViewportId);
		previewContext->SetScene(&preview.Scene());
		if (_viewportClient)
		{
			// 視点は暫定でメインと共有(視点記述子の独立はプレビュー用 client を作る段で)。
			previewContext->SetViewClient(_viewportClient.get());
		}
	}

	void EngineLoop::BuildSceneLayer()
	{
		// UI ツリーのシーンレイヤー = viewport スロット(**矩形の真実は UI layout**)。メイン=全面、
		// --devpreview=右下の点アンカー小窓。ゲームUI/デバッグは別レイヤーなので、HUD やデモが
		// 差し替えてもこのレイヤーは残る(レイヤーは所有者ごとに独立)。
		// ※4 分割はランタイム内スロットではなく「1 ペイン=1 埋め込み窓」(SceneViewportSubsystem)。
		{
			auto viewportLayer{ std::make_unique<ui::UiOverlay>() };
			auto mainSlot{ std::make_unique<ui::UiViewportSlot>() };
			mainSlot->SetViewportId(_mainViewportId.raw);
			mainSlot->SetAnchors(ui::UiAnchorPreset::Fill);
			viewportLayer->AddChild(std::move(mainSlot));
			if (!(_previewViewportId == ViewportId::invalid()))
			{
				auto previewSlot{ std::make_unique<ui::UiViewportSlot>() };
				previewSlot->SetViewportId(_previewViewportId.raw);
				previewSlot->SetAnchors(ui::UiAnchorPreset::BottomRight); // pivot=右下(右下合わせ)
				previewSlot->SetAnchorOffset(Vector2f{ -16.0f, -16.0f });
				previewSlot->SetPreferredSize(Vector2f{ 480.0f, 270.0f }); // 論理px
				viewportLayer->AddChild(std::move(previewSlot));
			}
			_uiSystem->GetRoot().SetLayer(ui::UiRoot::kSceneLayer, std::move(viewportLayer));
		}
	}
}
