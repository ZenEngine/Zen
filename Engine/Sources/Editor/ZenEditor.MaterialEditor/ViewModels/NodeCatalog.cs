using System;
using System.Collections.Generic;
using ZenEditor.MaterialEditor.Model;
using ZenEditor.MaterialEditor.Model.Nodes;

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
            new NodeCatalogEntry("Scalar Parameter", () => new ScalarParameterNode()),
            new NodeCatalogEntry("Add", () => new AddNode()),
            new NodeCatalogEntry("Multiply", () => new MultiplyNode()),
        };
    }
}
