using System.Collections.Generic;
using System.Text.Json.Serialization;

namespace ZenEditor.Operations.Contracts
{
    /// <summary>
    /// <c>zen viewport screenshot [--out path] [--max-width W] [--max-height H]</c> —
    /// メインビューポート(シーンカラー、UI なし)を PNG で取得する。ランタイム側で 1080p 以内にダウンスケールして
    /// エンコードし、EditorLink(16MiB 上限)で返す。MCP では image content としても返る。
    /// </summary>
    [Operation("viewport.screenshot", Description = "Capture the main scene viewport as PNG (saved under <Project>/Saved/ScreenShots unless --out is given)",
        Target = OperationTarget.Editor, ReadOnly = true, Affinity = ThreadAffinity.Any, TimeoutSeconds = 20)]
    public sealed record ViewportScreenshotRequest : IOperationRequest<ViewportScreenshotResponse>
    {
        [Option("out", Description = "Output PNG path (default: <Project>/Saved/ScreenShots/<timestamp>.png)")]
        public string? Out { get; init; }

        [Option("view", Description = "Viewport to capture: 0 = main (default), 1..3 = scene panes (see `zen viewport list`)")]
        public long View { get; init; }

        [Option("preview", Description = "Capture an asset preview window instead (its session id, e.g. from `zen effect preview-status`)")]
        public long? Preview { get; init; }

        [Option("max-width", Description = "Downscale so width <= this (default 1920, max 1920)")]
        public int MaxWidth { get; init; } = 1920;

        [Option("max-height", Description = "Downscale so height <= this (default 1080, max 1080)")]
        public int MaxHeight { get; init; } = 1080;
    }

    public sealed record ViewportScreenshotResponse(long View, string Path, int Width, int Height, long Bytes) : IHasSummary, IHasImage
    {
        public string Summary => $"Screenshot view={View} {Width}x{Height} ({Bytes} bytes) -> {Path}";

        [JsonIgnore] public byte[]? ImageBytes { get; init; }

        [JsonIgnore] public string? ImagePath => Path;

        [JsonIgnore] public string ImageMimeType => "image/png";
    }

    /// <summary><c>zen viewport list</c> — キャプチャ対象になるビューポート(メイン + シーンペイン)と現在の表示状態。</summary>
    [Operation("viewport.list", Description = "List capturable viewports (main + scene panes) and their current settings",
        Target = OperationTarget.Editor, ReadOnly = true, Affinity = ThreadAffinity.Main, TimeoutSeconds = 10)]
    public sealed record ViewportListRequest : IOperationRequest<ViewportListResponse>;

    public sealed record ViewportDto(long View, string Name, bool Visible, int ViewMode, int AxisView, bool ShowGrid);

    public sealed record ViewportListResponse(bool Split, long MaximizedView, IReadOnlyList<ViewportDto> Viewports) : IHasSummary
    {
        public string Summary
        {
            get
            {
                var lines = new List<string> { $"split={Split} maximized={(MaximizedView < 0 ? "none" : MaximizedView.ToString())}" };
                foreach (ViewportDto v in Viewports)
                {
                    lines.Add($"{(v.Visible ? "[x]" : "[ ]")} view={v.View} {v.Name} viewMode={v.ViewMode} axisView={v.AxisView} grid={v.ShowGrid}");
                }
                return string.Join(System.Environment.NewLine, lines);
            }
        }
    }

    /// <summary><c>zen viewport split --on|--off</c> — 4 分割の ON/OFF(OFF で追加ペイン窓は閉じる)。</summary>
    [Operation("viewport.split", Description = "Enable or disable the 2x2 viewport split (scene panes 1..3)",
        Target = OperationTarget.Editor, ReadOnly = false, Affinity = ThreadAffinity.Main, TimeoutSeconds = 10)]
    public sealed record ViewportSplitRequest : IOperationRequest<ViewportSplitResponse>
    {
        [Option("on", Description = "Enable the split")] public bool On { get; init; }
        [Option("off", Description = "Disable the split")] public bool Off { get; init; }
    }

    public sealed record ViewportSplitResponse(bool Split) : IHasSummary
    {
        public string Summary => Split ? "Viewport split: on (panes 1..3)" : "Viewport split: off";
    }
}
