using System;
using Avalonia.Input;
using ZenEditor.Extensibility;

namespace ZenEditor.UI
{
    /// <summary>中立 <see cref="KeyChord"/> と Avalonia の入力型の変換。UI 層だけが Avalonia を知る。</summary>
    public static class KeyChordInterop
    {
        /// <summary>中立 chord を Avalonia の <see cref="KeyGesture"/> へ。主キーが未知なら null。</summary>
        public static KeyGesture? ToGesture(KeyChord chord)
        {
            if (chord.IsEmpty || !Enum.TryParse<Key>(chord.Key, ignoreCase: true, out Key key))
            {
                return null;
            }
            return new KeyGesture(key, ToAvalonia(chord.Modifiers));
        }

        /// <summary>キーイベントを中立 chord へ。修飾キー単独押下は <c>IsEmpty</c> な chord を返す。</summary>
        public static KeyChord FromKeyEvent(Key key, KeyModifiers modifiers)
        {
            if (IsModifierKey(key))
            {
                return default;
            }
            return new KeyChord(FromAvalonia(modifiers), key.ToString());
        }

        public static bool IsModifierKey(Key key) => key is
            Key.LeftCtrl or Key.RightCtrl or
            Key.LeftShift or Key.RightShift or
            Key.LeftAlt or Key.RightAlt or
            Key.LWin or Key.RWin;

        private static KeyModifiers ToAvalonia(ModKeys mods)
        {
            KeyModifiers result = KeyModifiers.None;
            if (mods.HasFlag(ModKeys.Ctrl)) { result |= KeyModifiers.Control; }
            if (mods.HasFlag(ModKeys.Shift)) { result |= KeyModifiers.Shift; }
            if (mods.HasFlag(ModKeys.Alt)) { result |= KeyModifiers.Alt; }
            if (mods.HasFlag(ModKeys.Meta)) { result |= KeyModifiers.Meta; }
            return result;
        }

        private static ModKeys FromAvalonia(KeyModifiers mods)
        {
            ModKeys result = ModKeys.None;
            if (mods.HasFlag(KeyModifiers.Control)) { result |= ModKeys.Ctrl; }
            if (mods.HasFlag(KeyModifiers.Shift)) { result |= ModKeys.Shift; }
            if (mods.HasFlag(KeyModifiers.Alt)) { result |= ModKeys.Alt; }
            if (mods.HasFlag(KeyModifiers.Meta)) { result |= ModKeys.Meta; }
            return result;
        }
    }
}
