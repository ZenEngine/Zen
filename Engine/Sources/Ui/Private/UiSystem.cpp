#include "ImGuiFontProvider.h"
#include "UiClipboardBridge.h"
#include "UiFontAtlasUploader.h"
#include "UiInputBackend.h"
#include "UiWidgetInspector.h"
#include <ZnAppCore/PlatformBase/PlatformBaseWindow.h>
#include <ZnCore/Reflection/Cast.h>
#include <ZnUiCore/Input/UiInputDispatcher.h>
#include <ZnUiCore/Text/FreeTypeFontProvider.h>
#include <ZnUiCore/Signals/UiState.h>
#include <ZnUiCore/Style/UiStyles.h>
#include <ZnUiCore/Widgets/UiProgressBar.h>
#include <ZnUiCore/Widgets/UiShow.h>
#include <ZnCore/Misc/Path.h>
#include <ZnInput/InputTypes.h>

#include <ZnCore/Console/Console.h>
#include <ZnCore/Misc/Paths.h>
#include <ZnInput/InputSystem.h>
#include <ZnUi/UiApplication.h>
#include <ZnUi/UiRenderer.h>
#include <ZnUi/Widgets/UiWindow.h>
#include <ZnAppCore/PlatformBase/PlatformBaseApplication.h>
#include <ZnUi/UiLayoutHost.h>
#include <ZnUiCore/Widgets/UiScreenStack.h>
#include <ZnUi/UiSystem.h>
#include <ZnFileSystem/FileHandle.h>
#include <ZnFileSystem/IFileProvider.h>
#include <ZnUiCore/Dsl/UiBuilders.h>
#include <ZnUiCore/Serialization/UiLayoutSerializer.h>
#include <ZnUiCore/Signals/UiSignalThread.h>

#include <cstdio>

namespace
{
	zen::UiSystem* g_uiSystem{ nullptr };

	// デモ/設定画面(非所有 = 画面スタックが所有)。閉じるのは RemoveScreen だけ。
	zen::ui::UiScreen* g_demoScreen{ nullptr };
	zen::ui::UiScreen* g_settingsScreen{ nullptr };

	/** DSL で組んだ画面を既定の UiScreen で包んで積む(入力はゲームにも届き、ナビでフォーカスできる)。 */
	[[nodiscard]] zen::ui::UiScreen* PushWrappedScreen(const zen::StringView layer, std::unique_ptr<zen::ui::UiWidget> content)
	{
		if (g_uiSystem == nullptr)
		{
			return nullptr;
		}
		return g_uiSystem->GetScreens().Push(layer, zen::ui::UiScreen::Wrap(std::move(content)));
	}

	void RemoveScreen(zen::ui::UiScreen*& screen)
	{
		if (screen != nullptr && g_uiSystem != nullptr)
		{
			zen::ui::UiScreen* const removing{ screen };
			screen = nullptr;	// 先に外す(破棄中の再入で二重に外さない)
			g_uiSystem->GetScreens().Remove(*removing);
		}
	}

	[[nodiscard]] const zen::ui::UiWidget* WrappedContent(const zen::ui::UiScreen& screen)
	{
		const zen::ui::UiChildList children{ screen.GetChildren() };
		return children.empty() ? nullptr : children[0];
	}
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
		menuStyle.shadow.color = zen::LinearColor::FromSrgb(0.0f, 0.0f, 0.0f, 0.55f);

		const auto menuButton{ [menuStyle](const zen::StringView label, auto&& onClick)
		{
			return Button().PreferredSize(Vector2f{ 280.0f, 48.0f }).Style(menuStyle)
				.Align(UiAlignment::Center)
				.MultiClickGuard(0.25f)
				.HoverScale(1.06f, 0.97f)	// ホバーで膨らみ、押下で沈む
				.Transition(UiWidget::kRenderScaleProperty, 0.12f, UiEasing::CubicOut)
				.OnClick(std::forward<decltype(onClick)>(onClick))
				.Children(Text().Content(label).FontSize(22.0f));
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
					.FillColor(zen::LinearColor::FromSrgb(0.85f, 0.2f, 0.2f, 1.0f))
					.BackgroundColor(zen::LinearColor::FromSrgb(0.08f, 0.08f, 0.10f, 0.9f))
					.Transition(UiProgressBar::kFillProperty, 0.15f, UiEasing::CubicOut)
					.BindFill([&model] { return model.health.Get() / model.maxHealth.Get(); }),
				HStack().Spacing(8.0f).Children(
					Button().PreferredSize(Vector2f{ 130.0f, 36.0f }).CornerRadius(6.0f)
						.OnClick([&model]
						{
							const float next{ model.health.Peek() - 15.0f };
							model.health.Set(next > 0.0f ? next : 0.0f);
						})
						.Children(Text().Content(u8"ダメージ").FontSize(18.0f)),
					Button().PreferredSize(Vector2f{ 130.0f, 36.0f }).CornerRadius(6.0f)
						.OnClick([&model]
						{
							const float next{ model.health.Peek() + 20.0f };
							const float max{ model.maxHealth.Peek() };
							model.health.Set(next < max ? next : max);
						})
						.Children(Text().Content(u8"回復").FontSize(18.0f)))),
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
				.Children(Text().Content(u8"ポーズ").FontSize(18.0f)),
			// ポーズメニュー(全画面。0.2s フェード。退場中はレイアウト維持のまま薄くなって遅延 unmount)
			// 中身は ScrollBox: 高さ 300 を超える分はホイールでスクロール(バー表示・クリップ)。
			Show([&model] { return model.paused.Get(); })
				.Anchors(UiAnchorPreset::Fill)
				.Transition(UiShow::kOpacityProperty, 0.2f, UiEasing::QuadOut)
				.Children(Overlay().Children(
					// 暗幕(下をクリック不可に)。上から下へ濃くなるグラデーション。
					Image().Anchors(UiAnchorPreset::Fill)
						.Gradient(zen::LinearColor::FromSrgb(0.0f, 0.0f, 0.0f, 0.45f), zen::LinearColor::FromSrgb(0.0f, 0.0f, 0.05f, 0.8f)),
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

	//--- ui.settings: 「設定ウィンドウ 1 枚」の実測用(UiToolkit.md M4)。
	// メニューバー / テキストボックス(IME) / ドロップダウン(ボタン+メニュー) / ツールチップ / スライダー / チェック。

	struct UiSettingsModel final
	{
		zen::ui::UiState<zen::String> playerName{ zen::String{ u8"Player" } };
		zen::ui::UiState<zen::String> memo{ zen::String{} };
		zen::ui::UiState<int> resolutionIndex{ 1 };
		zen::ui::UiState<bool> fullscreen{ false };
		zen::ui::UiState<bool> vsync{ true };
		zen::ui::UiState<bool> showFps{ false };
		zen::ui::UiState<float> uiScale{ 0.5f };
		zen::ui::UiState<float> master{ 0.8f };
		zen::ui::UiState<float> music{ 0.6f };
		zen::ui::UiState<zen::String> status{ zen::String{ u8"" } };
		zen::ui::UiWidgetHandle menuBar{};	// ui.settings.menu(スクリーンショット検証用)
		zen::ui::UiWidgetHandle tabs{};		// カテゴリ一覧(左)→タブ選択
		zen::ui::UiWidgetHandle list{};		// edit.delete の文脈判定
		zen::ui::UiState<float> sidebarWidth{ 150.0f };
	};

	std::unique_ptr<UiSettingsModel> g_settingsModel;

	// 設定デモのコマンド(メニュー/ボタン/ショートカットが同じ id を参照する)。
	const zen::ui::UiCommandId kCmdSave{ u8"settings.save" };
	const zen::ui::UiCommandId kCmdReset{ u8"settings.reset" };
	const zen::ui::UiCommandId kCmdOpenFile{ u8"file.open" };
	const zen::ui::UiCommandId kCmdDelete{ u8"edit.delete" };
	const zen::ui::UiCommandId kCmdShowFps{ u8"view.showFps" };

	void RegisterSettingsCommands(zen::ui::UiCommandRegistry& registry)
	{
		using namespace zen;
		ui::UiCommandDesc desc{};
		desc.id = kCmdSave; desc.label = String{ u8"保存" }; desc.description = String{ u8"設定を保存する" };
		desc.defaultChord = InputChord{ Key::S, KeyModifier::Ctrl };
		registry.Register(desc);
		desc = ui::UiCommandDesc{};
		desc.id = kCmdReset; desc.label = String{ u8"既定値に戻す" }; desc.defaultChord = InputChord{ Key::R, KeyModifier::Ctrl };
		registry.Register(desc);
		desc = ui::UiCommandDesc{};
		desc.id = kCmdOpenFile; desc.label = String{ u8"ファイルを開く…" }; desc.defaultChord = InputChord{ Key::O, KeyModifier::Ctrl };
		registry.Register(desc);
		desc = ui::UiCommandDesc{};
		desc.id = kCmdDelete; desc.label = String{ u8"削除" }; desc.description = String{ u8"選択中の項目を削除(リストにフォーカスがあるとき)" };
		desc.defaultChord = InputChord{ Key::Delete, KeyModifier::None };
		registry.Register(desc);
		desc = ui::UiCommandDesc{};
		desc.id = kCmdShowFps; desc.label = String{ u8"FPS を表示" }; desc.defaultChord = InputChord{ Key::F, KeyModifier::Ctrl };
		registry.Register(desc);
	}

	constexpr const char8_t* kResolutionNames[]{ u8"1280 x 720", u8"1920 x 1080", u8"2560 x 1440", u8"3840 x 2160" };

	std::unique_ptr<zen::ui::UiWidget> BuildSettingsContent(UiSettingsModel& model)
	{
		using namespace zen::ui;
		using zen::Vector2f;
		using zen::String;
		using zen::StringView;

		const UiTextStyle label{ 16.0f, zen::LinearColor::FromSrgb(0.85f, 0.87f, 0.92f, 1.0f) };

		// 行: ラベル + コントロール(Grid の 1 行。列 0=Auto, 列 1=Star)。
		int gridRow{ 0 };
		const auto row{ [label, &gridRow](UiGridBuilder&& grid, const StringView caption, auto&& control, const StringView tip = {})
		{
			const uint16_t r{ static_cast<uint16_t>(gridRow++) };
			return std::move(grid).Children(
				Text().Style(label).Content(caption).GridCell(r, 0).Margin(UiMargin{ 0.0f, 6.0f, 16.0f, 6.0f }).ToolTip(tip),
				std::forward<decltype(control)>(control).GridCell(r, 1).Margin(UiMargin{ 0.0f, 2.0f, 0.0f, 2.0f }));
		} };
		const auto newGrid{ [&gridRow]
		{
			gridRow = 0;
			return Grid().Columns({ UiGridLength::Auto(), UiGridLength::Star() }).Rows({ UiGridLength::Auto() }).Spacing(Vector2f{ 0.0f, 2.0f });
		} };

		// ドロップダウン = コンボボックス(モデル→UI は BindSelected、操作は OnSelectionChanged)。
		auto dropdown{ ComboBox().PreferredSize(Vector2f{ 220.0f, 30.0f })
			.Items({ kResolutionNames[0], kResolutionNames[1], kResolutionNames[2], kResolutionNames[3] })
			.BindSelected([&model] { return model.resolutionIndex.Get(); })
			.OnSelectionChanged([&model](const std::size_t index) { model.resolutionIndex.Set(static_cast<int>(index)); }) };
		// 検索付きコンボの例(言語: しきい値 10 以上で検索欄が出る)。
		auto languageCombo{ ComboBox().PreferredSize(Vector2f{ 220.0f, 30.0f }).Placeholder(u8"言語を選択")
			.Items({ u8"日本語", u8"English", u8"Deutsch", u8"Français", u8"Español", u8"Italiano", u8"Português", u8"Русский",
				u8"한국어", u8"中文(简体)", u8"中文(繁體)", u8"Polski", u8"Türkçe" })
			.OnSelectionChanged([&model](const std::size_t index) { model.status.Set(String{ u8"言語: " } + FormatText("#%d", static_cast<int>(index))); }) };

		const auto percent{ [](const float value)
		{
			return FormatText("%d%%", static_cast<int>(value * 100.0f + 0.5f));
		} };
		const auto sliderRow{ [label, percent](zen::ui::UiState<float>& state)
		{
			return HStack().Spacing(8.0f).Align(UiAlignment::Center).Children(
				Slider().PreferredSize(Vector2f{ 180.0f, 18.0f })
					.BindValue([&state] { return state.Get(); })
					.OnValueChanged([&state](const float value) { state.Set(value); }),
				Text().Style(label).BindText([&state, percent] { return percent(state.Get()); }));
		} };

		// メニューバー: 開くたびに工場が呼ばれる(チェック状態は最新)。
		auto menuBar{ MenuBar().CaptureHandle(model.menuBar)
			.Menu(u8"ファイル", [&model]
			{
				return Menu()
					.CommandItem(kCmdSave)
					.CommandItem(kCmdReset)
					.CommandItem(kCmdOpenFile)
					.CommandItem(kCmdDelete)
					.Separator()
					.SubMenu(u8"最近使った設定", []
					{
						return Menu().Item(u8"competitive.cfg", [] {}).Item(u8"cinematic.cfg", [] {});
					})
					.Separator()
					.Item(u8"別ウィンドウで開く…", [&model]
					{
						if (g_uiSystem == nullptr)
						{
							return;
						}
						// 追加 OS 窓: 独自の UiRoot(フォーカス/IME/ポップアップも窓ごと)。閉じるボタン or × で閉じる。
						// 所有者=設定レイヤーのスコープ(設定を閉じれば窓も閉じ、&model のダングリングを防ぐ)。
						UiMountScope* const owner{ g_settingsScreen != nullptr ? g_settingsScreen->GetMountScope() : nullptr };
						static zen::UiWindowSurface* s_surface{ nullptr };
						const UiTextStyle subStyle{ 15.0f, zen::LinearColor::FromSrgb(0.85f, 0.87f, 0.92f, 1.0f) };
						s_surface = g_uiSystem->OpenWindow(u8"サブウィンドウ", 480, 320,
							Overlay().Children(
								Image().Anchors(UiAnchorPreset::Fill).Gradient(zen::LinearColor::FromSrgb(0.14f, 0.15f, 0.18f, 1.0f), zen::LinearColor::FromSrgb(0.10f, 0.11f, 0.13f, 1.0f)),
								VStack().Anchors(UiAnchorPreset::Fill).Margin(16.0f).Spacing(10.0f).Children(
									Text().Style(UiTextStyle{ 20.0f, zen::LinearColor::FromSrgb(0.55f, 0.85f, 1.0f, 1.0f) }).Content(u8"別ウィンドウ"),
									Text().Style(subStyle).Content(u8"この窓は独自の UiRoot を持ちます(フォーカス・IME・ポップアップも窓ごと)。"),
									TextBox().Align(UiAlignment::Stretch).Placeholder(u8"ここにも入力できます")
										.OnSubmit([&model](const StringView text) { model.status.Set(String{ u8"サブ窓から: " } + String{ text }); }),
									ComboBox().Items({ u8"低", u8"中", u8"高" }).Selected(1),
									DropZone().Align(UiAlignment::Stretch).PreferredSize(Vector2f{ 0.0f, 60.0f }).Label(u8"ここにファイルをドロップ")
										.OnDrop([&model](const zen::Span<const StringView> paths) { model.status.Set(String{ u8"サブ窓にドロップ: " } + String{ paths[0] }); }),
									Button().PreferredSize(Vector2f{ 120.0f, 32.0f }).CornerRadius(6.0f)
										.OnClick([] { if (g_uiSystem != nullptr && s_surface != nullptr) { g_uiSystem->CloseWindow(*s_surface); } })
										.Children(Text().Style(subStyle).Content(u8"閉じる")))).Build(), owner);
					})
					.Item(u8"フォルダを選ぶ…", [&model]
					{
						if (g_uiSystem == nullptr || g_uiSystem->GetPlatformApplication() == nullptr)
						{
							return;
						}
						zen::FileDialogOptions options{};
						options.title = u8"フォルダを選択";
						options.owner = g_uiSystem->GetMainPlatformWindow();
						String path;
						model.status.Set(g_uiSystem->GetPlatformApplication()->ShowFolderDialog(options, path)
							? String{ u8"フォルダ: " } + path.ToView() : String{ u8"キャンセルされました" });
					})
					.Item(u8"確認ダイアログ(UI)", [&model]
					{
						if (g_uiSystem == nullptr)
						{
							return;
						}
						static const StringView kButtons[]{ u8"保存", u8"保存しない", u8"キャンセル" };
						UiDialogDesc desc{};
						desc.title = u8"変更を保存しますか?";
						desc.message = u8"設定に未保存の変更があります。閉じる前に保存しますか?";
						desc.buttons = zen::Span<const StringView>{ kButtons, 3 };
						UiOpenDialog(g_uiSystem->GetRoot(), desc, zen::TDelegate<void(std::size_t)>::CreateLambda([&model](const std::size_t index)
						{
							model.status.Set(index == kUiDialogCancelled ? String{ u8"ダイアログ: キャンセル(Esc)" } : String{ u8"ダイアログ: " } + kButtons[index]);
						}), g_settingsScreen != nullptr ? g_settingsScreen->GetMountScope() : nullptr);	// 所有=設定画面
					})
					.Item(u8"メッセージ(ネイティブ)", [&model]
					{
						if (g_uiSystem == nullptr || g_uiSystem->GetPlatformApplication() == nullptr)
						{
							return;
						}
						const zen::MessageBoxResult result{ g_uiSystem->GetPlatformApplication()->ShowMessageBox(
							g_uiSystem->GetMainPlatformWindow(), u8"Zen", u8"ネイティブのメッセージボックスです。続けますか?",
							zen::MessageBoxButtons::YesNo, zen::MessageBoxIcon::Question) };
						model.status.Set(String{ result == zen::MessageBoxResult::Yes ? u8"MessageBox: はい" : u8"MessageBox: いいえ" });
					})
					.Separator()
					.Item(u8"閉じる", [] { RemoveScreen(g_settingsScreen); }, u8"Esc");
			})
			.Menu(u8"表示", [&model]
			{
				return Menu()
					.CommandItem(kCmdShowFps)
					.CheckItem(u8"垂直同期", model.vsync.Peek(), [&model](const bool value) { model.vsync.Set(value); })
					.Item(u8"無効な項目の例", [] {}, {}, /*enabled*/ false);
			})
			.Menu(u8"ヘルプ", [&model]
			{
				return Menu().Item(u8"バージョン情報", [&model] { model.status.Set(String{ u8"Zen UI Toolkit M5" }); });
			}) };

		// ページ(タブの中身): Grid 1 枚ずつ。
		auto playerPage{ row(row(newGrid(),
			u8"名前", TextBox().Align(UiAlignment::Stretch).Placeholder(u8"名前を入力")
				.BindText([&model] { return model.playerName.Get(); })
				.OnTextChanged([&model](const StringView text) { model.playerName.Set(String{ text }); })
				.OnSubmit([&model](const StringView text) { model.status.Set(String{ u8"名前を確定: " } + String{ text }); }),
			u8"IME で日本語も入力できます"),
			u8"メモ", TextBox().Align(UiAlignment::Stretch).MultiLine().Placeholder(u8"複数行(Ctrl+Enter で確定)")
				.OnTextChanged([&model](const StringView text) { model.memo.Set(String{ text }); })) };
		auto displayPage{ row(row(row(newGrid(),
			u8"解像度", std::move(dropdown), u8"ウィンドウの解像度"),
			u8"フルスクリーン", CheckBox().BindChecked([&model] { return model.fullscreen.Get(); })
				.OnChanged([&model](const bool value) { model.fullscreen.Set(value); }), u8"排他フルスクリーン(再起動が必要)"),
			u8"UI スケール", sliderRow(model.uiScale), u8"UI の拡大率") };
		displayPage = row(std::move(displayPage), u8"言語", std::move(languageCombo), u8"13 項目 → 検索欄付き");

		// リスト/ツリー(仮想化): 10 万行のリストと、3 段のツリー。
		auto listPage{ Splitter().Orientation(UiStackDirection::Horizontal).FirstLength(260.0f).MinLengths(120.0f, 120.0f)
			.Margin(UiMargin{ 8.0f, 8.0f, 8.0f, 8.0f })
			.Children(
				VStack().Spacing(4.0f).Margin(UiMargin{ 0.0f, 0.0f, 6.0f, 0.0f }).Children(
					Text().Style(label).Content(u8"ListView(100,000 行・複数選択)"),
					ListView().Align(UiAlignment::Stretch).Grow(1.0f).ItemCount(100000).RowHeight(24.0f)
						.CaptureHandle(model.list)
						.SelectionMode(UiSelectionMode::Multi)
						.RowFactory([label](const std::size_t index)
						{
							return Text().Style(label).Margin(UiMargin{ 8.0f, 3.0f, 0.0f, 0.0f })
								.Content(FormatText("Item %d", static_cast<int>(index)).ToView());
						})
						.OnActivated([&model](const std::size_t index) { model.status.Set(FormatText("リスト: %d を実行", static_cast<int>(index))); })),
				VStack().Spacing(4.0f).Margin(UiMargin{ 6.0f, 0.0f, 0.0f, 0.0f }).Children(
					Text().Style(label).Content(u8"TreeView(id = 親×10+n)"),
					TreeView().Align(UiAlignment::Stretch).Grow(1.0f).RowHeight(24.0f)
						.Adapter(
							[](const UiTreeNodeId node) -> std::size_t { return node == kUiTreeRoot ? 5 : (node < 1000 ? 4 : 0); },
							[](const UiTreeNodeId node, const std::size_t i) -> UiTreeNodeId { return node * 10 + i + 1; },
							[label](const UiTreeNodeId node) { return Text().Style(label).Content(FormatText("Node %d", static_cast<int>(node)).ToView()); })
						.OnActivated([&model](const std::size_t row) { model.status.Set(FormatText("ツリー行 %d を実行", static_cast<int>(row))); }))) };
		auto audioPage{ row(row(newGrid(),
			u8"マスター", sliderRow(model.master)),
			u8"音楽", sliderRow(model.music)) };

		// OS ファイル D&D の受け皿(エクスプローラからファイルを落とす)。
		auto dropZone{ DropZone().Align(UiAlignment::Stretch).PreferredSize(Vector2f{ 0.0f, 64.0f }).Margin(UiMargin{ 0.0f, 12.0f, 0.0f, 0.0f })
			.Label(u8"ここにファイルをドロップ(エクスプローラから)")
			.OnDrop([&model](const zen::Span<const StringView> paths)
			{
				model.status.Set(FormatText("%d 件をドロップ: ", static_cast<int>(paths.size())) + paths[0]);
			}) };

		// タグ(WrapPanel の例)。
		auto tags{ WrapPanel().Spacing(Vector2f{ 6.0f, 6.0f }).Margin(UiMargin{ 0.0f, 12.0f, 0.0f, 0.0f }) };
		for (const char8_t* const tag : { u8"FPS", u8"競技", u8"シネマティック", u8"省電力", u8"HDR", u8"レイトレ", u8"実験的" })
		{
			tags = std::move(tags).Children(Button().PreferredSize(Vector2f{ 0.0f, 26.0f }).CornerRadius(13.0f)
				.Children(Text().FontSize(13.0f).Content(tag).Margin(UiMargin{ 12.0f, 0.0f, 12.0f, 0.0f })));
		}

		auto tabControl{ TabControl().CaptureHandle(model.tabs)
			.Tab(u8"プレイヤー", ScrollBox().Anchors(UiAnchorPreset::Fill).Children(
				VStack().Margin(UiMargin{ 16.0f, 12.0f, 16.0f, 12.0f }).Children(std::move(playerPage).Align(UiAlignment::Stretch), std::move(dropZone), std::move(tags))), /*closable*/ false)
			.Tab(u8"表示", ScrollBox().Anchors(UiAnchorPreset::Fill).Children(std::move(displayPage).Margin(UiMargin{ 16.0f, 12.0f, 16.0f, 12.0f })), false)
			.Tab(u8"音量", ScrollBox().Anchors(UiAnchorPreset::Fill).Children(std::move(audioPage).Margin(UiMargin{ 16.0f, 12.0f, 16.0f, 12.0f })), false)
			.Tab(u8"リスト", std::move(listPage), false)
			.Tab(u8"閉じられるタブ", Text().Style(label).Content(u8"× で閉じる / ドラッグで並べ替え / Ctrl+Tab で巡回").Margin(16.0f)) };

		// 左: カテゴリ一覧(クリックでタブ選択)。右: タブ。仕切り(Splitter)で幅を変えられる。
		auto categories{ VStack().Spacing(4.0f).Margin(UiMargin{ 12.0f, 12.0f, 8.0f, 12.0f }) };
		static constexpr const char8_t* kCategoryNames[]{ u8"プレイヤー", u8"表示", u8"音量", u8"リスト" };
		for (std::size_t i{ 0 }; i < 4; ++i)
		{
			categories = std::move(categories).Children(
				Button().Align(UiAlignment::Stretch).PreferredSize(Vector2f{ 0.0f, 30.0f }).CornerRadius(4.0f)
					.OnClick([&model, i]
					{
						if (UiTabControl* const control{ zen::Cast<UiTabControl>(UiWidget::Resolve(model.tabs)) })
						{
							control->SelectTab(i);
						}
					})
					.Children(Text().Style(label).Content(kCategoryNames[i]).HorizontalAlignment(UiAlignment::Start).Margin(UiMargin{ 10.0f, 0.0f, 0.0f, 0.0f })));
		}

		// 設定全体のコマンド文脈(グローバルより優先。Delete はリストにフォーカスがあるときだけ実行可)。
		auto commands{ CommandScope().Anchors(UiAnchorPreset::Fill)
			.Handle(kCmdSave, [&model] { model.status.Set(String{ u8"保存しました: " } + model.playerName.Peek()); })
			.Handle(kCmdReset, [&model]
			{
				model.playerName.Set(String{ u8"Player" });
				model.resolutionIndex.Set(1);
				model.uiScale.Set(0.5f);
				model.status.Set(String{ u8"既定値に戻しました" });
			})
			.Handle(kCmdOpenFile, [&model]
			{
				if (g_uiSystem == nullptr || g_uiSystem->GetPlatformApplication() == nullptr)
				{
					return;
				}
				const zen::FileDialogFilter filters[]{ { u8"画像", u8"*.png;*.jpg;*.hdr" }, { u8"すべて", u8"*.*" } };
				zen::FileDialogOptions options{};
				options.title = u8"画像を選択";
				options.filters = zen::Span<const zen::FileDialogFilter>{ filters, 2 };
				options.multiSelect = true;
				options.owner = g_uiSystem->GetMainPlatformWindow();
				zen::TArray<String> paths;
				model.status.Set(g_uiSystem->GetPlatformApplication()->ShowOpenFileDialog(options, paths)
					? FormatText("%d 件を選択: ", static_cast<int>(paths.Num())) + paths[0].ToView() : String{ u8"キャンセルされました" });
			})
			.Handle(kCmdDelete,
				[&model]
				{
					if (UiListView* const list{ zen::Cast<UiListView>(UiWidget::Resolve(model.list)) })
					{
						model.status.Set(FormatText("削除: %d 件(デモ=選択解除)", static_cast<int>(list->GetSelection().GetSelectedCount())));
						list->GetSelection().Clear();
					}
				},
				[&model]
				{
					const UiListView* const list{ zen::Cast<UiListView>(UiWidget::Resolve(model.list)) };
					return list != nullptr && list->IsFocused() && list->GetSelection().GetSelectedCount() > 0;
				})
			.HandleToggle(kCmdShowFps, [&model] { model.showFps.Set(!model.showFps.Peek()); }, [&model] { return model.showFps.Peek(); }) };

		return std::move(commands).Children(
			// 暗幕
			Image().Anchors(UiAnchorPreset::Fill).Gradient(zen::LinearColor::FromSrgb(0.0f, 0.0f, 0.0f, 0.35f), zen::LinearColor::FromSrgb(0.0f, 0.0f, 0.05f, 0.6f)),
			// ウィンドウ本体(paint cache 境界=静止中はドローリスト再生のみ)。DockPanel: 上=メニュー、下=フッター、残り=Splitter。
			CacheLayer().Anchors(UiAnchorPreset::Center).PreferredSize(Vector2f{ 760.0f, 540.0f }).Children(
				Image().Anchors(UiAnchorPreset::Fill).Gradient(zen::LinearColor::FromSrgb(0.16f, 0.17f, 0.20f, 1.0f), zen::LinearColor::FromSrgb(0.12f, 0.13f, 0.16f, 1.0f)).CornerRadius(8.0f),
				DockPanel().Anchors(UiAnchorPreset::Fill).Children(
					std::move(menuBar).Dock(UiDock::Top),
					HStack().Dock(UiDock::Bottom).Spacing(8.0f).Margin(UiMargin{ 20.0f, 8.0f, 20.0f, 16.0f }).Children(
						Text().Style(label).Grow(1.0f).Margin(UiMargin{ 0.0f, 8.0f, 0.0f, 0.0f })
							.BindText([&model] { return model.status.Get(); }),
						Button().PreferredSize(Vector2f{ 100.0f, 32.0f }).CornerRadius(6.0f).ToolTip(u8"変更を保存して閉じる(Ctrl+S)")
							.Command(kCmdSave)
							.Children(Text().Style(label).Content(u8"OK")),
						Button().PreferredSize(Vector2f{ 100.0f, 32.0f }).CornerRadius(6.0f)
							.OnClick([] { RemoveScreen(g_settingsScreen); })
							.Children(Text().Style(label).Content(u8"キャンセル"))),
					Splitter().Orientation(UiStackDirection::Horizontal).FirstLength(model.sidebarWidth.Peek()).MinLengths(100.0f, 300.0f)
						.Margin(UiMargin{ 8.0f, 4.0f, 8.0f, 0.0f })
						.OnResized([&model](const float width) { model.sidebarWidth.Set(width); })
						.Children(std::move(categories), std::move(tabControl).Margin(UiMargin{ 8.0f, 0.0f, 0.0f, 0.0f }))))
		).Build();
	}

	zen::ConsoleCommand g_cmdUiSettings{ u8"ui.settings", u8"設定ウィンドウのデモ(TextBox/Menu/Popup/ToolTip の実測用)を表示/消去",
		[](zen::Span<const zen::StringView>)
		{
			if (g_uiSystem == nullptr)
			{
				return;
			}
			if (g_settingsScreen != nullptr)
			{
				// 破棄順序: 画面(lifetime→binding→widget)→ Model。
				RemoveScreen(g_settingsScreen);
				g_settingsModel.reset();
			}
			else
			{
				g_settingsModel = std::make_unique<UiSettingsModel>();
				RegisterSettingsCommands(g_uiSystem->GetCommands());
				g_settingsScreen = PushWrappedScreen(zen::StringView{ zen::ui::UiScreenStack::kMenuLayerName },
					BuildSettingsContent(*g_settingsModel));
			}
		} };

	zen::ConsoleCommand g_cmdUiSettingsMenu{ u8"ui.settings.menu", u8"設定デモのメニューバー n 番目を開く(既定 0。検証用)",
		[](const zen::Span<const zen::StringView> args)
		{
			if (g_settingsModel == nullptr)
			{
				return;
			}
			if (zen::ui::UiMenuBar* const bar{ zen::Cast<zen::ui::UiMenuBar>(zen::ui::UiWidget::Resolve(g_settingsModel->menuBar)) })
			{
				const std::size_t index{ args.size() > 0 && !args[0].IsEmpty() ? static_cast<std::size_t>(args[0][0] - u8'0') : 0 };
				bar->OpenAt(index);
			}
		} };

	zen::ConsoleCommand g_cmdUiSettingsTab{ u8"ui.settings.tab", u8"設定デモのタブ n を選ぶ(検証用)",
		[](const zen::Span<const zen::StringView> args)
		{
			if (g_settingsModel == nullptr)
			{
				return;
			}
			const std::size_t index{ args.size() > 0 && !args[0].IsEmpty() ? static_cast<std::size_t>(args[0][0] - u8'0') : 0 };
			zen::ui::UiTabControl* const control{ zen::Cast<zen::ui::UiTabControl>(zen::ui::UiWidget::Resolve(g_settingsModel->tabs)) };
			g_settingsModel->status.Set(FormatText(control != nullptr ? "cmd: タブ %d" : "cmd: TabControl 解決失敗 (%d)", static_cast<int>(index)));
			if (control != nullptr)
			{
				control->SelectTab(index);
			}
		} };

	// UIスケールの強制(0=モニタDPI自動)。DPI環境が手元に無いときの検証と、
	// ユーザー設定としてのUI拡大(アクセシビリティ)を兼ねる。
	zen::CVarFloat g_cvarUiScaleOverride{ u8"ui.scaleOverride", 0.0f,
		u8"UIコンテンツスケールの強制(0=モニタDPI自動)。例: 1.5" };

	// テキストバックエンド: 1=FreeType+HarfBuzz(既定。自前アトラス・単語/CJK 折返し・キャレット API)、
	// 0=ImGui 動的アトラス相乗り(旧経路。比較/退避用)。起動時に読む(実行中の切替は不可)。
	zen::CVarInt g_cvarUiTextBackend{ u8"ui.textBackend", 1,
		u8"ゲームUIのテキストバックエンド(0=ImGui atlas, 1=FreeType+HarfBuzz)。起動時のみ" };

	// Inspector Lite(ui.inspector)。
	bool g_uiInspectorOpen{ false };
	zen::ConsoleCommand g_cmdUiInspector{ u8"ui.inspector", u8"ゲームUIの Inspector(ツリー/矩形/dirty/フォーカス/ポップアップ)の表示/非表示",
		[](zen::Span<const zen::StringView>) { g_uiInspectorOpen = !g_uiInspectorOpen; } };

	// paint 統計(記録/再生した CacheLayer 数・シェーピングキャッシュ・アトラス)を 1 秒ごとに出力する。
	zen::CVarBool g_cvarUiStats{ u8"ui.stats", false,
		u8"ゲームUIの paint/テキスト統計を毎秒ログする" };

	/** FreeType provider を組み立てる(既定書体=Noto Sans CJK JP)。書体が無ければ nullptr(ImGui 経路へ退避)。 */
	[[nodiscard]] std::unique_ptr<zen::ui::FreeTypeFontProvider> CreateFreeTypeProvider()
	{
		using namespace zen;
		auto provider{ std::make_unique<ui::FreeTypeFontProvider>(UiFontAtlasUploader::kFirstTextureId) };
		Path fontPath{ PathOps::Combine(Paths::AssetDirectory(), u8"Fonts/NotoSansCJKjp-Regular.otf") };
		if (!provider->RegisterFont(u8"Noto Sans CJK JP", 400, false, fontPath.ToView()))
		{
			fontPath = PathOps::Combine(Paths::ExecutableDirectory(), u8"../../Assets/Fonts/NotoSansCJKjp-Regular.otf");
			if (!provider->RegisterFont(u8"Noto Sans CJK JP", 400, false, fontPath.ToView()))
			{
				std::printf("[UiSystem] FreeType: font not found (%s). Falling back to ImGui atlas.\n",
					reinterpret_cast<const char*>(fontPath.c_str()));
				return nullptr;
			}
		}
		return provider;
	}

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
			// 保存するのは表示中の画面の中身(設定 → デモ → ui.load の順)。
			const zen::ui::UiWidget* const content{ g_settingsScreen != nullptr ? WrappedContent(*g_settingsScreen)
				: g_demoScreen != nullptr ? WrappedContent(*g_demoScreen)
				: g_uiSystem->GetLayoutHost().GetContentRoot() };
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
				if (g_demoScreen != nullptr)
				{
					RemoveScreen(g_demoScreen);
					g_demoModel.reset();
				}
				else
				{
					g_demoModel = std::make_unique<UiDemoModel>();
					g_demoScreen = PushWrappedScreen(zen::StringView{ zen::ui::UiScreenStack::kGameLayerName },
						BuildDemoContent(*g_demoModel));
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
		: _commands{ std::make_unique<ui::UiCommandRegistry>() }
		, _inputBackend{ std::make_unique<UiInputBackend>(*this) }
		, _gamepadNav{ std::make_unique<GamepadNav>() }
	{
		// signal(UiState::Set 等)はゲームスレッド専用。デバッグ検証の基準スレッドをここで固定する。
		ui::UiSignalThread::SetOwningThreadToCurrent();

		// テキストバックエンド(ui.textBackend)。FreeType は自前アトラス(IUiFontAtlasSource)を持ち、
		// UiRenderer が構築時に GPU へ反映する。書体が見つからなければ ImGui 経路へ退避する。
		if (g_cvarUiTextBackend.Get() != 0)
		{
			if (auto freeType{ CreateFreeTypeProvider() })
			{
				_fontAtlasSource = freeType.get();
				_freeTypeProvider = freeType.get();
				_fontProvider = std::move(freeType);
			}
		}
		if (_fontProvider == nullptr)
		{
			_fontProvider = std::make_unique<ImGuiFontProvider>();
		}
		_root.SetFontProvider(_fontProvider.get());
		_root.SetCommandRegistry(_commands.get());
		// ゲームUIレイヤーの中身 = 画面スタック(以後 kGameLayer を直接差し替える経路は無い)。
		ui::UiScreenStack& screens{ _root.InstallScreenStack(std::make_unique<ui::UiScreenStack>()) };
		// dev のマークアップ(ui.load / ホットリロード)は Game レイヤーへ積む。
		_layoutHost = std::make_unique<UiLayoutHost>(screens, StringView{ ui::UiScreenStack::kGameLayerName });
		g_uiSystem = this;

		// 入力リスナー登録(登録順=配信順: ImGui → ゲームUI → viewport client の並びになるよう、
		// EngineLoop は UiSystem を viewport client リスナーより先に生成する)。
		if (UiApplication* const application{ UiApplication::GetInstance() })
		{
			application->AddInputListener(_inputBackend.get());
			_clipboard = std::make_unique<UiClipboardBridge>(application->GetPlatformApplication());
			_root.SetClipboard(_clipboard.get());
			if (UiRenderer* const renderer{ application->GetRenderer() })
			{
				renderer->SetImGuiOverlayDraw(&UiSystem::DrawInspectorOverlay);
			}
		}

		if (g_demoRequestedBeforeInit)
		{
			g_demoRequestedBeforeInit = false;
			g_demoModel = std::make_unique<UiDemoModel>();
			g_demoScreen = PushWrappedScreen(StringView{ ui::UiScreenStack::kGameLayerName }, BuildDemoContent(*g_demoModel));
			if (g_demoPauseRequestedBeforeInit)
			{
				g_demoPauseRequestedBeforeInit = false;
				g_demoModel->paused.Set(true);
			}
		}
	}

	ui::UiScreenStack& UiSystem::GetScreens() noexcept
	{
		return *_root.GetScreens();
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
		for (const std::unique_ptr<UiWindowSurface>& surface : _surfaces)
		{
			if (surface->open)
			{
				surface->root->GetInputDispatcher().Dispatch(deltaSeconds);
			}
		}
	}

	//--- 追加ウィンドウ

	PlatformBaseWindow* UiWindowSurface::GetPlatformWindow() const noexcept
	{
		return window != nullptr ? window->GetPlatformWindow() : nullptr;
	}

	PlatformBaseApplication* UiSystem::GetPlatformApplication() const noexcept
	{
		UiApplication* const application{ UiApplication::GetInstance() };
		return application != nullptr ? application->GetPlatformApplication() : nullptr;
	}

	PlatformBaseWindow* UiSystem::GetMainPlatformWindow() const noexcept
	{
		UiApplication* const application{ UiApplication::GetInstance() };
		return application != nullptr ? application->GetMainPlatformWindow() : nullptr;
	}

	bool UiSystem::IsMainWindow(const PlatformBaseWindow& window) const noexcept
	{
		return GetMainPlatformWindow() == &window;
	}

	UiWindowSurface* UiSystem::FindSurface(const PlatformBaseWindow& window) noexcept
	{
		for (const std::unique_ptr<UiWindowSurface>& surface : _surfaces)
		{
			if (surface->GetPlatformWindow() == &window)
			{
				return surface.get();
			}
		}
		return nullptr;
	}

	ui::UiRoot* UiSystem::FindRoot(const PlatformBaseWindow& window) noexcept
	{
		if (IsMainWindow(window))
		{
			return &_root;
		}
		UiWindowSurface* const surface{ FindSurface(window) };
		return surface != nullptr && surface->open ? surface->root.get() : nullptr;
	}

	float UiSystem::GetContentScaleFor(const PlatformBaseWindow& window) const noexcept
	{
		for (const std::unique_ptr<UiWindowSurface>& surface : _surfaces)
		{
			if (surface->GetPlatformWindow() == &window)
			{
				return surface->contentScale;
			}
		}
		return _contentScale;
	}

	std::size_t UiSystem::GetOpenWindowCount() const noexcept
	{
		std::size_t count{ 0 };
		for (const std::unique_ptr<UiWindowSurface>& surface : _surfaces)
		{
			count += surface->open ? 1 : 0;
		}
		return count;
	}

	UiWindowSurface* UiSystem::OpenWindow(const StringView title, const uint32_t width, const uint32_t height,
		std::unique_ptr<ui::UiWidget> content, ui::UiMountScope* const owner)
	{
		UiApplication* const application{ UiApplication::GetInstance() };
		if (application == nullptr)
		{
			return nullptr;
		}
		// 閉じた窓(hidden)を再利用=窓/swapchain の生成を抑える(プレビュー窓と同じ流儀)。
		UiWindowSurface* surface{ nullptr };
		for (const std::unique_ptr<UiWindowSurface>& candidate : _surfaces)
		{
			if (!candidate->open && candidate->ownsWindow)
			{
				surface = candidate.get();
				break;
			}
		}
		if (surface == nullptr)
		{
			_surfaces.push_back(std::make_unique<UiWindowSurface>());
			surface = _surfaces.back().get();
			surface->root = std::make_unique<ui::UiRoot>();
			surface->root->SetFontProvider(_fontProvider.get());
			surface->root->SetClipboard(_clipboard.get());
			surface->root->SetCommandRegistry(_commands.get());
			surface->window = std::make_shared<UiWindow>();
			surface->window->SetSwapChainWaitable(false);	// ペーシングゲートはメイン窓の 1 本
			WindowCreateInfo createInfo{};
			createInfo.width = static_cast<int32_t>(width);
			createInfo.height = static_cast<int32_t>(height);
			const String titleStorage{ title };
			createInfo.title = titleStorage.c_str();
			application->AddWindow(surface->window, createInfo);
		}
		else
		{
			if (PlatformBaseWindow* const platformWindow{ surface->GetPlatformWindow() })
			{
				platformWindow->SetTitle(title);
			}
			surface->window->Show();
		}
		surface->open = true;
		surface->root->BeginFrame();
		surface->root->SetLayer(ui::UiRoot::kGameLayer, std::move(content));
		if (owner != nullptr)
		{
			// 所有者(開いた側のレイヤー等)が破棄されたら窓も閉じる。窓が先に閉じていれば no-op。
			UiWindowSurface* const owned{ surface };
			const std::size_t generation{ ++surface->generation };
			owner->Lifetime().Defer(TDelegate<void()>::CreateLambda([owned, generation]
			{
				if (g_uiSystem != nullptr && owned->open && owned->generation == generation)
				{
					g_uiSystem->CloseWindow(*owned);
				}
			}));
		}
		return surface;
	}

	UiWindowSurface* UiSystem::AttachSurface(std::shared_ptr<UiWindow> window)
	{
		if (window == nullptr)
		{
			return nullptr;
		}
		auto surface{ std::make_unique<UiWindowSurface>() };
		surface->root = std::make_unique<ui::UiRoot>();
		surface->root->SetFontProvider(_fontProvider.get());
		surface->root->SetClipboard(_clipboard.get());
		surface->root->SetCommandRegistry(_commands.get());
		surface->window = std::move(window);
		surface->ownsWindow = false;
		surface->open = true;
		_surfaces.push_back(std::move(surface));
		return _surfaces.back().get();
	}

	void UiSystem::DetachSurface(UiWindowSurface& surface)
	{
		ZEN_ASSERT(!surface.ownsWindow);
		surface.root->CloseAllPopups();
		// レイヤーは外さない: 面は下で UiRoot ごと破棄される(UiRoot の破棄がレイヤーを正しい順序で畳む)。
		// 付けた側が kGameLayer に画面スタックを据えていれば、SetLayer はそもそも誤用になる。
		if (UiApplication* const application{ UiApplication::GetInstance() })
		{
			if (UiRenderer* const renderer{ application->GetRenderer() })
			{
				renderer->SetWindowGameUiSource(*surface.window, nullptr, 1.0f);
			}
		}
		for (auto it{ _surfaces.begin() }; it != _surfaces.end(); ++it)
		{
			if (it->get() == &surface)
			{
				_surfaces.erase(it);
				return;
			}
		}
	}

	UiSystem* UiSystem::GetInstance() noexcept
	{
		return g_uiSystem;
	}

	void UiSystem::CloseWindow(UiWindowSurface& surface)
	{
		if (!surface.open)
		{
			return;
		}
		surface.open = false;
		surface.root->CloseAllPopups();
		surface.root->BeginFrame();
		surface.root->SetLayer(ui::UiRoot::kGameLayer, nullptr);
		if (UiApplication* const application{ UiApplication::GetInstance() })
		{
			if (UiRenderer* const renderer{ application->GetRenderer() })
			{
				renderer->SetWindowGameUiSource(*surface.window, nullptr, 1.0f);
			}
		}
		surface.window->Hide();
	}

	void UiSystem::DrawInspectorOverlay()
	{
		if (g_uiSystem == nullptr || !g_uiInspectorOpen)
		{
			return;
		}
		if (g_uiSystem->_inspector == nullptr)
		{
			g_uiSystem->_inspector = std::make_unique<UiWidgetInspector>();
		}
		g_uiSystem->_inspector->Draw(*g_uiSystem, &g_uiInspectorOpen);
	}

	CursorShape UiSystem::GetDesiredCursor() const noexcept
	{
		return _inputBackend != nullptr ? _inputBackend->GetDesiredCursor() : CursorShape::Arrow;
	}

	CursorShape UiSystem::GetCursorForRenderer() noexcept
	{
		return g_uiSystem != nullptr ? g_uiSystem->GetDesiredCursor() : CursorShape::Arrow;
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

		// IME の候補窓位置: テキスト編集中のウィジェットのキャレット矩形(論理px)を物理pxへ。
		{
			ui::UiInputDispatcher& dispatcher{ _root.GetInputDispatcher() };
			if (dispatcher.WantsTextInput())
			{
				if (const ui::UiWidget* const focused{ dispatcher.GetFocusManager().GetFocused() })
				{
					const ui::UiRect caret{ focused->GetImeCaretRect() };
					if (UiApplication* const application{ UiApplication::GetInstance() })
					{
						if (PlatformBaseWindow* const window{ application->GetMainPlatformWindow() })
						{
							window->SetImeCompositionPosition(caret.Left() * scale, caret.Top() * scale, caret.Height() * scale);
						}
					}
				}
			}
		}

		// 追加ウィンドウ: それぞれ自分の窓サイズ/DPI でレイアウト・paint し、レンダラへ DrawList を渡す。
		for (const std::unique_ptr<UiWindowSurface>& surface : _surfaces)
		{
			if (!surface->open)
			{
				continue;
			}
			PlatformBaseWindow* const platformWindow{ surface->GetPlatformWindow() };
			if (platformWindow == nullptr)
			{
				continue;
			}
			uint32_t width{ 0 };
			uint32_t height{ 0 };
			platformWindow->GetClientSize(width, height);
			float surfaceScale{ overrideScale > 0.01f ? overrideScale : platformWindow->GetDpiScale() };
			if (surfaceScale <= 0.1f)
			{
				surfaceScale = 1.0f;
			}
			Vector2f viewportSize{ static_cast<float>(width) / surfaceScale, static_cast<float>(height) / surfaceScale };
			surface->designOrigin = Vector2f{};
			surface->clientSize = Vector2f{ static_cast<float>(width), static_cast<float>(height) };
			if (surface->designSize.GetX() > 0.0f && surface->designSize.GetY() > 0.0f && width > 0 && height > 0)
			{
				// 決めた解像度でレイアウトし、窓に収まる倍率で中央へ寄せる(窓の大きさでレイアウトが変わらない)。
				const float fitX{ static_cast<float>(width) / surface->designSize.GetX() };
				const float fitY{ static_cast<float>(height) / surface->designSize.GetY() };
				surfaceScale = (fitX < fitY ? fitX : fitY) * (surface->designZoom > 0.0f ? surface->designZoom : 1.0f);
				viewportSize = surface->designSize;
				surface->designOrigin = Vector2f{
					(static_cast<float>(width) - surface->designSize.GetX() * surfaceScale) * 0.5f + surface->designPan.GetX(),
					(static_cast<float>(height) - surface->designSize.GetY() * surfaceScale) * 0.5f + surface->designPan.GetY() };
			}
			surface->contentScale = surfaceScale;
			ui::UiRoot& root{ *surface->root };
			root.BeginFrame();
			root.SetViewportSize(viewportSize);
			root.GetScheduler().Flush();
			root.TickAnimations(deltaSeconds);
			root.UpdateLayout();
			root.PaintIfNeeded(surface->drawList);
			ui::UiInputDispatcher& surfaceDispatcher{ root.GetInputDispatcher() };
			if (surfaceDispatcher.WantsTextInput())
			{
				if (const ui::UiWidget* const focused{ surfaceDispatcher.GetFocusManager().GetFocused() })
				{
					const ui::UiRect caret{ focused->GetImeCaretRect() };
					platformWindow->SetImeCompositionPosition(caret.Left() * surfaceScale, caret.Top() * surfaceScale, caret.Height() * surfaceScale);
				}
			}
			if (UiApplication* const application{ UiApplication::GetInstance() })
			{
				if (UiRenderer* const renderer{ application->GetRenderer() })
				{
					renderer->SetWindowGameUiSource(*surface->window, &surface->drawList, surfaceScale, surface->designOrigin);
				}
			}
		}

		if (g_cvarUiStats.Get())
		{
			_statsLogTimer += deltaSeconds;
			if (_statsLogTimer >= 1.0f)
			{
				_statsLogTimer = 0.0f;
				const ui::UiPaintStats& paint{ _root.GetLastPaintStats() };
				std::printf("[ui.stats] paint: cacheLayers recorded=%u replayed=%u, drawList verts=%zu cmds=%zu",
					paint.recordedCacheLayers, paint.replayedCacheLayers,
					_drawList.Vertices().size(), _drawList.Commands().size());
				if (_freeTypeProvider != nullptr)
				{
					const ui::FreeTypeFontProvider::Stats text{ _freeTypeProvider->GetStats() };
					std::printf(" | text: shapeCache hit=%u miss=%u glyphs=%u pages=%u faces=%u",
						text.shapeCacheHits, text.shapeCacheMisses, text.glyphsRasterized, text.atlasPages, text.facesLoaded);
				}
				std::printf("\n");
			}
		}
	}
}
