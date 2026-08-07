using System;
using ZenEditor.Core.Assets;
using ZenEditor.Material.Model;
using ZenEditor.Mathematics;

namespace ZenEditor.Material.Compiler
{
    /// <summary>
    /// マテリアル式の型付き中間表現(IR)。文字列でなく型を持つノードで、グラフを lower した結果。
    /// IR は DAG(共有はオブジェクト参照)なので、文字列ハッシュによる CSE は不要(構造的に共有される)。
    /// 算術最適化は下流の Slang に任せる。<see cref="Source"/> は診断をノードへ戻すための由来。
    /// </summary>
    public abstract class MaterialExpr
    {
        public MaterialValueType Type { get; protected init; }

        /// <summary>この式を生んだノード(エラー表示をノードへ対応づけるため)。</summary>
        public MaterialNode? Source { get; init; }
    }

    /// <summary>定数スカラ。</summary>
    public sealed class ConstantExpr : MaterialExpr
    {
        public ConstantExpr(float value)
        {
            Value = value;
            Type = MaterialValueType.Float1;
        }

        public float Value { get; }
    }

    /// <summary>
    /// マテリアルパラメータの参照(<c>params.&lt;field&gt;</c>)。**値はシェーダに焼かず**データ側に置く。
    /// 同一トポロジなら値が変わっても生成ソースは不変 = permutation が増えない。
    /// </summary>
    public sealed class ParamExpr : MaterialExpr
    {
        public ParamExpr(Guid id, string name, MaterialValueType type, Vector4 value)
        {
            Id = id;
            Name = name;
            Value = value;
            Type = type;
        }

        /// <summary>スカラの便宜 ctor(値は X 成分。既存のスカラパラメータ呼び出しを無傷に保つ)。</summary>
        public ParamExpr(Guid id, string name, MaterialValueType type, float value)
            : this(id, name, type, new Vector4(value, 0.0f, 0.0f, 0.0f))
        {
        }

        /// <summary>パラメータの同一性。集約はこれで行う(表示名ではない)。</summary>
        public Guid Id { get; }

        /// <summary>表示名(生成ソースには出さず、artifact/cook 産物の副索引としてだけ運ぶ)。</summary>
        public string Name { get; }

        /// <summary>現在値(データ側=パラメータバッファへ書く値。ソースには出ない)。使用成分数は <see cref="MaterialExpr.Type"/> が決める。</summary>
        public Vector4 Value { get; }
    }

    public enum BinaryOp { Add, Subtract, Multiply, Divide }

    /// <summary>二項演算。結果型は型規則で決まる(スカラ↔ベクタはブロードキャスト)。</summary>
    public sealed class BinaryExpr : MaterialExpr
    {
        public BinaryExpr(BinaryOp op, MaterialExpr left, MaterialExpr right, MaterialValueType type)
        {
            Op = op;
            Left = left;
            Right = right;
            Type = type;
        }

        public BinaryOp Op { get; }
        public MaterialExpr Left { get; }
        public MaterialExpr Right { get; }
    }

    /// <summary>
    /// 組み込み関数呼び出し(<c>normalize(x)</c> / <c>lerp(a,b,t)</c> 等)。
    /// 結果型はノードが決める(単項=引数型 / dot=Float1 等)。
    /// </summary>
    public sealed class CallExpr : MaterialExpr
    {
        public CallExpr(string function, System.Collections.Generic.IReadOnlyList<MaterialExpr> args, MaterialValueType type)
        {
            Function = function;
            Args = args;
            Type = type;
        }

        public string Function { get; }
        public System.Collections.Generic.IReadOnlyList<MaterialExpr> Args { get; }
    }

    /// <summary>型変換/ブロードキャスト(スカラ → ベクタ等)。</summary>
    public sealed class ConvertExpr : MaterialExpr
    {
        public ConvertExpr(MaterialExpr operand, MaterialValueType target)
        {
            Operand = operand;
            Type = target;
        }

        public MaterialExpr Operand { get; }
    }

    /// <summary>テクスチャ座標(<c>ctx.uv0</c>)。定数と同様インライン展開する。</summary>
    public sealed class TexCoordExpr : MaterialExpr
    {
        public TexCoordExpr()
        {
            Type = MaterialValueType.Float2;
        }
    }

    /// <summary>
    /// bindless テクスチャサンプル(結果は常に Float4 RGBA)。テクスチャ参照は
    /// <c>GeneratedMaterialParams</c> の <c>uint</c> フィールド(bindless SRV index)へ落ち、値(<see cref="Texture"/>)は
    /// シェーダに焼かずデータ側へ集める。同名(<see cref="Name"/>)は 1 フィールドへ集約。
    /// </summary>
    public sealed class TextureSampleExpr : MaterialExpr
    {
        public TextureSampleExpr(
            Guid id, string name, AssetId texture, MaterialExpr uv,
            Model.Nodes.TextureSamplerOverride samplerOverride = Model.Nodes.TextureSamplerOverride.Inherit)
        {
            Id = id;
            Name = name;
            Texture = texture;
            Uv = uv;
            SamplerOverride = samplerOverride;
            Type = MaterialValueType.Float4;
        }

        /// <summary>パラメータの同一性。集約はこれで行う(表示名ではない)。</summary>
        public Guid Id { get; }

        /// <summary>表示名(生成ソースには出さず、artifact/cook 産物の副索引としてだけ運ぶ)。</summary>
        public string Name { get; }

        /// <summary>参照テクスチャ(データ側で bindless index へ解決する)。</summary>
        public AssetId Texture { get; }

        /// <summary>サンプルする UV(未接続なら <see cref="TexCoordExpr"/>)。</summary>
        public MaterialExpr Uv { get; }

        /// <summary>
        /// per-sample のサンプラ override(データ側にだけ流れる = 生成ソース/SourceHash 不変)。
        /// 同一 Guid の集約では**最初のノード勝ち**(<see cref="SlangMaterialCompiler"/>)。
        /// </summary>
        public Model.Nodes.TextureSamplerOverride SamplerOverride { get; }
    }

    /// <summary>成分抽出(<c>x.rgb</c> / <c>x.a</c> 等)。float4 → float3 は <c>float3(x)</c> では不正なのでスウィズルで出す。</summary>
    public sealed class SwizzleExpr : MaterialExpr
    {
        public SwizzleExpr(MaterialExpr operand, string mask, MaterialValueType type)
        {
            Operand = operand;
            Mask = mask;
            Type = type;
        }

        public MaterialExpr Operand { get; }

        /// <summary>スウィズルマスク(<c>rgb</c>/<c>r</c>/<c>a</c> 等)。</summary>
        public string Mask { get; }
    }
}
