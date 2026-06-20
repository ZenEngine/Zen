using ZenEditor.UI;

namespace ZenEditor.App.Viewport
{
    /// <summary>
    /// ビューポート（埋め込みランタイム）の起動/停止を仲介する。
    /// 実体の <see cref="NativeAppHost"/> は <c>ViewportView</c> が生成して登録する。
    /// メニュー(Viewport → Launch/Stop)からはこのサービス経由で制御する。
    /// </summary>
    public sealed class ViewportService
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
                    _host.Exited -= RaiseStateChanged;
                }
                _host = value;
                if (_host != null)
                {
                    _host.StateChanged += RaiseStateChanged;
                    _host.Exited += RaiseStateChanged;
                }
                RaiseStateChanged();
            }
        }

        /// <summary>ランタイム(埋め込みプロセス)が接続中か。</summary>
        public bool IsRunning => _host?.IsEmbedded ?? false;

        /// <summary>接続状態が変化したとき。</summary>
        public event System.Action? StateChanged;

        private void RaiseStateChanged() => StateChanged?.Invoke();

        public string ExePath { get; set; } = string.Empty;

        public void Start()
        {
            if (Host != null)
            {
                Host.ExePath = ExePath;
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
    }
}
