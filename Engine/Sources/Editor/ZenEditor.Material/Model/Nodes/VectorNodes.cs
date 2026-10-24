using ZenEditor.Material.Compiler;
using ZenEditor.Core.Serialization;
using System.ComponentModel;

namespace ZenEditor.Material.Model.Nodes
{
    /// <summary>定数ベクトル(Float2)。成分は DisplayName/Category で編集、<c>float2(x,y)</c> として出力。</summary>
    [ZnClass]
    public sealed class Vector2Node : MaterialNode
    {
        public Vector2Node() => AddOutput("Out", MaterialValueType.Float2);
        public override string Title => "Vector2";

        [DisplayName("X")][Category("Vector2")][ZnProperty] public float X { get; set; }
        [DisplayName("Y")][Category("Vector2")][ZnProperty] public float Y { get; set; }

        public override MaterialExpr Lower(IMaterialLowering lowering) =>
            new CallExpr("float2", new MaterialExpr[] { new ConstantExpr(X), new ConstantExpr(Y) },
                MaterialValueType.Float2)
            { Source = this };
    }

    /// <summary>定数ベクトル(Float3)。<c>float3(x,y,z)</c>。BaseColor 等の Float3 入力へ直接挿せる。</summary>
    [ZnClass]
    public sealed class Vector3Node : MaterialNode
    {
        public Vector3Node() => AddOutput("Out", MaterialValueType.Float3);
        public override string Title => "Vector3";

        [DisplayName("X")][Category("Vector3")][ZnProperty] public float X { get; set; }
        [DisplayName("Y")][Category("Vector3")][ZnProperty] public float Y { get; set; }
        [DisplayName("Z")][Category("Vector3")][ZnProperty] public float Z { get; set; }

        public override MaterialExpr Lower(IMaterialLowering lowering) =>
            new CallExpr("float3",
                new MaterialExpr[] { new ConstantExpr(X), new ConstantExpr(Y), new ConstantExpr(Z) },
                MaterialValueType.Float3)
            { Source = this };
    }

    /// <summary>定数ベクトル(Float4)。<c>float4(x,y,z,w)</c>。</summary>
    [ZnClass]
    public sealed class Vector4Node : MaterialNode
    {
        public Vector4Node() => AddOutput("Out", MaterialValueType.Float4);
        public override string Title => "Vector4";

        [DisplayName("X")][Category("Vector4")][ZnProperty] public float X { get; set; }
        [DisplayName("Y")][Category("Vector4")][ZnProperty] public float Y { get; set; }
        [DisplayName("Z")][Category("Vector4")][ZnProperty] public float Z { get; set; }
        [DisplayName("W")][Category("Vector4")][ZnProperty] public float W { get; set; }

        public override MaterialExpr Lower(IMaterialLowering lowering) =>
            new CallExpr("float4",
                new MaterialExpr[] { new ConstantExpr(X), new ConstantExpr(Y), new ConstantExpr(Z), new ConstantExpr(W) },
                MaterialValueType.Float4)
            { Source = this };
    }
}
