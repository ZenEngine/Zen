using System.IO;
using Avalonia.Threading;
using ZenEditor.Controls;
using ZenEditor.Core.Services;
using ZenEditor.Ipc;

namespace ZenEditor.App.Viewport
{
    /// <summary>
    /// ビューポート（埋め込みランタイム）の起動/停止とランタイム操作(IPC)を仲介する。
    /// 実体の <see cref="NativeAppHost"/> は View が生成し、ViewportViewModel 経由で <see cref="Host"/> に登録される。
    /// メニュー(Viewport → Launch/Stop)からはこのサービス経由で制御する。
    /// </summary>
    public sealed class ViewportService : IRuntimeProcessProvider
    {
        private NativeAppHost? _host;

        public NativeAppHost? Host
        {
            get => _host;
            set
            {
                if (_host != null)
                {
                    _host.StateChanged -= RaiseStateChanged;
                    _host.Exited -= OnHostExited;
                }
                _host = value;
                if (_host != null)
                {
                    // アタッチ前に exe を設定しておくと、ビジュアルツリーへのアタッチ時に自動で埋め込みが始まる。
                    // WorkingDirectory はホスト側が exe のディレクトリへフォールバックするため設定不要。
                    _host.ExePath = ExePath;
                _host.Arguments = Arguments;
                    _host.StateChanged += RaiseStateChanged;
                    _host.Exited += OnHostExited;
                }
                RaiseStateChanged();
            }
        }

        /// <summary>ランタイム(埋め込みプロセス)が接続中か。</summary>
        public bool IsRunning => _host?.IsEmbedded ?? false;

        /// <summary>埋め込みランタイムの PID(未起動なら null)。VS デバッガアタッチ用。</summary>
        public int? RuntimeProcessId => _host?.ProcessId;

        /// <summary>接続状態が変化したとき。ホストのイベント由来のため非 UI スレッドから届き得る。</summary>
        public event System.Action? StateChanged;

        private void RaiseStateChanged() => StateChanged?.Invoke();

        /// <summary>埋め込みランタイム exe。composition root(App)が解決して設定する(見つからなければ空)。</summary>
        public string ExePath { get; set; } = string.Empty;

        /// <summary>ランタイムの起動引数(EditorGeneralConfig.RuntimeArguments。例: --attachPIX)。</summary>
        public string Arguments { get; set; } = string.Empty;

        /// <summary>ランタイム exe が解決済みで存在するか(プレースホルダの案内文の出し分け用)。</summary>
        public bool HasRuntimeExe => !string.IsNullOrEmpty(ExePath) && File.Exists(ExePath);

        /// <summary>
        /// ランタイム IPC(コンソールコマンド送信用)。起動時に App が設定する。
        /// </summary>
        public RuntimeChannel? Channel { get; set; }

        /// <summary>PIX の GPU フレームキャプチャを要求する(ランタイムの gpu.capture コマンド。
        /// --attachPIX 起動時のみ有効。保存先は Saved/Captures)。未接続なら何もしない。</summary>
        public void CapturePixFrame()
        {
            _ = Channel?.SendConsoleCommandAsync("gpu.capture");
        }

        /// <summary>バッファ可視化モード(r.DebugView)をランタイムへ送る。未接続なら何もしない。</summary>
        public void SetDebugViewMode(int modeIndex)
        {
            _ = Channel?.SendConsoleCommandAsync($"r.DebugView {modeIndex}");
        }

        /// <summary>リファレンス・パストレーサ(r.PathTracer)の有効/無効をランタイムへ送る。未接続なら何もしない。</summary>
        public void SetPathTracerEnabled(bool enabled)
        {
            _ = Channel?.SendConsoleCommandAsync($"r.PathTracer {(enabled ? 1 : 0)}");
        }

        public void Start()
        {
            if (Host != null)
            {
                Host.ExePath = ExePath;
            Host.Arguments = Arguments;
                Host.IsVisible = true; // 一度終了して隠している場合に再表示してアタッチさせる
                Host.Restart();
            }
        }

        public void Stop()
        {
            if (Host != null)
            {
                Host.Stop();
                Host.IsVisible = false; // ネイティブ窓を外してドック可能に戻す
            }
        }

        // ランタイムが自分から終了したら、ネイティブウィンドウを外して Viewport を純 Avalonia 化する
        // (ネイティブ窓が乗っていると Dock のドロップ先を塞いで再ドックできなくなるため)。
        private void OnHostExited() => Dispatcher.UIThread.Post(() =>
        {
            if (_host != null)
            {
                _host.IsVisible = false;
            }
            RaiseStateChanged();
        });
    }
}
