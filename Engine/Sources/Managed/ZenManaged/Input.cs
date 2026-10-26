using System.Numerics;

namespace ZenManaged;

/// <summary>
/// キーコード。**C++ の zen::Key(ZnAppCore/PlatformBase/InputTypes.h)のミラー**(値=並び順)。
/// C++ 側で Key を追加/並び替えしたらここも合わせること。
/// </summary>
public enum Key : ushort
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

public enum MouseButton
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
    /// <summary>
    /// 完了した simulation tick 数(Docs/Design/GameVerificationLoop.md §3)。準備完了(門が開いた瞬間)が 0。
    /// 進めるフレームの Update 中は「いま Tick+1 番目を進めている」= 見えている状態は tick <see cref="Tick"/> の終わり。
    /// 止まったフレームでは更新しない。時計の無い World(編集中)は 0。
    /// </summary>
    public static ulong Tick { get; internal set; }
}

/// <summary>アクション入力の位相(C++ InputTriggerEvent のミラー。値=並び順)。</summary>
public enum InputActionPhase : byte
{
    None,
    Started,
    Ongoing,
    Triggered,
    Completed,
    Canceled,
}

/// <summary>
/// アクション入力 1 件のフレーム状態。値は Bool/Axis1D/2D/3D をひとつの Vector3 で運ぶ
/// (native InputSystem の InputActionValue と同じ規約)。
/// </summary>
public readonly struct InputActionState
{
    public readonly Vector3 Value;
    public readonly InputActionPhase Phase;

    /// <summary>作動中か(閾値超え。Down 系の「押しっぱなし」判定)。</summary>
    public readonly bool IsActive;

    internal InputActionState(Vector3 value, InputActionPhase phase, bool isActive)
    {
        Value = value;
        Phase = phase;
        IsActive = isActive;
    }

    /// <summary>このフレームで発火したか(Pressed/Released/Hold 完了/Tap 成立)。</summary>
    public bool IsTriggered => Phase == InputActionPhase.Triggered;

    /// <summary>このフレームで押し始めたか。</summary>
    public bool IsStarted => Phase == InputActionPhase.Started;

    public float Axis1D => Value.X;
    public Vector2 Axis2D => new(Value.X, Value.Y);
    public bool AsBool(float threshold = 0.5f) => Value.X > threshold;
}

/// <summary>
/// 入力スナップショット(このフレームの状態)。native は毎フレーム1回だけ状態を運び、
/// GetKey/GetKeyDown/GetAction 等は managed 内のコピー読み+前フレーム差分=境界横断ゼロ。
/// 生のキー/マウス API は UI・デバッグ向けの補助で、ゲームロジックは GetAction(アクション名)を使う
/// (バインドの真実は native InputSystem のマッピングコンテキスト)。
/// </summary>
public static class Input
{
    private static readonly byte[] _keys = new byte[32];
    private static readonly byte[] _previousKeys = new byte[32];
    private static uint _buttons;
    private static uint _previousButtons;

    // アクション入力(native スナップショットのコピー)。ハッシュ→index はフレームごとに貼り直す。
    private static ScriptActionState[] _actions = [];
    private static readonly Dictionary<ulong, int> _actionIndex = new(); // key = (player << 32) | nameHash
    private static readonly Dictionary<string, uint> _actionNameHashCache = new();

    public static Vector2 MousePosition { get; private set; }
    public static float WheelDelta { get; private set; }

    /// <summary>
    /// アクションの現フレーム状態を返す(未登録・供給元未接続は既定値=None/0)。
    /// 名前は入力定義(Input.json)のアクション名と一致させること。評価はローカルプレイヤー単位
    /// (player = 合成ルートのプレイヤー番号。メインビューポート=0。分割画面の 2 人目は 1)。
    /// </summary>
    public static InputActionState GetAction(string actionName, int player = 0)
    {
        if (!_actionNameHashCache.TryGetValue(actionName, out uint hash))
        {
            hash = Fnv1a32(actionName);
            _actionNameHashCache[actionName] = hash;
        }
        if (player < 0 || !_actionIndex.TryGetValue(((ulong)(uint)player << 32) | hash, out int index))
        {
            return default;
        }
        ref readonly ScriptActionState state = ref _actions[index];
        return new InputActionState(
            new Vector3(state.X, state.Y, state.Z),
            (InputActionPhase)state.Event,
            state.Active != 0);
    }

    /// <summary>GetAction(name).IsTriggered の略記(Pressed/Hold/Tap 系の発火判定)。</summary>
    public static bool GetActionTriggered(string actionName, int player = 0) => GetAction(actionName, player).IsTriggered;

    /// <summary>
    /// マッピングコンテキスト(InputMappingContext アセット。名前=アセットのコンテキスト名)を積む/降ろす。
    /// メニュー中・乗り物中など状態依存の入力切替に使う(既定のコンテキストは PlayerInputComponent を持つ Entity を
    /// GameSession.Possess / AttachInput で参加者に割り当てたときに調停者が積む。Docs/Design/Input.md)。
    /// 定義そのものは native(アセット)にあり、ここは名前で有効化するだけ。プレイヤーのマッピング集合に無い
    /// コンテキスト(まだ積まれたことが無いアセット)は false。アセット参照で確実に指すなら
    /// <see cref="SetContextActive(ResourceId{ResInputMappingContext}, bool, int)"/>。
    /// プレイヤー単位(player=ローカルプレイヤー番号。メインビューポート=0)。反映は次フレームの入力評価から。
    /// </summary>
    public static unsafe bool SetContextActive(string contextName, bool active, int player = 0)
    {
        if (Native.Api.InputSetContextActive == null)
        {
            return false;
        }
        int byteCount = System.Text.Encoding.UTF8.GetByteCount(contextName);
        Span<byte> buffer = byteCount <= 128 ? stackalloc byte[byteCount + 1] : new byte[byteCount + 1];
        System.Text.Encoding.UTF8.GetBytes(contextName, buffer);
        buffer[byteCount] = 0;
        fixed (byte* p = buffer)
        {
            return Native.Api.InputSetContextActive(player, p, active ? 1 : 0) != 0;
        }
    }

    /// <summary>アセット参照で指定する版(PlayerInputComponent で積まれたコンテキストを id で切り替える)。</summary>
    public static unsafe bool SetContextActive(ResourceId<ResInputMappingContext> context, bool active, int player = 0)
    {
        if (Native.Api.InputSetContextActiveById == null || !context.IsValid)
        {
            return false;
        }
        return Native.Api.InputSetContextActiveById(player, context.Low, context.High, active ? 1 : 0) != 0;
    }

    // FNV-1a32(UTF-8)。native InputSystem::HashActionName と定義を一致させること。
    private static uint Fnv1a32(string text)
    {
        uint hash = 2166136261;
        foreach (byte b in System.Text.Encoding.UTF8.GetBytes(text))
        {
            hash ^= b;
            hash *= 16777619;
        }
        return hash;
    }

    public static bool GetKey(Key key) => IsSet(_keys, (int)key);
    public static bool GetKeyDown(Key key) => IsSet(_keys, (int)key) && !IsSet(_previousKeys, (int)key);
    public static bool GetKeyUp(Key key) => !IsSet(_keys, (int)key) && IsSet(_previousKeys, (int)key);

    public static bool GetMouseButton(MouseButton button) => (_buttons & (1u << (int)button)) != 0;
    public static bool GetMouseButtonDown(MouseButton button)
        => (_buttons & (1u << (int)button)) != 0 && (_previousButtons & (1u << (int)button)) == 0;
    public static bool GetMouseButtonUp(MouseButton button)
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

        // アクション入力: native のバッファは Update の間だけ有効なので即コピーする。
        int actionCount = context->Actions != null ? context->ActionCount : 0;
        if (_actions.Length < actionCount)
        {
            _actions = new ScriptActionState[actionCount];
        }
        _actionIndex.Clear();
        for (int i = 0; i < actionCount; i++)
        {
            _actions[i] = context->Actions[i];
            _actionIndex[((ulong)_actions[i].Player << 32) | _actions[i].NameHash] = i;
        }
    }
}
