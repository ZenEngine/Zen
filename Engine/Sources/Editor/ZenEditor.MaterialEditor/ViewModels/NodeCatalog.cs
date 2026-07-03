using System;
using System.Collections.Generic;
using ZenEditor.Material.Model;
using ZenEditor.Material.Model.Nodes;

namespace ZenEditor.MaterialEditor.ViewModels
{
    /// <summary>パレット(右クリックの追加メニュー)に出す 1 項目。</summary>
    public sealed class NodeCatalogEntry
    {
        public NodeCatalogEntry(string displayName, Func<MaterialNode> create)
        {
            DisplayName = displayName;
            Create = create;
        }

        public string DisplayName { get; }
        public Func<MaterialNode> Create { get; }
    }

    /// <summary>追加可能なノード型の一覧。新ノードを足すときはここに 1 行追加するだけ。</summary>
    public static class NodeCatalog
    {
        public static IReadOnlyList<NodeCatalogEntry> Entries { get; } = new[]
        {
            new NodeCatalogEntry("Constant", () => new ConstantNode()),
            new NodeCatalogEntry("Vector2", () => new Vector2Node()),
            new NodeCatalogEntry("Vector3", () => new Vector3Node()),
            new NodeCatalogEntry("Vector4", () => new Vector4Node()),
            new NodeCatalogEntry("Scalar Parameter", () => new ScalarParameterNode()),
            new NodeCatalogEntry("Texture Coordinate", () => new TextureCoordinateNode()),
            new NodeCatalogEntry("Texture Sample", () => new TextureSampleNode()),
            new NodeCatalogEntry("Add", () => new AddNode()),
            new NodeCatalogEntry("Subtract", () => new SubtractNode()),
            new NodeCatalogEntry("Multiply", () => new MultiplyNode()),
            new NodeCatalogEntry("Divide", () => new DivideNode()),
            new NodeCatalogEntry("One Minus", () => new OneMinusNode()),
            new NodeCatalogEntry("Power", () => new PowerNode()),
            new NodeCatalogEntry("Min", () => new MinNode()),
            new NodeCatalogEntry("Max", () => new MaxNode()),
            new NodeCatalogEntry("Clamp", () => new ClampNode()),
            new NodeCatalogEntry("Saturate", () => new SaturateNode()),
            new NodeCatalogEntry("Lerp", () => new LerpNode()),
            new NodeCatalogEntry("Dot", () => new DotNode()),
            new NodeCatalogEntry("Normalize", () => new NormalizeNode()),
            new NodeCatalogEntry("Abs", () => new AbsNode()),
            new NodeCatalogEntry("Frac", () => new FracNode()),
            new NodeCatalogEntry("Sin", () => new SinNode()),
            new NodeCatalogEntry("Cos", () => new CosNode()),
            new NodeCatalogEntry("Reroute", () => new RerouteNode()),
            new NodeCatalogEntry("Comment", () => new CommentNode()),
        };
    }
}
