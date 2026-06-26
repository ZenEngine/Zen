using System;
using Avalonia;
using Avalonia.Controls;
using Avalonia.Input;
using Avalonia.Interactivity;
using Avalonia.Threading;
using Avalonia.VisualTree;

namespace ZenEditor.Controls
{
    /// <summary>
    /// インライン リネーム用の再利用 TextBox。VS / UE のリネーム欄と同じ体感を提供する:
    /// <list type="bullet">
    ///   <item>表示(可視化)されたら自動でフォーカス＆全選択。</item>
    ///   <item>Enter / フォーカスアウトで <see cref="Committed"/>、Esc で <see cref="Cancelled"/>。</item>
    ///   <item>編集中に「自分の外側」をクリックされたら自分のフォーカスを外す
    ///         (= フォーカスアウト → 確定)。親パネル側に何も足す必要がない。</item>
    /// </list>
    /// 実際の確定/取消の中身(モデル反映など)は <see cref="Committed"/> /
    /// <see cref="Cancelled"/> の購読側が行う。Esc 時は Text を編集開始時の値へ戻す。
    /// </summary>
    public class InlineEditTextBox : TextBox
    {
        // 派生型だと既定の TextBox ControlTheme / スタイルが当たらないため、
        // スタイルキーを TextBox に固定して標準の見た目を引き継ぐ。
        protected override Type StyleKeyOverride => typeof(TextBox);

        /// <summary>Enter またはフォーカスアウトで確定されたとき。</summary>
        public static readonly RoutedEvent<RoutedEventArgs> CommittedEvent =
            RoutedEvent.Register<InlineEditTextBox, RoutedEventArgs>(
                nameof(Committed), RoutingStrategies.Bubble);

        /// <summary>Esc で取り消されたとき。</summary>
        public static readonly RoutedEvent<RoutedEventArgs> CancelledEvent =
            RoutedEvent.Register<InlineEditTextBox, RoutedEventArgs>(
                nameof(Cancelled), RoutingStrategies.Bubble);

        public event EventHandler<RoutedEventArgs>? Committed
        {
            add => AddHandler(CommittedEvent, value);
            remove => RemoveHandler(CommittedEvent, value);
        }

        public event EventHandler<RoutedEventArgs>? Cancelled
        {
            add => AddHandler(CancelledEvent, value);
            remove => RemoveHandler(CancelledEvent, value);
        }

        // Enter/Esc/フォーカスアウトの多重発火を防ぐ(1編集セッションで1回だけ通知する)。
        private bool _finished;
        // Esc 取消時に戻す、編集開始時のテキスト。
        private string? _originalText;
        // 外側クリック監視用ハンドラを張った TopLevel(解除のため保持)。
        private TopLevel? _topLevel;

        protected override void OnGotFocus(GotFocusEventArgs e)
        {
            base.OnGotFocus(e);
            _finished = false;
            _originalText = Text;
            HookOutsidePress();
        }

        protected override void OnLostFocus(RoutedEventArgs e)
        {
            base.OnLostFocus(e);
            UnhookOutsidePress();
            // Enter/Esc で既に確定/取消済みなら何もしない。素のフォーカスアウトは確定扱い。
            if (!_finished)
            {
                _finished = true;
                RaiseEvent(new RoutedEventArgs(CommittedEvent));
            }
        }

        protected override void OnKeyDown(KeyEventArgs e)
        {
            if (e.Key == Key.Enter)
            {
                Finish(CommittedEvent);
                e.Handled = true;
                return;
            }
            if (e.Key == Key.Escape)
            {
                Text = _originalText; // 双方向バインド経由で編集前の値へ戻す。
                Finish(CancelledEvent);
                e.Handled = true;
                return;
            }
            base.OnKeyDown(e);
        }

        protected override void OnAttachedToVisualTree(VisualTreeAttachmentEventArgs e)
        {
            base.OnAttachedToVisualTree(e);
            // IsVisible バインドで表示された直後にこのコントロールが実体化するケース。
            // レイアウト後にフォーカス＆全選択する。
            if (IsEffectivelyVisible)
            {
                FocusAndSelectAll();
            }
        }

        protected override void OnPropertyChanged(Avalonia.AvaloniaPropertyChangedEventArgs change)
        {
            base.OnPropertyChanged(change);
            // 既存コントロールが IsVisible=false→true で「編集開始」したときにフォーカスする。
            if (change.Property == IsVisibleProperty && IsVisible)
            {
                FocusAndSelectAll();
            }
        }

        private void Finish(RoutedEvent<RoutedEventArgs> routedEvent)
        {
            if (_finished)
            {
                return;
            }
            _finished = true;
            UnhookOutsidePress();
            RaiseEvent(new RoutedEventArgs(routedEvent));
        }

        private void FocusAndSelectAll()
        {
            // 可視化/実体化直後はレイアウトが未完なことがあるため次サイクルで実行する。
            Dispatcher.UIThread.Post(
                () =>
                {
                    if (IsEffectivelyVisible)
                    {
                        Focus();
                        SelectAll();
                    }
                },
                DispatcherPriority.Loaded);
        }

        private void HookOutsidePress()
        {
            _topLevel = TopLevel.GetTopLevel(this);
            // 子が Handled にしても拾えるよう handledEventsToo + トンネルで最優先に見る。
            _topLevel?.AddHandler(
                PointerPressedEvent,
                OnGlobalPointerPressed,
                RoutingStrategies.Tunnel | RoutingStrategies.Bubble,
                handledEventsToo: true);
        }

        private void UnhookOutsidePress()
        {
            _topLevel?.RemoveHandler(PointerPressedEvent, OnGlobalPointerPressed);
            _topLevel = null;
        }

        private void OnGlobalPointerPressed(object? sender, PointerPressedEventArgs e)
        {
            // 自分(またはその子)の上のクリックは無視。
            if (IsInsideSelf(e.Source as Visual))
            {
                return;
            }
            // 外側クリック: 明示的に確定する。ClearFocus() は LostFocus を必ずしも発火
            // しないため、LostFocus 連鎖に頼らずここで Committed を飛ばす。
            Finish(CommittedEvent);
            TopLevel.GetTopLevel(this)?.FocusManager?.ClearFocus();
        }

        private bool IsInsideSelf(Visual? source)
        {
            for (Visual? v = source; v != null; v = v.GetVisualParent())
            {
                if (ReferenceEquals(v, this))
                {
                    return true;
                }
            }
            return false;
        }
    }
}
