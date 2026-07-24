using System;
using System.Threading.Tasks;
using ZenEditor.Core.Services;
using ZenEditor.Ipc;

namespace ZenEditor.App.Viewport
{
    /// <summary>
    /// 実行モード(Play)/編集モード(Stop)をエディタ側で司る。入口はシェルフの ▶/■(MainWindowViewModel)。
    /// 二世界 PIE(GameWorld/EditorWorld): Play で EditorWorld を複製した GameWorld を実行し、Stop で破棄する。
    /// **editor world は play 中に触られない**(実行は複製上)ため、Stop での巻き戻し(スナップショット再送)は不要。
    ///  - Play: ランタイム未起動なら起動し、接続確立時に `play` を送る。起動済みなら即送る(console `play`
    ///          → ランタイムの PlaySessionSubsystem → EngineLoop::EnterPlay)。
    ///  - Stop: `stop`(→ ExitPlay=GameWorld 破棄・編集世界へ戻る)。
    ///  - 接続時(Play 起因でない): `script.stop` を送って編集モードから始める(standalone は既定 play のため
    ///          editor world のスクリプトを凍結する。世界切替ではなく素の play-mode 落とし)。
    /// edit 中もスクリプトのアタッチ/プロパティ適用は生きる(Inspector は動く)。止まるのは OnUpdate 系のみ。
    /// </summary>
    public sealed class PlayModeService
    {
        private readonly RuntimeChannel _channel;
        private readonly ViewportService _viewport;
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
            IToastService toasts)
        {
            _channel = channel;
            _viewport = viewport;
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
            if (play)
            {
                _ = SendPlayAsync(play: true, quiet: false); // Play 起因の起動 → 接続確立で実行モードへ
            }
            else
            {
                // 接続時は編集モードから始める(standalone ランタイムは既定 play=editor world のスクリプトが
                // 走っているため凍結する)。毎回の定常動作なのでトーストしない。
                _ = SendConsoleQuietAsync("script.stop");
            }
        }

        public async Task PlayAsync()
        {
            if (!_viewport.IsRunning)
            {
                _playOnConnect = true;
                _viewport.Start(); // 接続確立時(RuntimeConnected)に `play` が送られる
                return;
            }
            await SendPlayAsync(play: true, quiet: false);
        }

        public async Task StopAsync()
        {
            _playOnConnect = false;
            if (!_viewport.IsRunning)
            {
                return;
            }
            await SendPlayAsync(play: false, quiet: false);
        }

        private async Task SendPlayAsync(bool play, bool quiet)
        {
            try
            {
                // 二世界 PIE: `play`/`stop` は PlaySessionSubsystem が受け、EngineLoop が GameWorld を
                // 生成/複製/破棄する(スクリプトも editor→game のクローンへ移送=interop v7)。editor world は
                // play 中不変なので、Stop 後の巻き戻し(スナップショット再送)は不要。
                await _channel.SendConsoleCommandAsync(play ? "play" : "stop");
                if (IsPlaying != play)
                {
                    IsPlaying = play;
                    Changed?.Invoke();
                }
                if (!quiet)
                {
                    _toasts.Show(new Toast
                    {
                        Message = play ? "実行モードに入りました(Play)" : "編集モードに戻りました(Stop)",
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

        private async Task SendConsoleQuietAsync(string command)
        {
            try
            {
                await _channel.SendConsoleCommandAsync(command);
            }
            catch
            {
                // 接続直後の定常操作(edit 落とし)。失敗はトーストせず握り潰す(次の操作で回復する)。
            }
        }
    }
}
