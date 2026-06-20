using System;
using System.Collections.Generic;
using System.Linq;

namespace ZenEditor.Extensibility
{
    /// <summary>キーマップ層。下から積み、上の層が同条件で勝つ。ユーザー定義は最上位。</summary>
    public enum KeymapLayer
    {
        Default = 0, // エンジン既定（コードで宣言）
        Preset = 1,  // プリセット（Maya/Blender 風など）
        User = 2,    // ユーザー上書き（永続化）
    }

    /// <summary>
    /// 1 本のキーバインド = データ。<see cref="When"/> が真のときだけ有効（VS Code の when 句に相当）。
    /// 同一 <see cref="Chord"/> が複数あっても、文脈と層/優先度で勝者が一意に決まる。
    /// </summary>
    public sealed class KeyBinding
    {
        public required KeyChord Chord { get; init; }
        public required string CommandId { get; init; }

        /// <summary>有効条件。null は「常に有効」。文脈キー（<see cref="CommandContext.Keys"/>）を見る。</summary>
        public Func<CommandContext, bool>? When { get; init; }

        public KeymapLayer Layer { get; init; } = KeymapLayer.Default;

        /// <summary>同層・同 chord 内での順位（大きいほど優先）。</summary>
        public int Priority { get; init; }
    }

    /// <summary>
    /// gesture → commandId を解決する中央データ表。リマップ・プリセット・競合検出はすべてここから。
    /// </summary>
    public interface IKeymap
    {
        void Add(KeyBinding binding);

        /// <summary>あるコマンドの全バインドを除去（ユーザーリマップ用）。除去数を返す。</summary>
        int RemoveCommand(string commandId);

        /// <summary>chord と文脈から、有効な勝者コマンド id を返す。無ければ null。</summary>
        string? Resolve(KeyChord chord, CommandContext context);

        /// <summary>そのコマンドの代表 chord（メニューのショートカット表示用）。無ければ null。</summary>
        KeyChord? PrimaryChord(string commandId);

        IReadOnlyList<KeyBinding> Bindings { get; }
        event Action? Changed;
    }

    public sealed class Keymap : IKeymap
    {
        private readonly List<KeyBinding> _bindings = new();

        public event Action? Changed;

        public void Add(KeyBinding binding)
        {
            _bindings.Add(binding);
            Changed?.Invoke();
        }

        public int RemoveCommand(string commandId)
        {
            int removed = _bindings.RemoveAll(b => b.CommandId == commandId);
            if (removed > 0)
            {
                Changed?.Invoke();
            }
            return removed;
        }

        public string? Resolve(KeyChord chord, CommandContext context)
        {
            KeyBinding? winner = null;
            foreach (KeyBinding b in _bindings)
            {
                if (!b.Chord.Equals(chord))
                {
                    continue;
                }
                if (b.When != null && !b.When(context))
                {
                    continue;
                }
                // 層 → 優先度 → 登録順（後勝ち）で勝者を決める。
                if (winner == null || IsHigher(b, winner))
                {
                    winner = b;
                }
            }
            return winner?.CommandId;
        }

        public KeyChord? PrimaryChord(string commandId)
        {
            KeyBinding? best = null;
            foreach (KeyBinding b in _bindings)
            {
                if (b.CommandId == commandId && (best == null || IsHigher(b, best)))
                {
                    best = b;
                }
            }
            return best?.Chord;
        }

        public IReadOnlyList<KeyBinding> Bindings => _bindings;

        // 後勝ち: 層が上か、同層で優先度が高ければ勝つ。等しければ後勝ち（呼び出し側が後発を渡す）。
        private static bool IsHigher(KeyBinding candidate, KeyBinding current)
        {
            if (candidate.Layer != current.Layer)
            {
                return candidate.Layer > current.Layer;
            }
            return candidate.Priority >= current.Priority;
        }
    }
}
