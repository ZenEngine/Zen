using System;
using System.Collections.Generic;
using Avalonia;
using Avalonia.Controls;
using Avalonia.Input;
using Avalonia.Interactivity;
using Avalonia.VisualTree;
using ZenEditor.Core.Services;
using ZenEditor.UI;

namespace ZenEditor.App.Input
{
    /// <summary>
    /// ショートカット解決の単一窓口。各コントロールに KeyBinding を撒かず、ここへ集約する。
    /// フォーカス変化を文脈キー（<c>focusedPanel</c>）へ反映し、キー入力時に
    /// <see cref="IKeymap"/> で勝者コマンドを解決して <see cref="ICommandRegistry"/> で起動する。
    /// 「フォーカス＝ルーティング」ではなく「フォーカス→文脈キー（データ）→when 評価」という構図。
    /// </summary>
    public sealed class InputManager
    {
        private readonly ICommandRegistry _commands;
        private readonly IKeymap _keymap;
        private readonly IContextKeyService _contextKeys;
        private readonly ISelectionService _selection;
        private readonly IClipboardService _clipboard;
        private readonly Window _window;
        // 直前にフォーカスを持っていたスコープ(パネル)。フォーカスが null へ落ちた後のキーの宛先(弱参照 = パネルを延命しない)。
        private WeakReference<Control>? _lastScope;

        public InputManager(
            Window window,
            ICommandRegistry commands,
            IKeymap keymap,
            IContextKeyService contextKeys,
            ISelectionService selection,
            IClipboardService clipboard)
        {
            _commands = commands;
            _keymap = keymap;
            _contextKeys = contextKeys;
            _selection = selection;
            _clipboard = clipboard;
            _window = window;

            // フォーカスが移るたびに focusedPanel を更新（バブルで拾う）。
            window.AddHandler(InputElement.GotFocusEvent, OnGotFocus, RoutingStrategies.Bubble);

            // 選択数も文脈キーにしておく（When から `selectionCount` を見られる）。
            _selection.Changed += _ => _contextKeys.Set("selectionCount", _selection.Selection.Count);
            _contextKeys.Set("selectionCount", _selection.Selection.Count);

            // 子コントロール（TextBox 等）が処理しなかったキーだけを拾う＝テキスト入力を奪わない。
            window.AddHandler(InputElement.KeyDownEvent, OnKeyDown, RoutingStrategies.Bubble, handledEventsToo: false);
        }

        private void OnGotFocus(object? sender, GotFocusEventArgs e)
        {
            string? scope = InputScope.ResolveFrom(e.Source as Visual);
            _contextKeys.Set(InputScope.FocusedPanelKey, scope);
            Control? scopeControl = InputScope.ResolveControlFrom(e.Source as Visual);
            _lastScope = scopeControl != null ? new WeakReference<Control>(scopeControl) : null;
        }

        /// <summary>
        /// キーの宛先のスコープ。フォーカスが null(フォーカスしていた行が消えた / 編集欄が閉じた等でどこにも無い)なら、
        /// キーは Window に届いてスコープが解決できない。このとき focusedPanel は直前のパネルのまま(GotFocus が来ない)なので、
        /// そのパネルのスコープへ届ける(文脈キーと宛先を食い違わせない)。パネルが画面から外れている / 無効なら諦める。
        /// </summary>
        private Control? ResolveScope(Visual? source)
        {
            if (InputScope.ResolveControlFrom(source) is { } scope)
            {
                return scope;
            }
            if (_window.FocusManager?.GetFocusedElement() != null
                || _lastScope == null || !_lastScope.TryGetTarget(out Control? last))
            {
                return null;
            }
            return last.IsEffectivelyVisible && last.IsEffectivelyEnabled && ReferenceEquals(last.GetVisualRoot(), _window) ? last : null;
        }

        private void OnKeyDown(object? sender, KeyEventArgs e)
        {
            KeyChord chord = KeyChordInterop.FromKeyEvent(e.Key, e.KeyModifiers);
            if (chord.IsEmpty)
            {
                return; // 修飾キー単独
            }

            // テキスト入力中は文字になるキー(修飾なし/Shift のみ)をショートカットへ回さない。
            // Avalonia は KeyDown → TextInput の順で、TextBox は文字キーの KeyDown を Handled にしないため、
            // ここで拾うと F/G/H 等の単キーバインドが文字を食う(TextInput が発火しない)。
            if (IsTypingKey(e.Key, e.KeyModifiers) && IsInTextInput(e.Source as Visual))
            {
                return;
            }

            // ビュー固有コマンド（Outliner.Rename 等）が対象ビューに届くよう、
            // フォーカススコープの DataContext を Source に載せる（右クリック経路と対称）。
            Control? scope = ResolveScope(e.Source as Visual);

            // 選択はフォーカス中パネルが自前で持つなら（コンテンツブラウザ等）それを使う。
            // 右クリックメニューと同じ ISelectionSource 経路に統一する（無ければモデル選択）。
            IReadOnlyList<object> selection = (scope?.DataContext as ISelectionSource)?.GetSelectedItems()
                ?? _selection.Selection;

            var ctx = new CommandContext
            {
                Source = scope?.DataContext,
                Selection = selection,
                Keys = _contextKeys.Snapshot(),
                Clipboard = _clipboard,
            };

            string? commandId = _keymap.Resolve(chord, ctx);
            if (commandId != null && _commands.TryInvoke(commandId, ctx))
            {
                e.Handled = true;
            }
        }

        /// <summary>修飾なし(または Shift のみ)で文字を打つキーか。</summary>
        internal static bool IsTypingKey(Key key, KeyModifiers mods)
        {
            if ((mods & ~KeyModifiers.Shift) != KeyModifiers.None)
            {
                return false;
            }
            return key is (>= Key.A and <= Key.Z) or (>= Key.D0 and <= Key.D9) or (>= Key.NumPad0 and <= Key.Divide)
                or Key.Space or (>= Key.OemSemicolon and <= Key.OemBackslash) or Key.Oem102; // Oem 記号キーは連番
        }

        /// <summary>フォーカス元がテキスト入力(TextBox またはその内部)か。</summary>
        internal static bool IsInTextInput(Visual? source)
        {
            for (Visual? v = source; v != null; v = v.GetVisualParent())
            {
                if (v is TextBox)
                {
                    return true;
                }
            }
            return false;
        }
    }
}
