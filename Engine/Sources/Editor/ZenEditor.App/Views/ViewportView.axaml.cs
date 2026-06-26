using System;
using System.IO;
using Avalonia.Controls;
using Avalonia.Markup.Xaml;
using Avalonia.Threading;
using ZenEditor.App.Viewport;
using ZenEditor.UI;
using ZenEditor.Controls;

namespace ZenEditor.App.Views
{
    public partial class ViewportView : UserControl
    {
        private NativeAppHost _host = null!;
        private StackPanel _placeholder = null!;
        private TextBlock _placeholderText = null!;

        public ViewportView()
        {
            InitializeComponent();

            _host = this.FindControl<NativeAppHost>("Host")!;
            _placeholder = this.FindControl<StackPanel>("Placeholder")!;
            _placeholderText = this.FindControl<TextBlock>("PlaceholderText")!;

            // アタッチ前に exe を設定 → アタッチ時に自動で埋め込み開始。
            // ランタイム exe は環境変数 ZEN_RUNTIME_EXE を優先、無ければ既定パス。
            string exe = Environment.GetEnvironmentVariable("ZEN_RUNTIME_EXE")
                ?? "E:/Zen/Engine/binaries/win64/Zen-Entry.exe";
            _host.ExePath = exe;
            _host.WorkingDirectory = Path.GetDirectoryName(exe) ?? string.Empty;

            if (!File.Exists(exe))
            {
                _placeholderText.Text = "Runtime exe not found:\n" + exe;
            }

            _host.StateChanged += OnHostStateChanged;
            // ランタイムが終了したら、ネイティブウィンドウを外して Viewport を純 Avalonia 化する。
            // （ネイティブ窓が乗っていると Dock のドロップ先を塞いで再ドックできなくなるため）
            _host.Exited += OnHostExited;
            UpdatePlaceholder();

            // ViewportService に自身を登録（メニューからの制御用）。
            if (ViewportService.Current is { } svc)
            {
                svc.Host = _host;
                svc.ExePath = exe;
            }
        }

        private void OnHostStateChanged() => Dispatcher.UIThread.Post(UpdatePlaceholder);

        private void OnHostExited() => Dispatcher.UIThread.Post(() =>
        {
            _host.IsVisible = false; // ネイティブ窓を破棄 → ドック可能に戻す
            UpdatePlaceholder();
        });

        private void UpdatePlaceholder()
        {
            _placeholder.IsVisible = !_host.IsEmbedded;
        }

        private void InitializeComponent()
        {
            AvaloniaXamlLoader.Load(this);
        }
    }
}
