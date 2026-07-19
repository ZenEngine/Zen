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
            [ZField(1)] public AssetId Albedo { get; set; }
            [ZField(2)] public List<AssetId> Layers { get; set; } = new();
            [ZField(3)] public NodeLike? Node { get; set; }
            [ZField(4)] public List<NodeLike> Nodes { get; set; } = new();
            [ZField(5)] public string GuidLooking { get; set; } = string.Empty;
            [ZField(6)] public byte[] Blob { get; set; } = Array.Empty<byte>();
            [ZField(7)] public AssetId Unset { get; set; } // Empty は数えない
        }

        private sealed class NodeLike
        {
            [ZField(1)] public AssetId Texture { get; set; }
            [ZField(2)] public int X { get; set; }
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
    }
}
