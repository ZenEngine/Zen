#include "ImGuiFontProvider.h"
#include "UiInputBackend.h"
#include <ZnUiCore/Signals/UiState.h>
#include <ZnCore/Strings/String.h>
#include <ZnCore/Math/Vector2.h>
#include <ZnUiCore/Style/UiStyles.h>
#include <ZnUiCore/Geometry/UiGeometry.h>
#include <ZnUiCore/Animation/UiEasing.h>
#include <ZnUiCore/Widgets/UiWidget.h>
#include <ZnUiCore/Widgets/UiProgressBar.h>
#include <ZnUiCore/Widgets/UiShow.h>
#include <ZnCore/Containers/Span.h>
#include <ZnCore/Misc/Path.h>
#include <ZnInput/InputTypes.h>
#include <ZnUiCore/Input/UiEvents.h>

#include <ZnCore/Console/Console.h>
#include <ZnCore/Logging/Log.h>
#include <ZnCore/Misc/Paths.h>
#include <ZnInput/InputSystem.h>
#include <ZnUi/UiApplication.h>
#include <ZnUi/UiLayoutHost.h>
#include <ZnUi/UiSystem.h>
#include <ZnFileSystem/FileHandle.h>
#include <ZnFileSystem/IFileProvider.h>
#include <ZnUiCore/Dsl/UiBuilders.h>
#include <ZnUiCore/Serialization/UiLayoutSerializer.h>
#include <ZnUiCore/Signals/UiSignalThread.h>

#include <cstddef>
#include <cstdint>
#include <cstdio>
#include <memory>
#include <utility>

namespace
{
	zen::UiSystem* g_uiSystem{ nullptr };
	// cooked 資産のロードに使う ResourceManager(EngineLoop が注入。非所有)。
	zen::ResourceManager* g_uiResources{ nullptr };

	/** ui.demo のモデル(dev content)。ゲーム側 ViewModel の形の実例を兼ねる。 */
	struct UiDemoModel final
	{
		zen::ui::UiState<float> health{ 100.0f };
		zen::ui::UiState<float> maxHealth{ 100.0f };
		zen::ui::UiState<int> ammo{ 12 };
		zen::ui::UiState<int> reserve{ 48 };
		zen::ui::UiState<bool> paused{ false };
		zen::ui::UiState<float> volume{ 0.7f };
		zen::ui::UiState<bool> vsync{ true };
	};

	std::unique_ptr<UiDemoModel> g_demoModel;

	[[nodiscard]] zen::String FormatText(const char* const format, const int value)
	{
		char buffer[64]{};
		std::snprintf(buffer, sizeof(buffer), format, value);
		return zen::String{ zen::AsUtf8(buffer) };
	}

	/**
	* ui.demo: HUD+ポーズメニューの実働デモ。
	* HPバーの中断可能ブレンド・クリック/連打ガード・フォーカスナビ・フェード付きポーズを一通り踏む。
	*/
	std::unique_ptr<zen::ui::UiWidget> BuildDemoContent(UiDemoModel& model)
	{
		using namespace zen::ui;
		using zen::Vector2f;
		using zen::String;

		// メニューボタン: ホバーで軽く膨らむ(レンダートランスフォーム=レイアウトは動かない)。
		// 交差軸は Center。膨らみ分(280*0.06/2 ≈ 8px)がクリップ(ScrollBox の矩形)に当たらないよう、
		// ボタン幅はコンテナより十分小さくし、左右に余白を残す。
		// SDF ボックスなので、ドロップシャドウは距離場から出る(追加のパスもテクスチャも不要)。
		UiButtonStyle menuStyle{};
		menuStyle.cornerRadius = 8.0f;
		menuStyle.shadow.size = 12.0f;
		menuStyle.shadow.offset = Vector2f{ 0.0f, 3.0f };
		menuStyle.shadow.color = UiColor{ 0.0f, 0.0f, 0.0f, 0.55f };

		const auto menuButton{ [menuStyle](const zen::StringView label, auto&& onClick)
		{
			return Button().PreferredSize(Vector2f{ 280.0f, 48.0f }).Style(menuStyle)
				.Align(UiAlignment::Center)
				.MultiClickGuard(0.25f)
				.HoverScale(1.06f, 0.97f)	// ホバーで膨らみ、押下で沈む
				.Transition(UiWidget::kRenderScaleProperty, 0.12f, UiEasing::CubicOut)
				.OnClick(std::forward<decltype(onClick)>(onClick))
				.Children(Text().Content(label).FontSize(22.0f).Anchors(UiAnchorPreset::Center));
		} };

		// ポーズを開いたときの初期フォーカス先(パッド/キーボード操作の起点)。
		// ラムダへ持ち出す参照は生ポインタでなく弱ハンドル(ツリー再構築後の使用でも安全)。
		zen::ui::UiWidgetHandle resumeHandle{};
		auto resumeButton{ menuButton(u8"再開", [&model] { model.paused.Set(false); })
			.CaptureHandle(resumeHandle).Build() };

		return Overlay().Children(
			// HUD 左上: HP テキスト+バー(0.15s CubicOut の中断可能ブレンド)+操作ボタン
			VStack().Anchors(UiAnchorPreset::TopLeft).Margin(24.0f).Spacing(8.0f).Children(
				Text().FontSize(28.0f).BindText(
					[&model] { return FormatText("HP %d", static_cast<int>(model.health.Get())); }),
				ProgressBar().PreferredSize(Vector2f{ 320.0f, 18.0f }).CornerRadius(6.0f)
					.FillColor(UiColor{ 0.85f, 0.2f, 0.2f, 1.0f })
					.BackgroundColor(UiColor{ 0.08f, 0.08f, 0.10f, 0.9f })
					.Transition(UiProgressBar::kFillProperty, 0.15f, UiEasing::CubicOut)
					.BindFill([&model] { return model.health.Get() / model.maxHealth.Get(); }),
				HStack().Spacing(8.0f).Children(
					Button().PreferredSize(Vector2f{ 130.0f, 36.0f }).CornerRadius(6.0f)
						.OnClick([&model]
						{
							const float next{ model.health.Peek() - 15.0f };
							model.health.Set(next > 0.0f ? next : 0.0f);
						})
						.Children(Text().Content(u8"ダメージ").FontSize(18.0f).Anchors(UiAnchorPreset::Center)),
					Button().PreferredSize(Vector2f{ 130.0f, 36.0f }).CornerRadius(6.0f)
						.OnClick([&model]
						{
							const float next{ model.health.Peek() + 20.0f };
							const float max{ model.maxHealth.Peek() };
							model.health.Set(next < max ? next : max);
						})
						.Children(Text().Content(u8"回復").FontSize(18.0f).Anchors(UiAnchorPreset::Center)))),
			// 弾薬 右下
			Text().Anchors(UiAnchorPreset::BottomRight).Margin(24.0f).FontSize(22.0f)
				.BindText([&model] { return FormatText("%d / 48", model.ammo.Get()); }),
			// ポーズ開始 右上(開くと同時に「再開」へフォーカス=パッド/キーボード操作の起点)
			Button().Anchors(UiAnchorPreset::TopRight).Margin(24.0f)
				.PreferredSize(Vector2f{ 130.0f, 36.0f }).CornerRadius(6.0f)
				.OnClick([&model, resumeHandle]
				{
					model.paused.Set(true);
					if (g_uiSystem != nullptr)
					{
						// ハンドル解決(破棄済みなら no-op)。生ポインタのキャプチャは持ち出し禁止の例示。
						g_uiSystem->GetRoot().GetInputDispatcher().GetFocusManager().SetFocus(resumeHandle);
					}
				})
				.Children(Text().Content(u8"ポーズ").FontSize(18.0f).Anchors(UiAnchorPreset::Center)),
			// ポーズメニュー(全画面。0.2s フェード。退場中はレイアウト維持のまま薄くなって遅延 unmount)
			// 中身は ScrollBox: 高さ 300 を超える分はホイールでスクロール(バー表示・クリップ)。
			Show([&model] { return model.paused.Get(); })
				.Anchors(UiAnchorPreset::Fill)
				.Transition(UiShow::kOpacityProperty, 0.2f, UiEasing::QuadOut)
				.Children(Overlay().Children(
					// 暗幕(下をクリック不可に)。上から下へ濃くなるグラデーション。
					Image().Anchors(UiAnchorPreset::Fill)
						.Gradient(UiColor{ 0.0f, 0.0f, 0.0f, 0.45f }, UiColor{ 0.0f, 0.0f, 0.05f, 0.8f }),
					ScrollBox().Anchors(UiAnchorPreset::Center).PreferredSize(Vector2f{ 340.0f, 300.0f })
						.Children(VStack().Spacing(12.0f).Children(
							Text().Content(u8"ポーズ").FontSize(40.0f).Align(UiAlignment::Center),
							std::move(resumeButton),
							menuButton(u8"設定(無効の例)", [] {}).Enabled(false),
							HStack().Spacing(8.0f).Align(UiAlignment::Center).Children(
								Text().Content(u8"音量").FontSize(18.0f),
								Slider().PreferredSize(Vector2f{ 150.0f, 18.0f })
									.BindValue([&model] { return model.volume.Get(); })
									.OnValueChanged([&model](const float value) { model.volume.Set(value); }),
								Text().FontSize(18.0f).BindText([&model]
								{
									return FormatText("%d%%", static_cast<int>(model.volume.Get() * 100.0f + 0.5f));
								})),
							HStack().Spacing(8.0f).Align(UiAlignment::Center).Children(
								CheckBox()
									.BindChecked([&model] { return model.vsync.Get(); })
									.OnChanged([&model](const bool value) { model.vsync.Set(value); }),
								Text().Content(u8"垂直同期").FontSize(18.0f)),
							menuButton(u8"タイトルへ戻る", [&model] { model.paused.Set(false); })))))
		).Build();
	}

	// UIスケールの強制(0=モニタDPI自動)。DPI環境が手元に無いときの検証と、
	// ユーザー設定としてのUI拡大(アクセシビリティ)を兼ねる。
	zen::CVarFloat g_cvarUiScaleOverride{ u8"ui.scaleOverride", 0.0f,
		u8"UIコンテンツスケールの強制(0=モニタDPI自動)。例: 1.5" };

	// マークアップ(JSON)からの UI ロードとホットリロード(dev 経路)。
	zen::ConsoleCommand g_cmdUiLoad{ u8"ui.load",
		u8"UI マークアップ(JSON)を読み込んでゲームUIレイヤーへ載せる。引数: <パス>(Assets 相対も可)",
		[](zen::Span<const zen::StringView> args)
		{
			if (g_uiSystem == nullptr || args.size() < 1)
			{
				return;
			}
			// 絶対/相対をそのまま試し、無ければ Assets ディレクトリ相対で探す。
			zen::Path path{ args[0] };
			if (!zen::IFileProvider::GetPhysicalProvider().FileExists(path))
			{
				path = zen::PathOps::Combine(zen::Paths::AssetDirectory(), args[0]);
			}
			(void)g_uiSystem->GetLayoutHost().LoadFile(path.ToView());
		} };

	zen::CVarBool g_cvarUiHotReload{ u8"ui.hotreload", true,
		u8"UI マークアップ(ui.load したファイル)の変更を監視して自動で再構築する" };

	// cooked 資産(.znasset / ResUiLayout)からの読み込み。**JSON パースは走らない**(シッピングの経路)。
	zen::ConsoleCommand g_cmdUiLoadAsset{ u8"ui.loadasset",
		u8"cooked UI レイアウト(.znasset)を読み込んでゲームUIレイヤーへ載せる。引数: <パス>",
		[](zen::Span<const zen::StringView> args)
		{
			if (g_uiSystem == nullptr || args.size() < 1 || g_uiResources == nullptr)
			{
				return;
			}
			zen::Path path{ args[0] };
			if (!zen::IFileProvider::GetPhysicalProvider().FileExists(path))
			{
				path = zen::PathOps::Combine(zen::Paths::AssetDirectory(), args[0]);
			}
			(void)g_uiSystem->GetLayoutHost().LoadAsset(*g_uiResources, path.ToView());
		} };

	// 現在のゲームUIレイヤーを JSON へ書き出す(DSL で組んだ画面をマークアップの雛形にする)。
	zen::ConsoleCommand g_cmdUiSave{ u8"ui.save",
		u8"現在のゲームUIレイヤーを JSON へ保存する。引数: <パス>",
		[](zen::Span<const zen::StringView> args)
		{
			if (g_uiSystem == nullptr || args.size() < 1)
			{
				return;
			}
			const zen::ui::UiWidget* const content{ g_uiSystem->GetRoot().GetLayer(zen::ui::UiRoot::kGameLayer) };
			if (content == nullptr)
			{
				return;
			}
			zen::String error{};
			const zen::String json{ zen::ui::UiLayoutSerializer::SaveToJson(*content, true, &error) };
			if (json.IsEmpty())
			{
				return;
			}
			zen::IFileProvider& files{ zen::IFileProvider::GetPhysicalProvider() };
			const zen::Path path{ args[0] };
			if (std::unique_ptr<zen::IFileHandle> handle{ files.OpenWrite(path) })
			{
				(void)handle->Write(zen::Span<const std::byte>{
					reinterpret_cast<const std::byte*>(json.GetData()), json.Len() });
			}
		} };

	// 起動引数(--cvars="ui.demo=1")は UiSystem 生成より前に処理されるため、要求を保留して
	// 生成時に反映する。
	bool g_demoRequestedBeforeInit{ false };
	bool g_demoPauseRequestedBeforeInit{ false };

	zen::ConsoleCommand g_cmdUiDemoPause{ u8"ui.demo.pause", u8"デモのポーズメニューを開閉(スクリーンショット検証用)",
		[](zen::Span<const zen::StringView>)
		{
			if (g_demoModel != nullptr)
			{
				g_demoModel->paused.Set(!g_demoModel->paused.Peek());
			}
			else
			{
				g_demoPauseRequestedBeforeInit = true;
			}
		} };

	zen::ConsoleCommand g_cmdUiDemo{ u8"ui.demo", u8"ゲームUIフレームワークのデモHUDを表示/消去",
		[](zen::Span<const zen::StringView>)
		{
			if (g_uiSystem != nullptr)
			{
				// ゲームUIレイヤーのみを差し替える(シーン viewport スロットのレイヤーは触らない)。
				zen::ui::UiRoot& root{ g_uiSystem->GetRoot() };
				if (root.GetLayer(zen::ui::UiRoot::kGameLayer) != nullptr)
				{
					root.SetLayer(zen::ui::UiRoot::kGameLayer, nullptr);
					g_demoModel.reset();
				}
				else
				{
					g_demoModel = std::make_unique<UiDemoModel>();
					root.SetLayer(zen::ui::UiRoot::kGameLayer, BuildDemoContent(*g_demoModel));
				}
			}
			else
			{
				g_demoRequestedBeforeInit = true;
			}
		} };
}

namespace zen
{
	/** ゲームパッド→navアクション変換(InputSystem のアクションを読むだけ。デバイス非所有)。 */
	struct UiSystem::GamepadNav final
	{
		static constexpr float kStickThreshold{ 0.6f };
		static constexpr int32_t kContextPriority{ 100 }; // エディタカメラ(0)より上=フォーカス中は consume で奪う

		// アクション名(UI ナビ専用)
		static constexpr const char8_t* kNavUp{ u8"ui.navUp" };
		static constexpr const char8_t* kNavDown{ u8"ui.navDown" };
		static constexpr const char8_t* kNavLeft{ u8"ui.navLeft" };
		static constexpr const char8_t* kNavRight{ u8"ui.navRight" };
		static constexpr const char8_t* kNavAccept{ u8"ui.navAccept" };
		static constexpr const char8_t* kNavBack{ u8"ui.navBack" };
		static constexpr const char8_t* kNavStickY{ u8"ui.navStickY" };

		input::InputSystem* input{ nullptr };
		input::InputMappingContext context{ u8"UiNav" };
		bool contextActive{ false };
		float previousStickY{ 0.0f };

		~GamepadNav()
		{
			if (contextActive && input != nullptr)
			{
				input->RemoveMappingContext(context);
			}
		}

		void Bind(input::InputSystem& system)
		{
			input = &system;
			const auto registerBoolAction{ [&system](const char8_t* const name)
			{
				system.RegisterAction(input::InputActionDesc{
					.name = String{ name }, .valueType = input::InputActionValueType::Bool });
			} };
			registerBoolAction(kNavUp);
			registerBoolAction(kNavDown);
			registerBoolAction(kNavLeft);
			registerBoolAction(kNavRight);
			registerBoolAction(kNavAccept);
			registerBoolAction(kNavBack);
			system.RegisterAction(input::InputActionDesc{
				.name = String{ kNavStickY }, .valueType = input::InputActionValueType::Axis1D });

			// D-Pad/フェイス=押下エッジ(Pressed トリガ)、左スティックY=生値(エッジ検出は Poll 側)。
			// consumeInput 既定 true = フォーカス中(コンテキスト積載中)は下位のエディタカメラへ届かない。
			const auto buttonBinding{ [this](const char8_t* const action, const input::GamepadButton button)
			{
				input::InputBindingDesc binding{};
				binding.actionName = String{ action };
				binding.control = input::ControlId::FromGamepadButton(button);
				binding.triggers.push_back(input::InputTriggerDesc{ .kind = input::TriggerKind::Pressed });
				context.AddBinding(binding);
			} };
			buttonBinding(kNavUp, input::GamepadButton::DPadUp);
			buttonBinding(kNavDown, input::GamepadButton::DPadDown);
			buttonBinding(kNavLeft, input::GamepadButton::DPadLeft);
			buttonBinding(kNavRight, input::GamepadButton::DPadRight);
			buttonBinding(kNavAccept, input::GamepadButton::FaceDown);
			buttonBinding(kNavBack, input::GamepadButton::FaceRight);
			input::InputBindingDesc stickBinding{};
			stickBinding.actionName = String{ kNavStickY };
			stickBinding.control = input::ControlId::FromGamepadAxis(input::GamepadAxis::LeftY);
			stickBinding.triggers.push_back(input::InputTriggerDesc{
				.kind = input::TriggerKind::Down, .actuationThreshold = 0.0f }); // 生値を常に読めるように
			context.AddBinding(stickBinding);
		}

		void Poll(ui::UiInputDispatcher& dispatcher)
		{
			if (input == nullptr)
			{
				return;
			}
			// フォーカスの有無でコンテキストを積み降ろしする(Unity のアクションマップ切替と同型)。
			// 積載は次フレームの InputSystem::Tick から効く=フォーカス取得フレームは 1 フレーム遅延。
			const bool focused{ dispatcher.GetFocusManager().GetFocused() != nullptr };
			if (focused != contextActive)
			{
				if (focused) { input->AddMappingContext(context, kContextPriority); }
				else { input->RemoveMappingContext(context); }
				contextActive = focused;
				previousStickY = 0.0f;
			}
			if (!focused)
			{
				return;
			}

			const auto triggered{ [this](const char8_t* const action)
			{
				return input->GetActionEvent(action) == input::InputTriggerEvent::Triggered;
			} };
			if (triggered(kNavUp)) { dispatcher.QueueNavAction(ui::UiNavAction::Up); }
			if (triggered(kNavDown)) { dispatcher.QueueNavAction(ui::UiNavAction::Down); }
			if (triggered(kNavLeft)) { dispatcher.QueueNavAction(ui::UiNavAction::Left); }
			if (triggered(kNavRight)) { dispatcher.QueueNavAction(ui::UiNavAction::Right); }
			if (triggered(kNavAccept)) { dispatcher.QueueNavAction(ui::UiNavAction::Accept); }
			if (triggered(kNavBack)) { dispatcher.QueueNavAction(ui::UiNavAction::Back); }

			// 左スティック: 閾値をまたいだフレームで1回だけ発火(リピートは将来)。
			const float y{ input->GetActionValue(kNavStickY).x };
			if (y <= -kStickThreshold && previousStickY > -kStickThreshold) { dispatcher.QueueNavAction(ui::UiNavAction::Up); }
			if (y >= kStickThreshold && previousStickY < kStickThreshold) { dispatcher.QueueNavAction(ui::UiNavAction::Down); }
			previousStickY = y;
		}
	};

	UiSystem::UiSystem()
		: _fontProvider{ std::make_unique<ImGuiFontProvider>() }
		, _inputBackend{ std::make_unique<UiInputBackend>(*this) }
		, _gamepadNav{ std::make_unique<GamepadNav>() }
		, _layoutHost{ std::make_unique<UiLayoutHost>(_root, ui::UiRoot::kGameLayer) }
	{
		// signal(UiState::Set 等)はゲームスレッド専用。デバッグ検証の基準スレッドをここで固定する。
		ui::UiSignalThread::SetOwningThreadToCurrent();
		_root.SetFontProvider(_fontProvider.get());
		g_uiSystem = this;

		// 入力リスナー登録(登録順=配信順: ImGui → ゲームUI → viewport client の並びになるよう、
		// EngineLoop は UiSystem を viewport client リスナーより先に生成する)。
		if (UiApplication* const application{ UiApplication::GetInstance() })
		{
			application->AddInputListener(_inputBackend.get());
		}

		if (g_demoRequestedBeforeInit)
		{
			g_demoRequestedBeforeInit = false;
			g_demoModel = std::make_unique<UiDemoModel>();
			_root.SetLayer(ui::UiRoot::kGameLayer, BuildDemoContent(*g_demoModel));
			if (g_demoPauseRequestedBeforeInit)
			{
				g_demoPauseRequestedBeforeInit = false;
				g_demoModel->paused.Set(true);
			}
		}
	}

	UiSystem::~UiSystem()
	{
		if (g_uiSystem == this)
		{
			g_uiSystem = nullptr;
			g_uiResources = nullptr;
			g_demoModel.reset();
		}
	}

	void UiSystem::SetResourceManager(ResourceManager* const resources) noexcept
	{
		// cooked 資産の読み込み元。UiSystem 自身はリソースを持たない(コンソールコマンド ui.loadasset と
		// 将来のゲーム側ロードが使う入口)ので、非所有ポインタを1本置くだけでよい。
		g_uiResources = resources;
	}

	void UiSystem::SetInputSystem(input::InputSystem* const system)
	{
		if (system != nullptr)
		{
			_gamepadNav->Bind(*system);
		}
	}

	void UiSystem::DispatchInput(const float deltaSeconds)
	{
		ui::UiInputDispatcher& dispatcher{ _root.GetInputDispatcher() };
		_gamepadNav->Poll(dispatcher);
		dispatcher.Dispatch(deltaSeconds);
	}

	void UiSystem::Update(
		const float deltaSeconds, const uint32_t viewportWidth, const uint32_t viewportHeight, const float dpiScale)
	{
		// 実効スケール = モニタDPI(override 指定時はそちら)。レイアウトは論理px(物理/scale)で行い、
		// テキストは物理解像度でラスタライズ、描画・入力は縁で変換する(UiCore はスケールを知らない)。
		const float overrideScale{ g_cvarUiScaleOverride.Get() };
		float scale{ overrideScale > 0.01f ? overrideScale : dpiScale };
		if (scale <= 0.1f)
		{
			scale = 1.0f;
		}
		_contentScale = scale;
		_fontProvider->SetContentScale(scale);

		_root.BeginFrame();

		// マークアップのホットリロード(dev): 変更があればレイヤーを丸ごと再構築する。
		// BeginFrame の後(=フレーム番号が進んだ後)かつ binding flush の前に置く
		// ── このフレームの新ツリーがそのまま layout/paint へ流れる。
		_layoutHost->SetWatchEnabled(g_cvarUiHotReload.Get());
		_layoutHost->PollHotReload(deltaSeconds);

		_root.SetViewportSize(Vector2f{
			static_cast<float>(viewportWidth) / scale, static_cast<float>(viewportHeight) / scale });
		// binding が目標を書く → 遷移が同フレームで dt ぶん進む → レイアウト/描画に反映、の順。
		_root.GetScheduler().Flush();
		_root.TickAnimations(deltaSeconds);
		_root.UpdateLayout();
		_root.PaintIfNeeded(_drawList);
	}
}
