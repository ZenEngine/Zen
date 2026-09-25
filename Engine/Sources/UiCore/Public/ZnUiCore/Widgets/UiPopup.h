#pragma once

#include <ZnCore/Delegate/Delegate.h>
#include <ZnUiCore/Signals/UiLifetimeScope.h>
#include <ZnUiCore/Style/UiStyles.h>
#include <ZnUiCore/Widgets/UiOverlay.h>

#include <memory>

namespace zen::ui
{
	/** ポップアップの識別子(0 = 無効)。閉じた後の id は二度と再利用しない。 */
	using UiPopupId = uint32_t;
	inline constexpr UiPopupId kUiPopupNone{ 0 };

	/** アンカー矩形に対するポップアップの置き方(はみ出すときは反対側へ反転し、最後にビューポートへ収める)。 */
	enum class UiPopupPlacement : uint8_t
	{
		Below,		// アンカーの下・左揃え(メニュー / コンボ)
		Above,
		Right,		// アンカーの右・上揃え(サブメニュー)
		Left,
		AtPoint,	// アンカーの左上をそのまま原点にする(コンテキストメニュー / ツールチップ)
		Center,		// ビューポート中央(ダイアログ。アンカーは無視)
	};

	/** ポップアップのグループ(まとめて閉じる単位。メニュー連鎖 = 1 グループ)。 */
	inline constexpr uint32_t kUiPopupGroupNone{ 0 };
	inline constexpr uint32_t kUiPopupGroupMenu{ 1 };
	inline constexpr uint32_t kUiPopupGroupToolTip{ 2 };

	struct UiPopupOptions final
	{
		UiRect anchor{};
		/** アンカーをウィジェットで与える(有効なら毎 Arrange でその矩形を使う=再レイアウトに追従)。 */
		UiWidgetHandle anchorWidget{};
		UiPopupPlacement placement{ UiPopupPlacement::Below };
		Vector2f offset{};				// 配置後に加算(アンカーとの隙間など)
		uint32_t group{ kUiPopupGroupNone };
		bool modal{ true };				// 表示中は他へヒット/ナビが届かない(dispatcher のモーダルスタックへ積む)
		bool joinTopModal{ false };		// modal 時: 新しいモーダルを積まず、最上位モーダルのルートとして加わる(サブメニュー)
		bool lightDismiss{ true };		// 外側クリック / Escape で OnLightDismiss を受ける(modal のみ有効)
		bool hitTestable{ true };		// false = ツールチップ(ポインタに反応せず、下のウィジェットへ透過)
		/** モーダル中でもヒットを許す部分木(メニューバー等。UiInputDispatcher::PushModal 参照)。 */
		UiWidgetHandle hitPassThrough{};
		/** 背後を暗くする色(alpha 0 = 無し。ダイアログ用。ホストがポップアップの手前・下に全面塗りする)。 */
		LinearColor backdrop{ LinearColor::FromSrgb(0.0f, 0.0f, 0.0f, 0.0f) };
	};

	inline constexpr uint32_t kUiPopupGroupDialog{ 3 };

	/**
	* ポップアップの置き場(UiRoot が kPopupLayer に 1 つ持つ)。
	*
	* - 各ポップアップは独立した子(自前のマウント境界スコープ)で、開閉のたびにマウント/アンマウントする。
	* - 配置は UiPopupOptions(アンカー+placement)からこのウィジェットが決める。子は望むサイズで置かれる。
	* - Close は遅延: 配送中に閉じても安全なように、即座に Collapsed(非表示・非ヒット)へ落とし、
	*   実際の unmount/破棄は次の UiRoot::UpdateLayout で行う。
	*/
	ZNCLASS()
	class ZNUICORE_API UiPopupHost final : public UiWidget
	{
		ZEN_REFLECT_BODY()
	public:
		UiPopupHost();
		~UiPopupHost() override;

		UiPopupId Open(std::unique_ptr<UiWidget> content, const UiPopupOptions& options);
		void Close(UiPopupId id);
		void CloseGroup(uint32_t group);
		void CloseAll();
		[[nodiscard]] bool IsOpen(UiPopupId id) const noexcept;
		[[nodiscard]] UiWidget* GetContent(UiPopupId id) const noexcept;
		/** widget を含むポップアップの id(ポップアップ内のウィジェットでなければ kUiPopupNone)。 */
		[[nodiscard]] UiPopupId FindPopupOf(const UiWidget& widget) const noexcept;
		[[nodiscard]] std::size_t GetOpenCount() const noexcept;

		/** 閉じ済みエントリの unmount/破棄(UiRoot::UpdateLayout の先頭で呼ぶ)。 */
		void FlushClosed();

		[[nodiscard]] UiChildList GetChildren() const noexcept override
		{
			return Span<const std::unique_ptr<UiWidget>>{ _children.GetData(), _children.Num() };
		}

	protected:
		[[nodiscard]] Vector2f MeasureContent(const UiConstraints& constraints) override;
		void ArrangeContent(const UiRect& finalRect) override;
		void PaintBody(UiPaintContext& context) override;
		void MountChildren(UiRoot& root, UiMountScope& scope) override;
		void UnmountChildren() override;

	private:
		struct Entry final
		{
			UiPopupId id{ kUiPopupNone };
			UiPopupOptions options{};
			UiMountScope scope{};
			bool closing{ false };
		};

		[[nodiscard]] static UiRect Place(const UiPopupOptions& options, Vector2f size, const UiRect& viewport) noexcept;

		// _children[i] と _entries[i] は同じポップアップ(GetChildren が連続配列を要求するため分離)。
		TArray<std::unique_ptr<UiWidget>> _children;
		TArray<std::unique_ptr<Entry>> _entries;
		UiPopupId _nextId{ 1 };
	};

	struct UiPopupStyle final
	{
		LinearColor background{ LinearColor::FromSrgb(0.13f, 0.14f, 0.17f, 0.98f) };
		LinearColor border{ LinearColor::FromSrgb(1.0f, 1.0f, 1.0f, 0.12f) };
		float cornerRadius{ 6.0f };
		float borderThickness{ 1.0f };
		UiMargin padding{ 4.0f, 4.0f, 4.0f, 4.0f };
		UiShadowStyle shadow{};

		UiPopupStyle()
		{
			shadow.size = 14.0f;
			shadow.offset = Vector2f{ 0.0f, 4.0f };
			shadow.color = LinearColor::FromSrgb(0.0f, 0.0f, 0.0f, 0.5f);
		}
	};

	/**
	* ポップアップの枠(背景・枠線・影・パディング)。中身は Overlay として重ねる。
	* 軽量モーダルの dismiss を受けたら自分のポップアップを閉じる(群で閉じるかは SetDismissClosesGroup)。
	*/
	ZNCLASS()
	class ZNUICORE_API UiPopup : public UiOverlay
	{
		ZEN_REFLECT_BODY()
	public:
		UiPopup();

		void SetStyle(const UiPopupStyle& style);
		[[nodiscard]] const UiPopupStyle& GetStyle() const noexcept { return _style; }

		/** 外側クリックで自分だけでなく同じグループ全体を閉じる(メニュー連鎖)。Escape は常に自分だけ。 */
		void SetDismissClosesGroup(const bool closesGroup) noexcept { _dismissClosesGroup = closesGroup; }

		void OnLightDismiss(UiDismissReason reason) override;

	protected:
		[[nodiscard]] Vector2f MeasureContent(const UiConstraints& constraints) override;
		void ArrangeContent(const UiRect& finalRect) override;
		void PaintContent(UiPaintContext& context) override;

	private:
		UiPopupStyle _style{};
		bool _dismissClosesGroup{ false };
	};

	/**
	* ダイアログ(UiPopup 枠 + タイトル + 本文 + ボタン列)を開く補助。モーダル・Escape で閉じる(=キャンセル扱い)。
	* callback(index) はボタンの添字(Escape / 外側は kUiDialogCancelled)。
	*/
	inline constexpr std::size_t kUiDialogCancelled{ static_cast<std::size_t>(-1) };

	struct UiDialogDesc final
	{
		StringView title{};
		StringView message{};
		Span<const StringView> buttons{};	// 例: { u8"OK", u8"キャンセル" }。空なら OK のみ
		std::size_t defaultButton{ 0 };		// Enter で押されるボタン(初期フォーカス)
		float width{ 360.0f };
		bool backdrop{ true };
	};

	/**
	* owner を渡すと: ダイアログをその寿命スコープが所有し(スコープ破棄で閉じる)、callback はスコープの
	* トークンで守られる(所有者が先に死んだら呼ばれない)。ダイアログを開く側は原則 owner を渡すこと
	* (UiWidget::GetMountScope() / UiRoot::GetLayerScope())。
	*/
	ZNUICORE_API UiPopupId UiOpenDialog(UiRoot& root, const UiDialogDesc& desc, TDelegate<void(std::size_t)>&& callback,
		UiMountScope* owner = nullptr);

	/** 任意の中身をモーダルダイアログとして中央に開く(枠は UiPopup。閉じるのは呼び側=ClosePopup)。 */
	ZNUICORE_API UiPopupId UiOpenModal(UiRoot& root, std::unique_ptr<UiWidget> content, bool backdrop = true,
		UiMountScope* owner = nullptr);

	struct UiToolTipStyle final
	{
		LinearColor background{ LinearColor::FromSrgb(0.10f, 0.10f, 0.12f, 0.96f) };
		LinearColor border{ LinearColor::FromSrgb(1.0f, 1.0f, 1.0f, 0.15f) };
		LinearColor text{ LinearColor::FromSrgb(0.95f, 0.95f, 0.95f, 1.0f) };
		float fontSize{ 14.0f };
		float cornerRadius{ 4.0f };
		UiMargin padding{ 8.0f, 5.0f, 8.0f, 5.0f };
		float maxWidth{ 360.0f };
	};

	/** ツールチップ本体(テキスト 1 つ)。UiRoot のホバー監視が生成する。ヒット透過。 */
	ZNCLASS()
	class ZNUICORE_API UiToolTip final : public UiWidget
	{
		ZEN_REFLECT_BODY()
	public:
		UiToolTip();

		void SetText(StringView text);
		void SetStyle(const UiToolTipStyle& style);

	protected:
		[[nodiscard]] Vector2f MeasureContent(const UiConstraints& constraints) override;
		void PaintContent(UiPaintContext& context) override;

	private:
		ZNPROPERTY()
		String _text{};
		UiToolTipStyle _style{};
		UiShapedText _shaped;
		uint32_t _shapedFontVersion{ 0 };
		bool _shapeDirty{ true };
	};
}
