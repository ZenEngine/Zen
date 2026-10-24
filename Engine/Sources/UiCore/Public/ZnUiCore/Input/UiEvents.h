#pragma once

#include <ZnAppCore/PlatformBase/InputTypes.h>
#include <ZnCore/Containers/Span.h>
#include <ZnCore/Strings/String.h>
#include <ZnCore/Math/Vector2.h>

#include <cstddef>
#include <cstdint>

namespace zen::ui
{
	enum class UiPointerEventType : uint8_t
	{
		Move,
		Down,
		Up,
		Wheel,
	};

	/** ポインタイベント(座標は UiRoot ローカル・論理px)。 */
	struct UiPointerEvent final
	{
		UiPointerEventType type{ UiPointerEventType::Move };
		Vector2f position{};
		MouseButton button{ MouseButton::Left };
		Vector2f wheelDelta{};	// 1ノッチ=1.0(Wheel のみ)
		KeyModifier modifiers{ KeyModifier::None };	// Down/Up 時点の修飾キー(Shift/Ctrl 選択などに使う)

		[[nodiscard]] bool Has(const KeyModifier modifier) const noexcept
		{
			return (static_cast<uint8_t>(modifiers) & static_cast<uint8_t>(modifier)) != 0;
		}
		[[nodiscard]] bool Ctrl() const noexcept { return Has(KeyModifier::Ctrl); }
		[[nodiscard]] bool Shift() const noexcept { return Has(KeyModifier::Shift); }
	};

	/** フォーカスナビゲーション(キーボード/ゲームパッドから中立化した操作)。 */
	enum class UiNavAction : uint8_t
	{
		Up,
		Down,
		Left,
		Right,
		Accept,
		Back,
		Next,	// Tab
		Prev,	// Shift+Tab
	};

	/**
	* キーイベント(フォーカス中のウィジェットへ配送。ナビへの変換は未消費のときだけ)。
	* modifiers はイベント時点の修飾キー状態(HAL が OS の同期状態から採取)。
	*/
	struct UiKeyEvent final
	{
		Key key{ Key::Unknown };
		KeyModifier modifiers{ KeyModifier::None };
		bool pressed{ true };
		bool repeat{ false };

		[[nodiscard]] bool Has(const KeyModifier modifier) const noexcept
		{
			return (static_cast<uint8_t>(modifiers) & static_cast<uint8_t>(modifier)) != 0;
		}
		[[nodiscard]] bool Ctrl() const noexcept { return Has(KeyModifier::Ctrl); }
		[[nodiscard]] bool Shift() const noexcept { return Has(KeyModifier::Shift); }
		[[nodiscard]] bool Alt() const noexcept { return Has(KeyModifier::Alt); }
	};

	/** OS ファイル D&D(UiRoot ローカル・論理px)。paths はイベント中のみ有効。 */
	enum class UiFileDragKind : uint8_t
	{
		Enter,
		Over,
		Leave,
		Drop,
	};

	struct UiFileDragEvent final
	{
		UiFileDragKind kind{ UiFileDragKind::Enter };
		Vector2f position{};
		Span<const StringView> paths{};
	};

	/** 軽量モーダル(ポップアップ)が閉じる契機。 */
	enum class UiDismissReason : uint8_t
	{
		OutsideClick,	// モーダル外側のクリック
		Escape,			// Escape キー
	};

	/** 文字入力(UTF-32 コードポイント。制御文字は含まない=HAL/バックエンドが落とす)。 */
	struct UiTextInputEvent final
	{
		uint32_t codePoint{ 0 };
	};

	/**
	* IME 未確定文字列の更新/確定。isResult=true は確定(text を挿入)、false は未確定文字列の
	* 差し替え(text 空=未確定の終了)。caret は未確定文字列内のバイト位置。
	*/
	struct UiImeCompositionEvent final
	{
		String text;
		std::size_t caret{ 0 };
		bool isResult{ false };
	};
}
