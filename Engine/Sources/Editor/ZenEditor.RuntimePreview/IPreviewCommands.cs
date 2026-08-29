using System;
using System.Threading.Tasks;
using ZenEditor.Ipc;

namespace ZenEditor.RuntimePreview
{
    /// <summary>
    /// プレビューセッション(1 窓 = 1 sessionId)へ送る viewport 操作。機能エディタ(MaterialInstance / Prefab /
    /// StaticMesh ビューア)はこの契約だけを見る —— トランスポート(<c>ZenEditor.Ipc.RuntimeChannel</c>)は
    /// RuntimePreview の内側に閉じ、機能モジュールの csproj/公開 API に IPC 型が現れないようにする。
    /// </summary>
    public interface IPreviewCommands
    {
        /// <summary>この窓(sessionId)の viewport 表示モードを切り替える。</summary>
        Task SetViewModeAsync(ulong sessionId, PreviewViewMode mode);

        /// <summary>HDR 環境マップ表示を切り替える(OFF = devsky)。</summary>
        Task SetEnvironmentAsync(ulong sessionId, bool enabled);

        /// <summary>環境の向き(Y 軸回転・度)。IBL と背景の両方に効く(ランタイムが IBL を焼き直す)。</summary>
        Task SetEnvironmentRotationAsync(ulong sessionId, double degrees);

        /// <summary>環境の強度(輝度スケール。1 = 等倍)。</summary>
        Task SetEnvironmentIntensityAsync(ulong sessionId, double intensity);

        /// <summary>環境を背景に描くか(OFF = IBL のみ+チェッカー背景)。</summary>
        Task SetEnvironmentBackgroundAsync(ulong sessionId, bool visible);

        /// <summary>背景のぼかし(mip 段。0 = 鮮明)。</summary>
        Task SetEnvironmentBlurAsync(ulong sessionId, double mip);
    }

    /// <summary><see cref="IPreviewCommands"/> のランタイム実装。コンソールコマンド文字列への変換はここに一本化する。</summary>
    internal sealed class RuntimePreviewCommands : IPreviewCommands
    {
        private readonly RuntimeChannel _channel;

        public RuntimePreviewCommands(RuntimeChannel channel) => _channel = channel;

        public Task SetViewModeAsync(ulong sessionId, PreviewViewMode mode) =>
            _channel.SendConsoleCommandAsync($"preview.viewmode {sessionId:x} {mode.Value}");

        public Task SetEnvironmentAsync(ulong sessionId, bool enabled) =>
            _channel.SendConsoleCommandAsync($"preview.env {sessionId:x} {(enabled ? 1 : 0)}");

        public Task SetEnvironmentRotationAsync(ulong sessionId, double degrees) =>
            _channel.SendConsoleCommandAsync(FormattableString.Invariant($"preview.envrot {sessionId:x} {degrees:0.###}"));

        public Task SetEnvironmentIntensityAsync(ulong sessionId, double intensity) =>
            _channel.SendConsoleCommandAsync(FormattableString.Invariant($"preview.envintensity {sessionId:x} {intensity:0.###}"));

        public Task SetEnvironmentBackgroundAsync(ulong sessionId, bool visible) =>
            _channel.SendConsoleCommandAsync($"preview.envbg {sessionId:x} {(visible ? 1 : 0)}");

        public Task SetEnvironmentBlurAsync(ulong sessionId, double mip) =>
            _channel.SendConsoleCommandAsync(FormattableString.Invariant($"preview.envblur {sessionId:x} {mip:0.###}"));
    }
}
