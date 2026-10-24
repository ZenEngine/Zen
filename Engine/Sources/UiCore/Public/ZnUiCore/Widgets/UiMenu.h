#pragma once

#include <ZnCore/Delegate/Delegate.h>
#include <ZnUiCore/Text/UiCachedText.h>
#include <ZnUiCore/Widgets/UiPopup.h>
#include <ZnUiCore/Widgets/UiStackPanel.h>

#include <memory>

namespace zen::ui
{
	class UiMenu;

	/** メニューは開くたびに作る(状態が動的なため保持しない)。サブメニュー/メニューバーはこの工場を持つ。 */
	using UiMenuFactory = TDelegate<std::unique_ptr<UiMenu>()>;

	struct UiMenuStyle final
	{
		LinearColor itemHighlight{ LinearColor::FromSrgb(0.30f, 0.34f, 0.42f, 1.0f) };
		LinearColor text{ LinearColor{ 1.0f, 1.0f, 1.0f, 1.0f } };
		LinearColor shortcut{ LinearColor::FromSrgb(1.0f, 1.0f, 1.0f, 0.5f) };
		LinearColor disabledText{ LinearColor::FromSrgb(1.0f, 1.0f, 1.0f, 0.35f) };
		LinearColor separator{ LinearColor::FromSrgb(1.0f, 1.0f, 1.0f, 0.12f) };
		LinearColor check{ LinearColor::FromSrgb(0.55f, 0.85f, 1.0f, 1.0f) };
		float fontSize{ 15.0f };
		float itemHeight{ 26.0f };
		float minWidth{ 160.0f };
		float leftGutter{ 28.0f };		// チェックマーク列
		float rightGutter{ 24.0f };	// サブメニュー矢印列
		float shortcutGap{ 32.0f };	// ラベルとショートカットの最小間隔
		float cornerRadius{ 4.0f };
	};

	/**
	* メニュー項目(ラベル・ショートカット表記・チェック・サブメニュー)。
	* ホバー/フォーカスでハイライト。クリック(領域内 Up)/ナビ Accept で Activate。
	*/
	ZNCLASS()
	class ZNUICORE_API UiMenuItem final : public UiWidget
	{
		ZEN_REFLECT_BODY()
	public:
		UiMenuItem();

		void SetLabel(StringView label);
		[[nodiscard]] StringView GetLabel() const noexcept { return _label.text.ToView(); }
		void SetShortcut(StringView shortcut);
		void SetCheckable(const bool checkable) noexcept { _checkable = checkable; }
		void SetChecked(bool checked);
		[[nodiscard]] bool IsChecked() const noexcept { return _checked; }
		void SetOnActivate(TDelegate<void()>&& callback) { _onActivate = std::move(callback); }
		void SetOnToggle(TDelegate<void(bool)>&& callback) { _onToggle = std::move(callback); }
		void SetSubMenu(UiMenuFactory&& factory) { _subMenu = std::move(factory); }
		/**
		* コマンドに束縛する: ラベル(未設定なら定義から)・ショートカット表記(割り当てから)・有効/チェックは
		* 開いた時点のフォーカス文脈で解決し、実行はルーター経由。メニューは開くたびに作るので静的に写してよい。
		*/
		void SetCommand(UiCommandId id);
		[[nodiscard]] UiCommandId GetCommand() const noexcept { return _command; }
		[[nodiscard]] bool HasSubMenu() const noexcept { return _subMenu.IsBound(); }
		[[nodiscard]] std::unique_ptr<UiMenu> CreateSubMenu() const;
		void SetStyle(const UiMenuStyle& style);

		/** 項目の実行(チェック切替 → コールバック → メニュー連鎖を閉じる)。サブメニュー項目は開くだけ。 */
		void Activate();

		/** ハイライト中か(フォーカス/押下/自分のサブメニューが開いている)。 */
		[[nodiscard]] bool IsHighlighted() const noexcept;

		void OnPointerEnter() override;
		void OnFocusChanged(bool focused) override;
		void OnNavAccept() override;

	protected:
		[[nodiscard]] Vector2f MeasureContent(const UiConstraints& constraints) override;
		void PaintContent(UiPaintContext& context) override;
		[[nodiscard]] bool OnPointerEvent(const UiPointerEvent& event) override;
		void OnMounted() override;

	private:
		[[nodiscard]] UiMenu* OwnerMenu() const noexcept;
		void ResolveCommandState();

		UiCachedText _label;
		UiCachedText _shortcut;
		UiMenuStyle _style{};
		TDelegate<void()> _onActivate{};
		TDelegate<void(bool)> _onToggle{};
		UiMenuFactory _subMenu{};
		UiCommandId _command{};

		ZNPROPERTY()
		bool _checkable{ false };

		ZNPROPERTY()
		bool _checked{ false };
		bool _pressed{ false };
		bool _focused{ false };
	};

	ZNCLASS()
	class ZNUICORE_API UiMenuSeparator final : public UiWidget
	{
		ZEN_REFLECT_BODY()
	public:
		void SetStyle(const UiMenuStyle& style);

	protected:
		[[nodiscard]] Vector2f MeasureContent(const UiConstraints& constraints) override;
		void PaintContent(UiPaintContext& context) override;

	private:
		LinearColor _color{ LinearColor::FromSrgb(1.0f, 1.0f, 1.0f, 0.12f) };
	};

	/**
	* メニュー(縦並びの項目列)。ポップアップ(UiPopup 枠)に入れて開く。
	*
	* - Open: 枠を作り、モーダル+lightDismiss のポップアップとして UiRoot に載せる(グループ=Menu)。
	*   外側クリックは連鎖全体を、Escape はそのメニューだけを閉じる。
	* - サブメニュー: 項目ホバー/→キーで右隣に開く(別ポップアップ=モーダルスタックが 1 段深くなる)。
	*   ←キーでサブメニューを閉じて親項目へ戻る。
	* - 項目の実行は連鎖全体を閉じる(UiRoot::ClosePopupGroup(kUiPopupGroupMenu))。
	*/
	ZNCLASS()
	class ZNUICORE_API UiMenu final : public UiStackPanel
	{
		ZEN_REFLECT_BODY()
	public:
		UiMenu();

		UiMenuItem& AddItem(std::unique_ptr<UiMenuItem> item);
		void AddSeparator();
		void SetStyle(const UiMenuStyle& style);
		[[nodiscard]] const UiMenuStyle& GetStyle() const noexcept { return _style; }

		/** メニューをポップアップとして開く。戻り値はポップアップ id。 */
		static UiPopupId Open(UiRoot& root, std::unique_ptr<UiMenu> menu, const UiRect& anchor, UiPopupPlacement placement);
		/** アンカーをウィジェットで(再レイアウト後もそのウィジェットの矩形に追従する)。 */
		static UiPopupId Open(UiRoot& root, std::unique_ptr<UiMenu> menu, const UiWidget& anchor, UiPopupPlacement placement,
			const UiWidget* hitPassThrough = nullptr, bool joinParentModal = false);
		/** 開いているメニュー連鎖を全て閉じる。 */
		static void CloseChain(UiRoot& root);

		/** item のサブメニューを開く(他のサブメニューは閉じる)。 */
		void OpenSubMenu(UiMenuItem& item);
		void CloseSubMenu();
		[[nodiscard]] bool IsSubMenuOpen() const noexcept;
		[[nodiscard]] const UiMenuItem* GetSubMenuItem() const noexcept { return IsSubMenuOpen() ? _subMenuItem : nullptr; }
		[[nodiscard]] bool IsSubMenu() const noexcept { return _parentMenu != nullptr; }

		[[nodiscard]] bool OnKeyEvent(const UiKeyEvent& event) override;

	protected:
		[[nodiscard]] Vector2f MeasureContent(const UiConstraints& constraints) override;
		void OnUnmounted() override;

	private:
		UiMenuStyle _style{};
		UiMenu* _parentMenu{ nullptr };
		UiPopupId _subMenuPopup{ kUiPopupNone };
		UiMenuItem* _subMenuItem{ nullptr };
	};

	/**
	* メニューバー(横並びのタイトル)。クリックでメニューを開き、開いている間は隣のタイトルへ
	* ホバーするだけで切り替わる。
	*/
	ZNCLASS()
	class ZNUICORE_API UiMenuBar final : public UiStackPanel
	{
		ZEN_REFLECT_BODY()
	public:
		UiMenuBar();

		void AddMenu(StringView title, UiMenuFactory&& factory);
		void SetStyle(const UiMenuStyle& style);
		[[nodiscard]] const UiMenuStyle& GetStyle() const noexcept { return _style; }

		/** index 番目のメニューを開く(開いているものは閉じる)。 */
		void OpenAt(std::size_t index);
		void CloseOpenMenu();
		[[nodiscard]] bool IsMenuOpen() const noexcept;
		[[nodiscard]] std::size_t GetOpenIndex() const noexcept { return IsMenuOpen() ? _openIndex : npos; }

		static constexpr std::size_t npos{ static_cast<std::size_t>(-1) };

	protected:
		void PaintContent(UiPaintContext& context) override;

	private:
		UiMenuStyle _style{};
		LinearColor _background{ LinearColor::FromSrgb(0.11f, 0.12f, 0.14f, 1.0f) };
		UiPopupId _openPopup{ kUiPopupNone };
		std::size_t _openIndex{ npos };
	};

	/** メニューバーのタイトル 1 つ。 */
	ZNCLASS()
	class ZNUICORE_API UiMenuBarItem final : public UiWidget
	{
		ZEN_REFLECT_BODY()
	public:
		UiMenuBarItem();

		void SetTitle(StringView title);
		void SetIndex(const std::size_t index) noexcept { _index = index; }
		void SetFactory(UiMenuFactory&& factory) { _factory = std::move(factory); }
		[[nodiscard]] std::unique_ptr<UiMenu> CreateMenu() const;
		void SetStyle(const UiMenuStyle& style);

		void OnPointerEnter() override;
		void OnPointerLeave() override;

	protected:
		[[nodiscard]] Vector2f MeasureContent(const UiConstraints& constraints) override;
		void PaintContent(UiPaintContext& context) override;
		[[nodiscard]] bool OnPointerEvent(const UiPointerEvent& event) override;

	private:
		[[nodiscard]] UiMenuBar* OwnerBar() const noexcept;

		UiCachedText _title;
		UiMenuStyle _style{};
		UiMenuFactory _factory{};
		std::size_t _index{ 0 };
		bool _hovered{ false };
	};
}
