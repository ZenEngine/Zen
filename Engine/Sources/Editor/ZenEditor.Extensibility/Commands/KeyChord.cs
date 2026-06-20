using System;

namespace ZenEditor.Extensibility
{
    /// <summary>修飾キー。Avalonia 非依存の中立表現（UI 層で変換する）。</summary>
    [Flags]
    public enum ModKeys
    {
        None = 0,
        Ctrl = 1 << 0,
        Shift = 1 << 1,
        Alt = 1 << 2,
        Meta = 1 << 3, // Windows / Command
    }

    /// <summary>
    /// 1 つのキーバインド（修飾キー + 主キー）の中立表現。
    /// 主キーは Avalonia の <c>Key</c> 名と一致する文字列（"F2" / "Delete" / "S"）で持ち、
    /// UI 層が <c>Avalonia.Input.KeyGesture</c> へ変換する。値型なので keymap の辞書/比較に使える。
    /// データ駆動（ini/json への永続化）を見据えて、文字列往復（<see cref="Parse"/> / <see cref="ToString"/>）を備える。
    /// </summary>
    public readonly record struct KeyChord(ModKeys Modifiers, string Key)
    {
        public bool IsEmpty => string.IsNullOrEmpty(Key);

        /// <summary>"Ctrl+Shift+P" 形式を解釈する。未知トークンがあれば false。</summary>
        public static bool TryParse(string? text, out KeyChord chord)
        {
            chord = default;
            if (string.IsNullOrWhiteSpace(text))
            {
                return false;
            }

            ModKeys mods = ModKeys.None;
            string? key = null;
            foreach (string raw in text.Split('+', StringSplitOptions.RemoveEmptyEntries | StringSplitOptions.TrimEntries))
            {
                switch (raw.ToLowerInvariant())
                {
                    case "ctrl": case "control": mods |= ModKeys.Ctrl; break;
                    case "shift": mods |= ModKeys.Shift; break;
                    case "alt": mods |= ModKeys.Alt; break;
                    case "meta": case "win": case "cmd": mods |= ModKeys.Meta; break;
                    default:
                        if (key != null)
                        {
                            return false; // 主キーは 1 つだけ
                        }
                        key = raw;
                        break;
                }
            }

            if (key == null)
            {
                return false;
            }
            chord = new KeyChord(mods, key);
            return true;
        }

        public static KeyChord Parse(string text) =>
            TryParse(text, out KeyChord c) ? c : throw new FormatException($"Invalid key chord: '{text}'");

        public override string ToString()
        {
            if (IsEmpty)
            {
                return string.Empty;
            }

            var sb = new System.Text.StringBuilder();
            if (Modifiers.HasFlag(ModKeys.Ctrl)) { sb.Append("Ctrl+"); }
            if (Modifiers.HasFlag(ModKeys.Shift)) { sb.Append("Shift+"); }
            if (Modifiers.HasFlag(ModKeys.Alt)) { sb.Append("Alt+"); }
            if (Modifiers.HasFlag(ModKeys.Meta)) { sb.Append("Meta+"); }
            sb.Append(Key);
            return sb.ToString();
        }
    }
}
