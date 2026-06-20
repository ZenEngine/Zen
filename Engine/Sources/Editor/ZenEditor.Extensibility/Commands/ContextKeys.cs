using System;
using System.Collections.Generic;

namespace ZenEditor.Extensibility
{
    /// <summary>
    /// 評価時点の文脈キーの読み取りビュー。keymap の <c>When</c> 述語やメニューの可視判定はこれを見る。
    /// VS Code の context key に相当（"focusedPanel" == "Outliner" / "selectionCount" など）。
    /// </summary>
    public interface IContextSnapshot
    {
        object? Get(string key);
        string? GetString(string key);
        int GetInt(string key, int fallback = 0);
        bool GetBool(string key);
    }

    /// <summary>イミュータブルな文脈スナップショット。<see cref="With"/> で派生を作れる。</summary>
    public sealed class ContextSnapshot : IContextSnapshot
    {
        public static IContextSnapshot Empty { get; } = new ContextSnapshot(new Dictionary<string, object?>());

        private readonly IReadOnlyDictionary<string, object?> _values;

        public ContextSnapshot(IReadOnlyDictionary<string, object?> values) => _values = values;

        public object? Get(string key) => _values.TryGetValue(key, out object? v) ? v : null;

        public string? GetString(string key) => Get(key) as string;

        public int GetInt(string key, int fallback = 0) => Get(key) is int i ? i : fallback;

        public bool GetBool(string key) => Get(key) is bool b && b;

        /// <summary>1 キーだけ差し替えた新スナップショットを返す（評価時のオーバーレイ用）。</summary>
        public ContextSnapshot With(string key, object? value)
        {
            var copy = new Dictionary<string, object?>(_values) { [key] = value };
            return new ContextSnapshot(copy);
        }
    }

    /// <summary>
    /// エディタ全体の文脈キーを保持する単一の真実。フォーカスやモードの変化に応じて更新され、
    /// keymap 解決やメニュー構築時に <see cref="Snapshot"/> が評価対象になる。
    /// </summary>
    public interface IContextKeyService
    {
        void Set(string key, object? value);
        object? Get(string key);
        IContextSnapshot Snapshot();
        event Action? Changed;
    }

    public sealed class ContextKeyService : IContextKeyService
    {
        private readonly Dictionary<string, object?> _values = new();

        public event Action? Changed;

        public void Set(string key, object? value)
        {
            if (_values.TryGetValue(key, out object? cur) && Equals(cur, value))
            {
                return;
            }
            _values[key] = value;
            Changed?.Invoke();
        }

        public object? Get(string key) => _values.TryGetValue(key, out object? v) ? v : null;

        public IContextSnapshot Snapshot() =>
            new ContextSnapshot(new Dictionary<string, object?>(_values));
    }
}
