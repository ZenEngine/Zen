using System;
using System.ComponentModel;
using Avalonia.Threading;
using ZenEditor.Core.Services;
using ZenEditor.RuntimePreview;
using ZenEditor.UI;
using ZenEditor.UiLayoutEditor.ViewModels;
using ZenEditor.UiLayoutEditor.Views;

namespace ZenEditor.UiLayoutEditor.Integration
{
    /// <summary>
    /// UI レイアウトエディタ 1 タブぶんのライブプレビュー(UiLayoutEditor.md P2)。ランタイムのプレビューセッション(第 2 窓)を
    /// タブのプレビュー枠へ埋め込み、**編集中のマークアップそのもの**と選択を送る。ランタイムはそれを本物の UI として表示し
    /// (保存も cook も要らない)、クリックされたノードのパスを返す = エディタの選択になる。
    /// <para>
    /// 送る頻度: 詳細パネルのドラッグはマークアップを毎回作り直すので、短い間隔(<see cref="SendInterval"/>)でまとめて最後の
    /// 状態だけ送る。ランタイム側も作り直しを 2 フレームに 1 回までに間引く(UiRoot::SetLayer の規約)。
    /// </para>
    /// </summary>
    public sealed class UiLayoutPreviewSession
    {
        private static readonly TimeSpan SendInterval = TimeSpan.FromMilliseconds(60);
        private readonly UiLayoutEditorViewModel _vm;
        private readonly UiLayoutEditorView _view;
        private readonly IUiLayoutPreviewChannel _channel;
        private readonly AssetPreviewService _preview;
        private readonly DispatcherTimer _sendTimer;
        private ulong _sessionId;
        private bool _closed;

        private UiLayoutPreviewSession(
            UiLayoutEditorViewModel vm, UiLayoutEditorView view, IUiLayoutPreviewChannel channel, AssetPreviewService preview)
        {
            _vm = vm;
            _view = view;
            _channel = channel;
            _preview = preview;
            _sendTimer = new DispatcherTimer { Interval = SendInterval };
            _sendTimer.Tick += (_, _) =>
            {
                _sendTimer.Stop();
                SendState();
            };
        }

        private sealed class TabShell : IPreviewWindowShell
        {
            private readonly EditorTab _tab;

            public TabShell(EditorTab tab, ExternalHwndHost host)
            {
                _tab = tab;
                Host = host;
                _tab.Closed += () => Closed?.Invoke();
            }

            public ulong SessionId => 0;
            public ExternalHwndHost? Host { get; }
            public event Action? Closed;
            public void Activate() => _tab.Activate();
            public void Close() => _tab.Close();
        }

        /// <summary>タブにプレビューを結ぶ(埋め込み先が無い・id が無効なら理由をログへ出して何もしない)。</summary>
        public static UiLayoutPreviewSession? Attach(
            UiLayoutEditorViewModel vm, UiLayoutEditorView view, EditorTab tab,
            AssetPreviewService preview, IUiLayoutPreviewChannel channel, ILogService? log)
        {
            if (!vm.AssetId.IsValid || view.PreviewViewportHost is not { } host)
            {
                log?.Log(LogLevel.Warning,
                    $"UI レイアウトのプレビューを開始できません: {(vm.AssetId.IsValid ? "PreviewHost が null" : "AssetId が無効")}", "AssetPreview");
                return null;
            }
            var session = new UiLayoutPreviewSession(vm, view, channel, preview);
            vm.PreviewStatus = "Starting preview…";
            // 状態は Open の後にも送る(Open はランタイムの起動・枠の準備を待って遅れて出る。窓の再割り当て = Open の再送の
            // たびに今の状態を送り直す)。
            preview.SessionOpenSent += session.OnSessionOpenSent;
            session._sessionId = preview.OpenEmbedded(vm.AssetId, AssetTypeId.Of(typeof(ZenEditor.Core.Assets.UiLayoutAsset)),
                new TabShell(tab, host));
            vm.MarkupChanged += session.OnMarkupChanged;
            vm.PropertyChanged += session.OnVmPropertyChanged;
            channel.EventReceived += session.OnEvent;
            tab.Closed += session.Detach;
            session.SendState();
            return session;
        }

        private void OnSessionOpenSent(ulong sessionId)
        {
            if (sessionId == _sessionId)
            {
                SendState();
            }
        }

        private void OnMarkupChanged(string markup) => ScheduleSend();

        private void OnVmPropertyChanged(object? sender, PropertyChangedEventArgs e)
        {
            if (e.PropertyName is nameof(UiLayoutEditorViewModel.SelectedPath) or nameof(UiLayoutEditorViewModel.PreviewResolution))
            {
                ScheduleSend();
            }
        }

        private void ScheduleSend()
        {
            if (!_closed && !_sendTimer.IsEnabled)
            {
                _sendTimer.Start(); // 間隔内の変更はまとめて、最後の状態を送る
            }
        }

        private void SendState()
        {
            if (_closed)
            {
                return;
            }
            UiPreviewResolution resolution = _vm.PreviewResolution;
            _ = _channel.SendStateAsync(_sessionId, _vm.Markup, _vm.SelectedPath, resolution.Width, resolution.Height);
        }

        private void OnEvent(UiLayoutPreviewEvent e)
        {
            if (_closed || e.SessionId != _sessionId)
            {
                return;
            }
            switch (e.Kind)
            {
                case UiLayoutPreviewEventKind.Picked:
                    _vm.SelectByPath(e.Text);
                    break;
                case UiLayoutPreviewEventKind.Loaded:
                    _vm.PreviewStatus = null;
                    break;
                case UiLayoutPreviewEventKind.LoadFailed:
                    _vm.PreviewStatus = $"Preview could not load the markup: {e.Text}";
                    break;
                case UiLayoutPreviewEventKind.Moved:
                    if (TryParseMove(e.Text, out string path, out float x, out float y))
                    {
                        _vm.ApplyPreviewMove(path, x, y); // 書けばマークアップが変わり、送り直しで確定値が表示される
                    }
                    break;
                case UiLayoutPreviewEventKind.ContextMenu:
                    if (TryParseMove(e.Text, out string menuPath, out float menuX, out float menuY) && _vm.SelectByPath(menuPath))
                    {
                        _view.OpenPreviewContextMenu(menuX, menuY); // 階層と同じメニュー(対象 = いまの選択)
                    }
                    break;
            }
        }

        /// <summary>"パス|x|y" を読む(パスは "0/2/1"、ルート = "")。</summary>
        internal static bool TryParseMove(string text, out string path, out float x, out float y)
        {
            path = string.Empty;
            x = y = 0;
            string[] parts = text.Split('|');
            if (parts.Length != 3
                || !float.TryParse(parts[1], System.Globalization.NumberStyles.Float, System.Globalization.CultureInfo.InvariantCulture, out x)
                || !float.TryParse(parts[2], System.Globalization.NumberStyles.Float, System.Globalization.CultureInfo.InvariantCulture, out y))
            {
                return false;
            }
            path = parts[0];
            return true;
        }

        private void Detach()
        {
            _closed = true;
            _sendTimer.Stop();
            _preview.SessionOpenSent -= OnSessionOpenSent;
            _vm.MarkupChanged -= OnMarkupChanged;
            _vm.PropertyChanged -= OnVmPropertyChanged;
            _channel.EventReceived -= OnEvent;
        }
    }
}
