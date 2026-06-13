#pragma once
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
}
