using System;
using System.Threading.Tasks;
using Avalonia.Threading;
using ZenEditor.Core.Services;
using ZenEditor.Core.Sync;
using ZenEditor.Ipc;

namespace ZenEditor.App.Viewport
{
    /// <summary>
    /// スクリプトのプレイモード(play/edit)をエディタ側で司る。入口はシェルフの ▶/■(MainWindowViewModel)。
    ///  - Play: ランタイム未起動なら起動し、接続確立時に script.play を送る。起動済みなら即送る。
    ///  - Stop: script.stop の後にレベルをフルスナップショット再送=スクリプトが動かした transform も
    ///          編集時状態(エディタ文書=真実)へ巻き戻す。ランタイムプロセスは止めない
    ///          (プロセスの起動/停止は Viewport メニューの Launch/Stop Runtime)。
    ///  - 接続時: Play 起因の起動でなければ script.stop を送って edit mode から始める
    ///           (スタンドアロン起動のランタイムは常時 play のまま)。
    /// edit 中もスクリプトのアタッチ/プロパティ適用は生きる(Inspector は動く)。止まるのは OnUpdate 系のみ。
    /// </summary>
    public sealed class PlayModeService
    {
        private readonly RuntimeChannel _channel;
        private readonly ViewportService _viewport;
        private readonly SceneSyncService _sync;
        private readonly IToastService _toasts;

        /// <summary>Play 起因でランタイムを起動した印。接続確立時に一度だけ消費する。</summary>
        private bool _playOnConnect;

        /// <summary>エディタが把握しているプレイ状態(ランタイム側の真実の写し)。</summary>
        public bool IsPlaying { get; private set; }

        /// <summary><see cref="IsPlaying"/> が変化したとき。非 UI スレッドから届き得る。</summary>
        public event Action? Changed;

        public PlayModeService(
            RuntimeChannel channel,
            ViewportService viewport,
            SceneSyncService sync,
            IToastService toasts)
        {
            _channel = channel;
            _viewport = viewport;
            _sync = sync;
            _toasts = toasts;
            _channel.RuntimeConnected += OnRuntimeConnected;
            _viewport.StateChanged += () =>
            {
                if (!_viewport.IsRunning && IsPlaying)
                {
                    IsPlaying = false;
                    Changed?.Invoke();
                }
            };
        }

        private void OnRuntimeConnected()
        {
            bool play = _playOnConnect;
            _playOnConnect = false;
            // 接続直後の edit 落としは毎回の定常動作なのでトーストしない。Play 起因の起動は通常どおり通知。
            _ = SendAsync(play, quiet: !play);
        }

        public async Task PlayAsync()
        {
            if (!_viewport.IsRunning)
            {
                _playOnConnect = true;
                _viewport.Start(); // 接続確立時(RuntimeConnected)に script.play が送られる
                return;
            }
            await SendAsync(play: true, quiet: false);
        }

        public async Task StopAsync()
        {
            _playOnConnect = false;
            if (!_viewport.IsRunning)
            {
                return;
            }
            await SendAsync(play: false, quiet: false);
        }

        private async Task SendAsync(bool play, bool quiet)
        {
            try
            {
                await _channel.SendConsoleCommandAsync(play ? "script.play" : "script.stop");
                if (IsPlaying != play)
                {
                    IsPlaying = play;
                    Changed?.Invoke();
                }
                if (!play)
                {
                    // 同じ TCP ストリームで stop → スナップショットの順に届く(ランタイムの FrameBegin
                    // ポンプが順番に適用)ため、遅延待ちなしで巻き戻せる。
                    Dispatcher.UIThread.Post(_sync.ResendSnapshot);
                }
                if (!quiet)
                {
                    _toasts.Show(new Toast
                    {
                        Message = play ? "スクリプト実行を開始しました(Play)" : "スクリプトを停止し、レベルを巻き戻しました(Stop)",
                        Severity = ToastSeverity.Info,
                    });
                }
            }
            catch (Exception ex)
            {
                if (!quiet)
                {
                    _toasts.Show(new Toast
                    {
                        Message = $"ランタイムへ送信できませんでした(未接続?): {ex.Message}",
                        Severity = ToastSeverity.Error,
                    });
                }
            }
        }
    }
}
