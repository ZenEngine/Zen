using System;
using System.Collections.Generic;
using System.Threading.Tasks;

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
    /// あるが Wireframe はプレビューでは未検証のため UI には出さない(実装時に追加)。
    /// ランタイムはセッション Open のたびに Lit へリセットするため、UI 側の初期選択も先頭(Lit)にする。
    /// 送信は <see cref="IPreviewCommands"/>(トランスポート非公開)で行う。
    /// </summary>
    public static class PreviewViewModes
    {
        public static IReadOnlyList<PreviewViewMode> Standard { get; } = new[]
        {
            new PreviewViewMode("Lit", 0),
            new PreviewViewMode("Unlit", 1),
            new PreviewViewMode("Base Color", 2),
            new PreviewViewMode("World Normal", 3),
            new PreviewViewMode("Roughness", 4),
            new PreviewViewMode("Metallic", 5),
        };

    }
}
