using ZenEditor.Material.Compiler;
using ZenEditor.Core.Serialization;

namespace ZenEditor.Material.Model.Nodes
{
    // ===== 二項演算(operator)=====

    /// <summary>減算 A - B。</summary>
    [ZnClass]
    public sealed class SubtractNode : MaterialNode, IMathNode
    {
        private readonly NodePin _a, _b;
        public SubtractNode()
        {
            _a = AddInput("A", MaterialValueType.Float1);
            _b = AddInput("B", MaterialValueType.Float1);
            AddOutput("Out", MaterialValueType.Float1);
        }
        public override string Title => "Subtract";
        public override MaterialExpr Lower(IMaterialLowering l)
        {
            MaterialExpr a = l.LowerInput(_a), b = l.LowerInput(_b);
            if (!MaterialTypeRules.TryCombine(a.Type, b.Type, out MaterialValueType t))
            {
                l.Error(this, $"Subtract: 型 {a.Type} と {b.Type} は計算できません。");
            }
            return new BinaryExpr(BinaryOp.Subtract, a, b, t) { Source = this };
        }
    }

    /// <summary>除算 A / B(B 既定 1)。</summary>
    [ZnClass]
    public sealed class DivideNode : MaterialNode, IMathNode
    {
        private readonly NodePin _a, _b;
        public DivideNode()
        {
            _a = AddInput("A", MaterialValueType.Float1);
            _b = AddInput("B", MaterialValueType.Float1, defaultValue: 1.0f);
            AddOutput("Out", MaterialValueType.Float1);
        }
        public override string Title => "Divide";
        public override MaterialExpr Lower(IMaterialLowering l)
        {
            MaterialExpr a = l.LowerInput(_a), b = l.LowerInput(_b);
            if (!MaterialTypeRules.TryCombine(a.Type, b.Type, out MaterialValueType t))
            {
                l.Error(this, $"Divide: 型 {a.Type} と {b.Type} は計算できません。");
            }
            return new BinaryExpr(BinaryOp.Divide, a, b, t) { Source = this };
        }
    }

    /// <summary>1 - X。</summary>
    [ZnClass]
    public sealed class OneMinusNode : MaterialNode, IMathNode
    {
        private readonly NodePin _x;
        public OneMinusNode()
        {
            _x = AddInput("X", MaterialValueType.Float1);
            AddOutput("Out", MaterialValueType.Float1);
        }
        public override string Title => "One Minus";
        public override MaterialExpr Lower(IMaterialLowering l)
        {
            MaterialExpr x = l.LowerInput(_x);
            return new BinaryExpr(BinaryOp.Subtract, new ConstantExpr(1f), x, x.Type) { Source = this };
        }
    }

    // ===== 単項組み込み関数 =====

    /// <summary>1 入力 1 出力の組み込み関数(結果型=入力型)。</summary>
    public abstract class UnaryFunctionNode : MaterialNode, IMathNode
    {
        private readonly NodePin _x;
        protected UnaryFunctionNode()
        {
            _x = AddInput("X", MaterialValueType.Float1);
            AddOutput("Out", MaterialValueType.Float1);
        }
        protected abstract string Function { get; }
        public override MaterialExpr Lower(IMaterialLowering l)
        {
            MaterialExpr x = l.LowerInput(_x);
            return new CallExpr(Function, new[] { x }, x.Type) { Source = this };
        }
    }

    [ZnClass]
    public sealed class NormalizeNode : UnaryFunctionNode { protected override string Function => "normalize"; public override string Title => "Normalize"; }
    [ZnClass]
    public sealed class SaturateNode : UnaryFunctionNode { protected override string Function => "saturate"; public override string Title => "Saturate"; }
    [ZnClass]
    public sealed class AbsNode : UnaryFunctionNode { protected override string Function => "abs"; public override string Title => "Abs"; }
    [ZnClass]
    public sealed class FracNode : UnaryFunctionNode { protected override string Function => "frac"; public override string Title => "Frac"; }
    [ZnClass]
    public sealed class SinNode : UnaryFunctionNode { protected override string Function => "sin"; public override string Title => "Sin"; }
    [ZnClass]
    public sealed class CosNode : UnaryFunctionNode { protected override string Function => "cos"; public override string Title => "Cos"; }

    // ===== 二項組み込み関数 =====

    /// <summary>2 入力 1 出力の組み込み関数(結果型=ブロードキャスト)。</summary>
    public abstract class BinaryFunctionNode : MaterialNode, IMathNode
    {
        private readonly NodePin _a, _b;
        protected BinaryFunctionNode(float defaultB = 0f)
        {
            _a = AddInput("A", MaterialValueType.Float1);
            _b = AddInput("B", MaterialValueType.Float1, defaultB);
            AddOutput("Out", MaterialValueType.Float1);
        }
        protected abstract string Function { get; }
        protected virtual MaterialValueType Result(MaterialExpr a, MaterialExpr b)
        {
            MaterialTypeRules.TryCombine(a.Type, b.Type, out MaterialValueType t);
            return t;
        }
        public override MaterialExpr Lower(IMaterialLowering l)
        {
            MaterialExpr a = l.LowerInput(_a), b = l.LowerInput(_b);
            return new CallExpr(Function, new[] { a, b }, Result(a, b)) { Source = this };
        }
    }

    [ZnClass]
    public sealed class PowerNode : BinaryFunctionNode { public PowerNode() : base(2f) { } protected override string Function => "pow"; public override string Title => "Power"; }
    [ZnClass]
    public sealed class MinNode : BinaryFunctionNode { protected override string Function => "min"; public override string Title => "Min"; }
    [ZnClass]
    public sealed class MaxNode : BinaryFunctionNode { protected override string Function => "max"; public override string Title => "Max"; }

    /// <summary>内積。結果は常にスカラ(Float1)。</summary>
    [ZnClass]
    public sealed class DotNode : BinaryFunctionNode
    {
        protected override string Function => "dot";
        public override string Title => "Dot";
        protected override MaterialValueType Result(MaterialExpr a, MaterialExpr b) => MaterialValueType.Float1;
    }

    // ===== 3 入力 =====

    /// <summary>線形補間 lerp(A, B, Alpha)。</summary>
    [ZnClass]
    public sealed class LerpNode : MaterialNode, IMathNode
    {
        private readonly NodePin _a, _b, _t;
        public LerpNode()
        {
            _a = AddInput("A", MaterialValueType.Float1);
            _b = AddInput("B", MaterialValueType.Float1, defaultValue: 1.0f);
            _t = AddInput("Alpha", MaterialValueType.Float1);
            AddOutput("Out", MaterialValueType.Float1);
        }
        public override string Title => "Lerp";
        public override MaterialExpr Lower(IMaterialLowering l)
        {
            MaterialExpr a = l.LowerInput(_a), b = l.LowerInput(_b), t = l.LowerInput(_t);
            MaterialTypeRules.TryCombine(a.Type, b.Type, out MaterialValueType ab);
            return new CallExpr("lerp", new[] { a, b, t }, ab) { Source = this };
        }
    }

    /// <summary>クランプ clamp(X, Min, Max)。</summary>
    [ZnClass]
    public sealed class ClampNode : MaterialNode, IMathNode
    {
        private readonly NodePin _x, _min, _max;
        public ClampNode()
        {
            _x = AddInput("X", MaterialValueType.Float1);
            _min = AddInput("Min", MaterialValueType.Float1, defaultValue: 0.0f);
            _max = AddInput("Max", MaterialValueType.Float1, defaultValue: 1.0f);
            AddOutput("Out", MaterialValueType.Float1);
        }
        public override string Title => "Clamp";
        public override MaterialExpr Lower(IMaterialLowering l)
        {
            MaterialExpr x = l.LowerInput(_x), mn = l.LowerInput(_min), mx = l.LowerInput(_max);
            return new CallExpr("clamp", new[] { x, mn, mx }, x.Type) { Source = this };
        }
    }
}
