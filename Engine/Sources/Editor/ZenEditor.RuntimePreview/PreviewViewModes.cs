using System.Collections.Generic;
using System.Threading.Tasks;
using ZenEditor.Ipc;

namespace ZenEditor.RuntimePreview
{
    /// <summary>プレビュー viewport の表示モード(ランタイムの per-view ViewMode 値を運ぶ)。</summary>
    public sealed record PreviewViewMode(string Label, int Value)
    {
        public override string ToString() => Label;
    }

    /// <summary>
    /// プレビューセッション共通の viewport 表示モード(StaticMesh / MaterialInstance / Prefab の各窓が共有)。
    /// 値はランタイム ViewMode(RenderViewSettings.h)と一致させること。enum には Unlit(1)/Wireframe(6)も
    /// あるが未実装のため UI には出さない(実装時に追加)。
    /// ランタイムはセッション Open のたびに Lit へリセットするため、UI 側の初期選択も先頭(Lit)にする。
    /// </summary>
    public static class PreviewViewModes
    {
        public static IReadOnlyList<PreviewViewMode> Standard { get; } = new[]
        {
            new PreviewViewMode("Lit", 0),
            new PreviewViewMode("Base Color", 2),
            new PreviewViewMode("World Normal", 3),
            new PreviewViewMode("Roughness", 4),
            new PreviewViewMode("Metallic", 5),
        };

        /// <summary>この窓(sessionId)の viewport 表示モードを切り替える。</summary>
        public static Task SendViewModeAsync(RuntimeChannel channel, ulong sessionId, PreviewViewMode mode) =>
            channel.SendConsoleCommandAsync($"preview.viewmode {sessionId:x} {mode.Value}");

        /// <summary>この窓(sessionId)の HDR 環境マップ表示を切り替える(OFF = devsky)。</summary>
        public static Task SendEnvironmentAsync(RuntimeChannel channel, ulong sessionId, bool enabled) =>
            channel.SendConsoleCommandAsync($"preview.env {sessionId:x} {(enabled ? 1 : 0)}");
    }
}
