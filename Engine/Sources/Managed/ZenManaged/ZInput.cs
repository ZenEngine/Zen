using System.Numerics;

namespace ZenManaged;

/// <summary>
/// キーコード。**C++ の zen::Key(ZnAppCore/PlatformBase/InputTypes.h)のミラー**(値=並び順)。
/// C++ 側で Key を追加/並び替えしたらここも合わせること。
/// </summary>
public enum ZKey : ushort
{
    Unknown = 0,

    Tab,
    LeftArrow, RightArrow, UpArrow, DownArrow,
    PageUp, PageDown, Home, End,
    Insert, Delete, Backspace, Space, Enter, Escape,

    LeftCtrl, LeftShift, LeftAlt, LeftSuper,
    RightCtrl, RightShift, RightAlt, RightSuper,
    Menu,

    Num0, Num1, Num2, Num3, Num4, Num5, Num6, Num7, Num8, Num9,

    A, B, C, D, E, F, G, H, I, J, K, L, M,
    N, O, P, Q, R, S, T, U, V, W, X, Y, Z,

    F1, F2, F3, F4, F5, F6, F7, F8, F9, F10, F11, F12,

    Apostrophe, Comma, Minus, Period, Slash, Semicolon, Equal,
    LeftBracket, Backslash, RightBracket, GraveAccent,

    CapsLock, ScrollLock, NumLock, PrintScreen, Pause,

    Keypad0, Keypad1, Keypad2, Keypad3, Keypad4,
    Keypad5, Keypad6, Keypad7, Keypad8, Keypad9,
    KeypadDecimal, KeypadDivide, KeypadMultiply, KeypadSubtract, KeypadAdd, KeypadEnter,
}

public enum ZMouseButton
{
    Left = 0,
    Right = 1,
    Middle = 2,
}

/// <summary>
/// フレーム時間(native が Update ごとに一括で渡す FrameContext のコピー読み=境界横断ゼロ)。
/// </summary>
public static class ZTime
{
    public static float DeltaSeconds { get; internal set; }
    public static float TotalSeconds { get; internal set; }
    public static ulong FrameNumber { get; internal set; }
}

/// <summary>
/// 入力スナップショット(このフレームの状態)。native は毎フレーム1回だけ状態を運び、
/// GetKey/GetKeyDown 等は managed 内のコピー読み+前フレーム差分=境界横断ゼロ。
/// </summary>
public static class ZInput
{
    private static readonly byte[] _keys = new byte[32];
    private static readonly byte[] _previousKeys = new byte[32];
    private static uint _buttons;
    private static uint _previousButtons;

    public static Vector2 MousePosition { get; private set; }
    public static float WheelDelta { get; private set; }

    public static bool GetKey(ZKey key) => IsSet(_keys, (int)key);
    public static bool GetKeyDown(ZKey key) => IsSet(_keys, (int)key) && !IsSet(_previousKeys, (int)key);
    public static bool GetKeyUp(ZKey key) => !IsSet(_keys, (int)key) && IsSet(_previousKeys, (int)key);

    public static bool GetMouseButton(ZMouseButton button) => (_buttons & (1u << (int)button)) != 0;
    public static bool GetMouseButtonDown(ZMouseButton button)
        => (_buttons & (1u << (int)button)) != 0 && (_previousButtons & (1u << (int)button)) == 0;
    public static bool GetMouseButtonUp(ZMouseButton button)
        => (_buttons & (1u << (int)button)) == 0 && (_previousButtons & (1u << (int)button)) != 0;

    private static bool IsSet(byte[] bits, int index)
        => (uint)index < 256 && (bits[index / 8] & (1 << (index % 8))) != 0;

    /// <summary>フレーム冒頭(Update export)で native の FrameContext から状態を取り込む。</summary>
    internal static unsafe void BeginFrame(FrameContext* context)
    {
        Array.Copy(_keys, _previousKeys, _keys.Length);
        _previousButtons = _buttons;
        for (int i = 0; i < 32; i++)
        {
            _keys[i] = context->Keys[i];
        }
        _buttons = context->MouseButtons;
        MousePosition = new Vector2(context->MouseX, context->MouseY);
        WheelDelta = context->WheelDelta;
    }
}
