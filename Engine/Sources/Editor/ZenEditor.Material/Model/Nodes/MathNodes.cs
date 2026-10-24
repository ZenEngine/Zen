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

    /// <summary>
    /// smoothstep(Min, Max, X)。結果型は 3 入力のブロードキャスト。Slang の smoothstep は 3 引数同型なので、
    /// スカラ入力は結果型へ明示ブロードキャストしてから渡す(lerp と違い混在オーバーロードが無い)。
    /// </summary>
    [ZnClass]
    public sealed class SmoothstepNode : MaterialNode, IMathNode
    {
        private readonly NodePin _min, _max, _x;
        public SmoothstepNode()
        {
            _min = AddInput("Min", MaterialValueType.Float1, defaultValue: 0.0f);
            _max = AddInput("Max", MaterialValueType.Float1, defaultValue: 1.0f);
            _x = AddInput("X", MaterialValueType.Float1);
            AddOutput("Out", MaterialValueType.Float1);
        }
        public override string Title => "Smoothstep";
        public override MaterialExpr Lower(IMaterialLowering l)
        {
            MaterialExpr mn = l.LowerInput(_min), mx = l.LowerInput(_max), x = l.LowerInput(_x);
            if (!MaterialTypeRules.TryCombine(mn.Type, mx.Type, out MaterialValueType t)
                || !MaterialTypeRules.TryCombine(t, x.Type, out t))
            {
                l.Error(this, $"Smoothstep: 型 {mn.Type} / {mx.Type} / {x.Type} は揃えられません。");
            }
            return new CallExpr("smoothstep",
                new[] { MaterialTypeRules.Broadcast(mn, t), MaterialTypeRules.Broadcast(mx, t), MaterialTypeRules.Broadcast(x, t) }, t)
            { Source = this };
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

    // ===== 条件 =====

    /// <summary>
    /// 条件選択。スカラ A・B を比較し、A &gt; B / A == B / A &lt; B に接続された値を返す
    /// (未接続の分岐は既定値)。等号は <see cref="EqualsThreshold"/> 以内を「等しい」とみなす
    /// (浮動小数の厳密比較を避ける)。しきい値はソースへ焼かれる(定数ノードと同じ扱い)。
    /// 分岐 3 本の型はブロードキャストで揃える(異なるベクタ幅の混在はエラー)。
    /// </summary>
    [ZnClass]
    public sealed class IfNode : MaterialNode
    {
        private readonly NodePin _a, _b, _greater, _equal, _less;
        private float _equalsThreshold = 0.00001f;

        public IfNode()
        {
            _a = AddInput("A", MaterialValueType.Float1);
            _b = AddInput("B", MaterialValueType.Float1);
            _greater = AddInput("A > B", MaterialValueType.Float1, defaultValue: 1.0f);
            _equal = AddInput("A == B", MaterialValueType.Float1, defaultValue: 1.0f);
            _less = AddInput("A < B", MaterialValueType.Float1, defaultValue: 0.0f);
            AddOutput("Out", MaterialValueType.Float1);
        }

        public override string Title => "If";

        [ZnProperty]
        [System.ComponentModel.DisplayName("Equals Threshold")]
        public float EqualsThreshold
        {
            get => _equalsThreshold;
            set => SetProperty(ref _equalsThreshold, value);
        }

        public override MaterialExpr Lower(IMaterialLowering l)
        {
            MaterialExpr a = l.LowerInput(_a), b = l.LowerInput(_b);
            if (a.Type != MaterialValueType.Float1 || b.Type != MaterialValueType.Float1)
            {
                l.Error(this, $"If: A / B はスカラ(Float1)のみ比較できます({a.Type} / {b.Type})。");
            }
            MaterialExpr gt = l.LowerInput(_greater), eq = l.LowerInput(_equal), lt = l.LowerInput(_less);
            if (!MaterialTypeRules.TryCombine(gt.Type, eq.Type, out MaterialValueType t)
                || !MaterialTypeRules.TryCombine(t, lt.Type, out t))
            {
                l.Error(this, $"If: 分岐の型 {gt.Type} / {eq.Type} / {lt.Type} は揃えられません。");
            }
            gt = MaterialTypeRules.Broadcast(gt, t);
            eq = MaterialTypeRules.Broadcast(eq, t);
            lt = MaterialTypeRules.Broadcast(lt, t);

            // |A - B| <= threshold ? eq : (A > B ? gt : lt)
            var diff = new CallExpr("abs", new[] { (MaterialExpr)new BinaryExpr(BinaryOp.Subtract, a, b, MaterialValueType.Float1) }, MaterialValueType.Float1);
            var greaterOrLess = new ConditionalExpr(CompareOp.Greater, a, b, gt, lt, t);
            return new ConditionalExpr(CompareOp.LessEqual, diff, new ConstantExpr(EqualsThreshold), eq, greaterOrLess, t) { Source = this };
        }
    }
}
