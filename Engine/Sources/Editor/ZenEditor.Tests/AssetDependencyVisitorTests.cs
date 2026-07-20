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
    }
}
