using System;
using ZenEditor.Mathematics;
using Xunit;
using ZenEditor.Material.Compiler;
using ZenEditor.Material.Model;

namespace ZenEditor.Tests
{
    /// <summary>
    /// テクスチャを読む UV の倍率(<see cref="MaterialTextureUvScale"/>)。product の <c>uvScale</c> / <c>uvScaleParamOffset</c> へ入り、
    /// テクスチャストリーミングの見積もりがメッシュの UV 密度に掛ける(VideoMemoryBudget.md §8.5)。
    /// </summary>
    public sealed class MaterialTextureUvScaleTests
    {
        private static readonly Guid TilingId = Guid.Parse("11111111-2222-3333-4444-555555555555");
        private static MaterialExpr Uv0 => new TexCoordExpr { Index = 0 };
        private static MaterialExpr Mul(MaterialExpr a, MaterialExpr b) => new BinaryExpr(BinaryOp.Multiply, a, b, MaterialValueType.Float2);
        private static MaterialExpr Div(MaterialExpr a, MaterialExpr b) => new BinaryExpr(BinaryOp.Divide, a, b, MaterialValueType.Float2);
        private static MaterialExpr Add(MaterialExpr a, MaterialExpr b) => new BinaryExpr(BinaryOp.Add, a, b, MaterialValueType.Float2);
        private static ParamExpr Tiling(float value) => new(TilingId, "Tiling", MaterialValueType.Float1, value);

        [Fact]
        public void PlainUvHasNoScale()
        {
            Assert.Equal(MaterialTextureUvScale.Result.One, MaterialTextureUvScale.Analyze(Uv0));
        }

        [Fact]
        public void ConstantsMultiplyAndDivideTheScale()
        {
            Assert.Equal(4.0f, MaterialTextureUvScale.Analyze(Mul(Uv0, new ConstantExpr(4.0f))).Effective);
            Assert.Equal(4.0f, MaterialTextureUvScale.Analyze(Mul(new ConstantExpr(-4.0f), Uv0)).Effective); // 向きは関係ない
            Assert.Equal(0.5f, MaterialTextureUvScale.Analyze(Div(Uv0, new ConstantExpr(2.0f))).Effective);
            Assert.Equal(8.0f, MaterialTextureUvScale.Analyze(Mul(Mul(Uv0, new ConstantExpr(4.0f)), new ConstantExpr(2.0f))).Effective);
        }

        [Fact]
        public void OffsetsDoNotChangeTheScale()
        {
            // スクロール(時刻)・歪み(別のテクスチャ)を足しても倍率は同じ。
            var scrolled = Add(Mul(Uv0, new ConstantExpr(4.0f)), new TimeExpr());
            Assert.Equal(4.0f, MaterialTextureUvScale.Analyze(scrolled).Effective);
        }

        [Fact]
        public void ScalarParameterIsKeptByIdentitySoInstancesFollow()
        {
            MaterialTextureUvScale.Result scale = MaterialTextureUvScale.Analyze(Mul(Mul(Uv0, Tiling(3.0f)), new ConstantExpr(2.0f)));
            Assert.Equal(TilingId, scale.Parameter);
            Assert.Equal(2.0f, scale.Constant);   // 定数の部分だけ。パラメータの値は product のブロックから読む
            Assert.Equal(6.0f, scale.Effective);
            // 型変換(float → float2)越しでも同じパラメータ。
            var converted = Mul(Uv0, new ConvertExpr(Tiling(3.0f), MaterialValueType.Float2));
            Assert.Equal(TilingId, MaterialTextureUvScale.Analyze(converted).Parameter);
        }

        [Fact]
        public void ParametersThatCannotBeFollowedGiveNoScale()
        {
            // 位置で持てないパラメータは定数へ畳まない(インスタンスが値を下げると粗い側へずれる)= 倍率なし。
            // ベクタ(成分ごとに倍率が違いうる。異方性フィルタでは小さい側の成分が mip を決める)。
            var vector = new ParamExpr(Guid.NewGuid(), "Tiling2", MaterialValueType.Float2, new Vector4(2.0f, 5.0f, 0.0f, 0.0f));
            Assert.Equal(MaterialTextureUvScale.Result.One, MaterialTextureUvScale.Analyze(Mul(Uv0, vector)));
            // 4 成分のパラメータから一部を取り出して掛ける(使っていない成分の値に引きずられない)。
            var color = new ParamExpr(Guid.NewGuid(), "Tiling4", MaterialValueType.Float4, new Vector4(0.5f, 0.5f, 20.0f, 1.0f));
            var masked = new SwizzleExpr(color, "rg", MaterialValueType.Float2);
            Assert.Equal(MaterialTextureUvScale.Result.One, MaterialTextureUvScale.Analyze(Mul(Uv0, masked)));
            // 割り算・2 つ目のパラメータ・積の中のパラメータ。
            Assert.Equal(MaterialTextureUvScale.Result.One, MaterialTextureUvScale.Analyze(Div(Uv0, Tiling(4.0f))));
            var second = new ParamExpr(Guid.NewGuid(), "Other", MaterialValueType.Float1, 2.0f);
            Assert.Equal(MaterialTextureUvScale.Result.One, MaterialTextureUvScale.Analyze(Mul(Mul(Uv0, Tiling(3.0f)), second)));
            var inner = new BinaryExpr(BinaryOp.Multiply, Tiling(3.0f), new ConstantExpr(2.0f), MaterialValueType.Float1);
            Assert.Equal(MaterialTextureUvScale.Result.One, MaterialTextureUvScale.Analyze(Mul(Uv0, inner)));
        }

        [Fact]
        public void SumsOfTwoUvTermsGiveNoScale()
        {
            // UV×4 − UV×3 は 1 倍(どちらの倍率でもない)。中身を知らない UV の式を足したときも分からない。
            var difference = new BinaryExpr(BinaryOp.Subtract, Mul(Uv0, new ConstantExpr(4.0f)), Mul(Uv0, new ConstantExpr(3.0f)), MaterialValueType.Float2);
            Assert.Equal(MaterialTextureUvScale.Result.One, MaterialTextureUvScale.Analyze(difference));
            var wrapped = new CallExpr("frac", new MaterialExpr[] { Mul(Uv0, new ConstantExpr(0.25f)) }, MaterialValueType.Float2);
            Assert.Equal(MaterialTextureUvScale.Result.One, MaterialTextureUvScale.Analyze(Add(Mul(Uv0, new ConstantExpr(4.0f)), wrapped)));
        }

        [Fact]
        public void CombineWithAParameterDoesNotPickASideAtCompileTime()
        {
            // 片方がパラメータの倍率: インスタンスが値を下げるとどちらが小さいかが変わる → 定数の側と 1 の小さい方。
            MaterialTextureUvScale.Result byParameter = MaterialTextureUvScale.Analyze(Mul(Uv0, Tiling(3.0f)));
            MaterialTextureUvScale.Result two = MaterialTextureUvScale.Analyze(Mul(Uv0, new ConstantExpr(2.0f)));
            MaterialTextureUvScale.Result half = MaterialTextureUvScale.Analyze(Mul(Uv0, new ConstantExpr(0.5f)));
            Assert.Equal(MaterialTextureUvScale.Result.One, MaterialTextureUvScale.Combine(byParameter, two));
            Assert.Equal(MaterialTextureUvScale.Result.One, MaterialTextureUvScale.Combine(two, byParameter));
            Assert.Equal(Guid.Empty, MaterialTextureUvScale.Combine(byParameter, half).Parameter);
            Assert.Equal(0.5f, MaterialTextureUvScale.Combine(byParameter, half).Effective);
            // 同じパラメータ・同じ定数ならそのまま(インスタンスに追従する)。
            Assert.Equal(TilingId, MaterialTextureUvScale.Combine(byParameter, byParameter).Parameter);
        }

        [Fact]
        public void UnknownShapesFallBackToNoScale()
        {
            // 関数・UV 同士の積・係数が 0・足し算の係数は分からない = 倍率なし(細かい側)。
            Assert.Equal(MaterialTextureUvScale.Result.One,
                MaterialTextureUvScale.Analyze(new CallExpr("frac", new MaterialExpr[] { Mul(Uv0, new ConstantExpr(4.0f)) }, MaterialValueType.Float2)));
            Assert.Equal(MaterialTextureUvScale.Result.One, MaterialTextureUvScale.Analyze(Mul(Uv0, Uv0)));
            Assert.Equal(MaterialTextureUvScale.Result.One, MaterialTextureUvScale.Analyze(Mul(Uv0, new ConstantExpr(0.0f))));
            var sumFactor = new BinaryExpr(BinaryOp.Add, new ConstantExpr(1.0f), Tiling(3.0f), MaterialValueType.Float1);
            Assert.Equal(MaterialTextureUvScale.Result.One, MaterialTextureUvScale.Analyze(Mul(Uv0, sumFactor)));
            Assert.Equal(MaterialTextureUvScale.Result.One, MaterialTextureUvScale.Analyze(new WorldPositionExpr()));
        }

        [Fact]
        public void CombineKeepsTheSmallerScale()
        {
            MaterialTextureUvScale.Result four = MaterialTextureUvScale.Analyze(Mul(Uv0, new ConstantExpr(4.0f)));
            MaterialTextureUvScale.Result one = MaterialTextureUvScale.Analyze(Uv0);
            Assert.Equal(1.0f, MaterialTextureUvScale.Combine(four, one).Effective);
            Assert.Equal(1.0f, MaterialTextureUvScale.Combine(one, four).Effective);
        }
    }
}
