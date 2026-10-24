using System;
using System.Collections.Generic;
using ZenEditor.Placement.Model;

namespace ZenEditor.PlacementEditor.ViewModels
{
    /// <summary>ノード種類ごとの表示情報(名前・入力ピン名・パラメータ名・既定値)。意味は <see cref="PlacementNodeKind"/> の注記。</summary>
    public sealed record PlacementNodeSpec(PlacementNodeKind Kind, string DisplayName, string[] InputNames, string[] ParameterNames,
        float[] DefaultParameters, bool HasCurve = false, bool HasLayerParameter = false)
    {
        public bool HasOutput => Kind != PlacementNodeKind.Output;
    }

    /// <summary>配置グラフのノード語彙(§5.3)。追加パレット/ピン/パラメータ側パネルはここを読む。</summary>
    public static class PlacementNodeCatalog
    {
        private static readonly string[] None = Array.Empty<string>();
        private static readonly float[] NoParams = Array.Empty<float>();

        public static readonly IReadOnlyList<PlacementNodeSpec> Specs = new[]
        {
            new PlacementNodeSpec(PlacementNodeKind.WorldData, "World Data", None, new[] { "Layer" }, new[] { (float)Reference.Slope }, HasLayerParameter: true),
            new PlacementNodeSpec(PlacementNodeKind.Distance, "Distance", None, new[] { "Layer" }, new[] { (float)Reference.DistanceWater }, HasLayerParameter: true),
            new PlacementNodeSpec(PlacementNodeKind.ParentDistance, "Parent Distance", None, None, NoParams),
            new PlacementNodeSpec(PlacementNodeKind.BiomeWeight, "Biome Weight", None, None, NoParams),
            new PlacementNodeSpec(PlacementNodeKind.Const, "Constant", None, new[] { "Value" }, new[] { 1.0f }),
            new PlacementNodeSpec(PlacementNodeKind.Noise, "Noise", None, new[] { "Frequency (1/m)", "Seed" }, new[] { 0.05f, 0.0f }),
            new PlacementNodeSpec(PlacementNodeKind.Range, "Range", new[] { "In" }, new[] { "Lo", "Hi", "Falloff" }, new[] { 0.0f, 1.0f, 0.1f }),
            new PlacementNodeSpec(PlacementNodeKind.Curve, "Curve", new[] { "In" }, None, NoParams, HasCurve: true),
            new PlacementNodeSpec(PlacementNodeKind.Remap, "Remap", new[] { "In" }, new[] { "In Lo", "In Hi", "Out Lo", "Out Hi" }, new[] { 0.0f, 1.0f, 0.0f, 1.0f }),
            new PlacementNodeSpec(PlacementNodeKind.Smoothstep, "Smoothstep", new[] { "In" }, new[] { "Edge 0", "Edge 1" }, new[] { 0.0f, 1.0f }),
            new PlacementNodeSpec(PlacementNodeKind.Threshold, "Threshold", new[] { "In" }, new[] { "Threshold" }, new[] { 0.5f }),
            new PlacementNodeSpec(PlacementNodeKind.Invert, "Invert", new[] { "In" }, None, NoParams),
            new PlacementNodeSpec(PlacementNodeKind.Multiply, "Multiply", new[] { "A", "B" }, None, NoParams),
            new PlacementNodeSpec(PlacementNodeKind.Add, "Add", new[] { "A", "B" }, None, NoParams),
            new PlacementNodeSpec(PlacementNodeKind.Max, "Max", new[] { "A", "B" }, None, NoParams),
            new PlacementNodeSpec(PlacementNodeKind.Min, "Min", new[] { "A", "B" }, None, NoParams),
            new PlacementNodeSpec(PlacementNodeKind.Lerp, "Lerp", new[] { "A", "B", "T" }, None, NoParams),
            new PlacementNodeSpec(PlacementNodeKind.Output, "Output", new[] { "Viability" }, None, NoParams),
        };

        private static readonly Dictionary<PlacementNodeKind, PlacementNodeSpec> ByKind = Build();

        private static Dictionary<PlacementNodeKind, PlacementNodeSpec> Build()
        {
            var map = new Dictionary<PlacementNodeKind, PlacementNodeSpec>();
            foreach (PlacementNodeSpec spec in Specs) map[spec.Kind] = spec;
            return map;
        }

        public static PlacementNodeSpec Of(PlacementNodeKind kind) => ByKind[kind];

        /// <summary>種類の新規ノード(既定パラメータ入り)。</summary>
        public static PlacementGraphNode Create(PlacementNodeKind kind, double x, double y)
        {
            PlacementNodeSpec spec = Of(kind);
            var node = new PlacementGraphNode { Kind = kind, EditorX = x, EditorY = y };
            node.Parameters.AddRange(spec.DefaultParameters);
            if (spec.HasCurve)
            {
                node.CurvePoints.AddRange(new[] { 0.0f, 0.0f, 1.0f, 1.0f });
            }
            return node;
        }

        // 既定層 index(PlacementWorldDataLayer の値)。
        private static class Reference
        {
            public const int Slope = (int)Placement.Reference.PlacementWorldDataLayer.Slope;
            public const int DistanceWater = (int)Placement.Reference.PlacementWorldDataLayer.DistanceWater;
        }
    }
}
