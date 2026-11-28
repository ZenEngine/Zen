using System;
using Xunit;
using ZenEditor.Core.Assets;
using ZenEditor.Material.Compiler;
using ZenEditor.Material.Model;

namespace ZenEditor.Tests
{
    /// <summary>
    /// テクスチャを読む UV の出どころ(<see cref="MaterialTextureUvSet"/>)。product の <c>uvSetMask</c> へ入り、テクスチャストリーミングの
    /// 見積もりがメッシュの UV0 / UV1 のどちらの密度を使うかを決める(VideoMemoryBudget.md §8.5)。
    /// </summary>
    public sealed class MaterialTextureUvSetTests
    {
        private static MaterialExpr Scaled(MaterialExpr uv) =>
            new BinaryExpr(BinaryOp.Multiply, uv, new ConstantExpr(4.0f), MaterialValueType.Float2);

        [Fact]
        public void TexCoordIndexSelectsTheBit()
        {
            Assert.Equal(MaterialTextureUvSet.Uv0, MaterialTextureUvSet.Analyze(new TexCoordExpr { Index = 0 }));
            Assert.Equal(MaterialTextureUvSet.Uv1, MaterialTextureUvSet.Analyze(new TexCoordExpr { Index = 1 }));
        }

        [Fact]
        public void ArithmeticOnTheUvKeepsItsSource()
        {
            Assert.Equal(MaterialTextureUvSet.Uv0, MaterialTextureUvSet.Analyze(Scaled(new TexCoordExpr { Index = 0 })));
            Assert.Equal(MaterialTextureUvSet.Uv1,
                MaterialTextureUvSet.Analyze(new SwizzleExpr(Scaled(new TexCoordExpr { Index = 1 }), "xy", MaterialValueType.Float2)));
        }

        [Fact]
        public void BothUvSetsSetBothBits()
        {
            var mixed = new BinaryExpr(BinaryOp.Add, new TexCoordExpr { Index = 0 }, new TexCoordExpr { Index = 1 }, MaterialValueType.Float2);
            Assert.Equal((byte)(MaterialTextureUvSet.Uv0 | MaterialTextureUvSet.Uv1), MaterialTextureUvSet.Analyze(mixed));
        }

        [Fact]
        public void CoordinatesNotFromAMeshUvAreOther()
        {
            Assert.Equal(MaterialTextureUvSet.Other,
                MaterialTextureUvSet.Analyze(new SwizzleExpr(new WorldPositionExpr(), "xz", MaterialValueType.Float2)));
            // メッシュの UV に足すだけなら、出どころはメッシュの UV(密度が分かる)。
            var offset = new BinaryExpr(BinaryOp.Add, new TexCoordExpr { Index = 0 },
                new SwizzleExpr(new WorldPositionExpr(), "xz", MaterialValueType.Float2), MaterialValueType.Float2);
            Assert.Equal(MaterialTextureUvSet.Uv0, MaterialTextureUvSet.Analyze(offset));
        }

        [Fact]
        public void UvDistortedByAnotherTextureCountsThatTexturesUv()
        {
            var distortion = new SwizzleExpr(
                new TextureSampleExpr(Guid.NewGuid(), "Distort", AssetId.New(), new TexCoordExpr { Index = 1 }), "rg", MaterialValueType.Float2);
            var uv = new BinaryExpr(BinaryOp.Add, new TexCoordExpr { Index = 0 }, distortion, MaterialValueType.Float2);
            Assert.Equal((byte)(MaterialTextureUvSet.Uv0 | MaterialTextureUvSet.Uv1), MaterialTextureUvSet.Analyze(uv));
        }
    }
}
