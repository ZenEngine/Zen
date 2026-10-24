using System.Collections.Generic;

namespace ZenEditor.UiLayoutEditor.ViewModels
{
    /// <summary>プレビューの決めた解像度(論理 px)。</summary>
    public sealed record UiPreviewResolution(string Name, uint Width, uint Height)
    {
        public static IReadOnlyList<UiPreviewResolution> Presets { get; } =
        [
            new("1920 x 1080 (16:9)", 1920, 1080),
            new("1280 x 720 (16:9)", 1280, 720),
            new("2560 x 1440 (16:9)", 2560, 1440),
            new("3840 x 2160 (16:9)", 3840, 2160),
            new("2340 x 1080 (19.5:9)", 2340, 1080),
            new("1280 x 800 (16:10)", 1280, 800),
            new("1080 x 1920 (Portrait)", 1080, 1920),
        ];

        public override string ToString() => Name;
    }
}
