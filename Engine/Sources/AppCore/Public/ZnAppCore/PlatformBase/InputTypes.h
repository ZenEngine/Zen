#pragma once
#include <ZnCore/Misc/EnumBitFlags.h>
#include <compare>
#include <cstdint>

namespace zen
{
	/** プラットフォーム非依存のマウスボタン。 */
	enum class MouseButton : uint8_t
	{
		Left,
		Right,
		Middle,
		Extra1,
		Extra2,
		Count
	};

	/** マウスカーソルの形状(ImGuiMouseCursorに対応)。 */
	enum class CursorShape : uint8_t
	{
		Arrow,
		TextInput,   ///< Iビーム(テキスト編集)
		ResizeAll,   ///< 四方向
		ResizeNS,    ///< 上下
		ResizeEW,    ///< 左右
		ResizeNESW,  ///< 右上-左下
		ResizeNWSE,  ///< 左上-右下
		Hand,
		NotAllowed,
		None         ///< 非表示
	};

	/**
	* プラットフォーム非依存のキー。
	* 各プラットフォームのHALがネイティブのキーコードからこれへ変換し、IWindowEventListenerで発行する。
	* 上位層(ImGuiバックエンド等)はこれを自分の表現へマッピングする。
	*/
	enum class Key : uint16_t
	{
		Unknown = 0,

		// 制御・編集
		Tab,
		LeftArrow, RightArrow, UpArrow, DownArrow,
		PageUp, PageDown, Home, End,
		Insert, Delete, Backspace, Space, Enter, Escape,

		// 修飾
		LeftCtrl, LeftShift, LeftAlt, LeftSuper,
		RightCtrl, RightShift, RightAlt, RightSuper,
		Menu,

		// 数字(メイン行)
		Num0, Num1, Num2, Num3, Num4, Num5, Num6, Num7, Num8, Num9,

		// 英字
		A, B, C, D, E, F, G, H, I, J, K, L, M,
		N, O, P, Q, R, S, T, U, V, W, X, Y, Z,

		// ファンクション
		F1, F2, F3, F4, F5, F6, F7, F8, F9, F10, F11, F12,

		// 記号
		Apostrophe, Comma, Minus, Period, Slash, Semicolon, Equal,
		LeftBracket, Backslash, RightBracket, GraveAccent,

		// ロック・特殊
		CapsLock, ScrollLock, NumLock, PrintScreen, Pause,

		// テンキー
		Keypad0, Keypad1, Keypad2, Keypad3, Keypad4,
		Keypad5, Keypad6, Keypad7, Keypad8, Keypad9,
		KeypadDecimal, KeypadDivide, KeypadMultiply, KeypadSubtract, KeypadAdd, KeypadEnter,

		Count
	};

	/** 修飾キーの集合(左右は区別しない。ショートカット判定用)。 */
	enum class KeyModifier : uint8_t
	{
		None = 0,
		Ctrl = 1 << 0,
		Shift = 1 << 1,
		Alt = 1 << 2,
		Super = 1 << 3,
	};
	ZEN_IMPLEMENT_FLAG_OPERATORS(KeyModifier)

	/** キー + 修飾の組。キーバインド(ショートカット)の左辺。 */
	struct InputChord final
	{
		Key key{ Key::Unknown };
		KeyModifier modifiers{ KeyModifier::None };

		auto operator<=>(const InputChord&) const = default;
	};

	/** Keyが修飾キーなら対応するKeyModifierを返す(そうでなければNone)。 */
	[[nodiscard]] constexpr KeyModifier ToKeyModifier(Key key) noexcept
	{
		switch (key)
		{
		case Key::LeftCtrl: case Key::RightCtrl: return KeyModifier::Ctrl;
		case Key::LeftShift: case Key::RightShift: return KeyModifier::Shift;
		case Key::LeftAlt: case Key::RightAlt: return KeyModifier::Alt;
		case Key::LeftSuper: case Key::RightSuper: return KeyModifier::Super;
		default: return KeyModifier::None;
		}
	}
}
