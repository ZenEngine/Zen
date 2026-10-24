using System;
using System.Collections.Generic;

namespace ZenEditor.UI
{
    /// <summary>
    /// コマンド実行・可否判定・<c>When</c> 評価に渡る文脈情報。
    /// メニュー / ショートカット / コマンドパレットのどの経路から起動されても同じ型が渡る。
    /// </summary>
    public sealed class CommandContext
    {
        /// <summary>起動元コントロール等（右クリック対象の DataContext など）。</summary>
        public object? Source { get; init; }

        /// <summary>対象となる選択。経路により供給元が違う（右クリック=対象ビュー / ショートカット=選択サービス）。</summary>
        public IReadOnlyList<object> Selection { get; init; } = Array.Empty<object>();

        /// <summary>評価時点の文脈キー。<c>When</c> 述語とメニュー可視判定が参照する。</summary>
        public IContextSnapshot Keys { get; init; } = ContextSnapshot.Empty;

        /// <summary>クリップボード(コピー/ペースト系コマンド用)。経路により UI 層が供給する。</summary>
        public IClipboardService? Clipboard { get; init; }

        /// <summary>呼び出し元がコマンドへ渡す引数(例: Project.Settings に「最初に選ぶページの型」)。意味はコマンドごと。</summary>
        public object? Parameter { get; init; }
    }
}
