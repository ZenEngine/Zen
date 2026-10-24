using System;
using System.Collections.Generic;
using System.Linq;
using Xunit;
using ZenEditor.Core.Assets;
using ZenEditor.Core.Serialization;

namespace ZenEditor.Tests
{
    /// <summary>
    /// AssetSystemV2 N1: Dependency Visitor(型駆動の参照列挙 = ImportMap の元データ)。
    /// 手動申告なし・[ZField] メンバ面(=wire に載る面)だけを歩くことを検証する。
    /// </summary>
    public sealed class AssetDependencyVisitorTests
    {
        private sealed class MaterialLike
        {
            [ZnProperty] public AssetId Albedo { get; set; }
            [ZnProperty] public List<AssetId> Layers { get; set; } = new();
            [ZnProperty] public NodeLike? Node { get; set; }
            [ZnProperty] public List<NodeLike> Nodes { get; set; } = new();
            [ZnProperty] public string GuidLooking { get; set; } = string.Empty;
            [ZnProperty] public byte[] Blob { get; set; } = Array.Empty<byte>();
            [ZnProperty] public AssetId Unset { get; set; } // Empty は数えない
        }

        private sealed class NodeLike
        {
            [ZnProperty] public AssetId Texture { get; set; }
            [ZnProperty] public int X { get; set; }
        }

        [Fact]
        public void Visit_FindsTypedReferences_AsHard()
        {
            AssetId albedo = AssetId.New();
            AssetId layer = AssetId.New();
            AssetId nested = AssetId.New();
            AssetId inArray = AssetId.New();

            var asset = new MaterialLike
            {
                Albedo = albedo,
                Layers = { layer, albedo }, // 重複は 1 回
                Node = new NodeLike { Texture = nested },
                Nodes = { new NodeLike { Texture = inArray } },
                GuidLooking = AssetId.New().ToString(), // 文字列はヒューリスティクスで数えない
                Blob = new byte[] { 1, 2, 3 },
            };

            IReadOnlyList<AssetDependency> deps = AssetDependencyVisitor.Visit(asset);

            Assert.Equal(4, deps.Count);
            Assert.All(deps, d => Assert.Equal(AssetRefKind.Hard, d.Kind));
            Assert.Equal(new[] { albedo, layer, nested, inArray }.ToHashSet(),
                deps.Select(d => d.Id).ToHashSet());
        }

        [Fact]
        public void Visit_EmptyAsset_YieldsNothing()
        {
            Assert.Empty(AssetDependencyVisitor.Visit(new MaterialLike()));
        }

        private sealed class WithEditorOnly
        {
            [ZnProperty] public AssetId Runtime { get; set; }

            [ZnProperty(EditorOnly = true)] public AssetId PreviewOnly { get; set; }

            /// <summary>ネストの下も全部エディタ専用(印は伝播する)。</summary>
            [ZnProperty(EditorOnly = true)] public NodeLike? PreviewNode { get; set; }

            /// <summary>両方の面から到達できる Id は Hard が勝つ。</summary>
            [ZnProperty] public List<AssetId> AlsoRuntime { get; set; } = new();
        }

        [Fact]
        public void Visit_EditorOnlyProperty_YieldsEditorOnlyKind()
        {
            AssetId runtime = AssetId.New();
            AssetId preview = AssetId.New();
            AssetId nested = AssetId.New();

            var asset = new WithEditorOnly
            {
                Runtime = runtime,
                PreviewOnly = preview,
                PreviewNode = new NodeLike { Texture = nested },
            };

            IReadOnlyList<AssetDependency> deps = AssetDependencyVisitor.Visit(asset);

            Assert.Equal(AssetRefKind.Hard, deps.Single(d => d.Id == runtime).Kind);
            Assert.Equal(AssetRefKind.EditorOnly, deps.Single(d => d.Id == preview).Kind);
            Assert.Equal(AssetRefKind.EditorOnly, deps.Single(d => d.Id == nested).Kind);
        }

        [Fact]
        public void Visit_ReachableBothWays_PrefersHard()
        {
            AssetId shared = AssetId.New();

            // エディタ専用の面を先に歩いても、通常の面から到達できるなら Hard へ昇格する。
            var asset = new WithEditorOnly { PreviewOnly = shared, AlsoRuntime = { shared } };

            IReadOnlyList<AssetDependency> deps = AssetDependencyVisitor.Visit(asset);

            Assert.Equal(AssetRefKind.Hard, Assert.Single(deps).Kind);
        }
    }
}
