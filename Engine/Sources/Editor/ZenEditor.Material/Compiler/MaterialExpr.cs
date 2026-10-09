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

    /// <summary>テクスチャ座標(<c>ctx.uv0</c> / <c>ctx.uv1</c>)。定数と同様インライン展開する。</summary>
    public sealed class TexCoordExpr : MaterialExpr
    {
        public TexCoordExpr()
        {
            Type = MaterialValueType.Float2;
        }

        /// <summary>0 = UV0 / 1 = UV1。</summary>
        public int Index { get; init; }
    }

    /// <summary>頂点カラー(<c>ctx.color0</c> のスウィズル)。定数と同様インライン展開する。</summary>
    public sealed class VertexColorExpr : MaterialExpr
    {
        public VertexColorExpr(string swizzle, MaterialValueType type)
        {
            Swizzle = swizzle;
            Type = type;
        }

        /// <summary>空 = RGBA 全体 / "rgb" / "a" / "r" ...。</summary>
        public string Swizzle { get; }
    }

    /// <summary>
    /// 経過時間 秒(<c>ctx.time</c>)。定数と同様インライン展開する。値の出所は描画経路が充填する
    /// SurfaceContext(ZenMaterial.slang)で、生成ソースには「時間を読む」事実だけが焼かれる。
    /// </summary>
    public sealed class TimeExpr : MaterialExpr
    {
        public TimeExpr()
        {
            Type = MaterialValueType.Float1;
        }
    }

    /// <summary>
    /// 画素のワールド座標(m。<c>ctx.positionWS</c>)。表面の評価とマスクで使える。頂点段(Position Offset)では使えない
    /// (頂点段のコンテキストはオブジェクト空間の位置だけを持つ)。
    /// </summary>
    public sealed class WorldPositionExpr : MaterialExpr
    {
        public WorldPositionExpr()
        {
            Type = MaterialValueType.Float3;
        }
    }

    /// <summary>
    /// オブジェクトの原点のワールド位置(<c>ctx.localToWorld</c> の平行移動。Docs/Design/MaterialObjectContext.md)。
    /// 表面の評価と頂点段で使える。マスクでは使えない(VisBuffer のマスクの PS が行列を持たない)。
    /// </summary>
    public sealed class ObjectPositionExpr : MaterialExpr
    {
        public ObjectPositionExpr()
        {
            Type = MaterialValueType.Float3;
        }
    }

    /// <summary>
    /// ワールド ⇔ オブジェクトの変換(<c>ctx.localToWorld</c> と、その一般の逆)。位置は平行移動込み、ベクトルは 3×3 だけ
    /// (正規化しない)。使える段は <see cref="ObjectPositionExpr"/> と同じ。
    /// </summary>
    public sealed class ObjectTransformExpr : MaterialExpr
    {
        public ObjectTransformExpr(MaterialExpr operand, bool isPosition, bool toObject, bool tangent = false)
        {
            Operand = operand;
            IsPosition = isPosition;
            ToObject = toObject;
            IsTangent = tangent;
            Type = MaterialValueType.Float3;
        }

        public MaterialExpr Operand { get; }
        public bool IsPosition { get; }
        /// <summary>true = ワールド → オブジェクト(接線)、false = オブジェクト(接線)→ ワールド。</summary>
        public bool ToObject { get; }

        /// <summary>接線空間(オブジェクトではなく画素の接線フレーム)。ベクトルだけ。表面の評価だけで使える。</summary>
        public bool IsTangent { get; }

        /// <summary>ZenMaterial.slang の関数名。</summary>
        public string Function => IsTangent
            ? (ToObject ? "WorldToTangentVector" : "TangentToWorldVector")
            : (ToObject, IsPosition) switch
        {
            (true, true) => "WorldToObjectPosition",
            (true, false) => "WorldToObjectVector",
            (false, true) => "ObjectToWorldPosition",
            _ => "ObjectToWorldVector",
        };
    }

    /// <summary>
    /// オブジェクト・ビューの文脈の値(<c>ctx.objectBoundsCenter</c> / <c>objectBoundsExtent</c> / <c>instanceRandom</c> /
    /// <c>exposure</c>。Docs/Design/MaterialObjectContext.md O2〜O4)。マスクでは使えない。頂点段は <see cref="AllowVertex"/> のものだけ。
    /// </summary>
    public sealed class ObjectContextExpr : MaterialExpr
    {
        public ObjectContextExpr(string field, MaterialValueType type, string nodeTitle, bool allowVertex)
        {
            Field = field;
            Type = type;
            NodeTitle = nodeTitle;
            AllowVertex = allowVertex;
        }

        /// <summary>SurfaceContext のメンバ名。<c>inverseExposure</c> は 1 / exposure を出す。</summary>
        public string Field { get; }
        /// <summary>エラーの文言に出すノード名。</summary>
        public string NodeTitle { get; }
        /// <summary>頂点段(Position Offset)でも使えるか(範囲・乱数 = 可 / 露出 = 不可)。</summary>
        public bool AllowVertex { get; }
    }

    /// <summary>
    /// 画素からカメラへ向かう単位ベクトル(ワールド空間。<c>ctx.viewDirWS</c>)。表面の評価だけで使える。
    /// マスクでは使えない(影の段では視点が定まらない)。頂点段でも使えない。
    /// </summary>
    public sealed class ViewDirectionExpr : MaterialExpr
    {
        public ViewDirectionExpr()
        {
            Type = MaterialValueType.Float3;
        }
    }

    /// <summary>
    /// 補間した頂点法線(ワールド空間・単位。法線マップを掛ける前。両面の裏側は視線側へ反転済み。<c>ctx.normalWS</c>)。
    /// 表面の評価だけで使える(マスク・頂点段では使えない)。
    /// </summary>
    public sealed class VertexNormalExpr : MaterialExpr
    {
        public VertexNormalExpr()
        {
            Type = MaterialValueType.Float3;
        }
    }

    /// <summary>
    /// 水情報(<c>GetWaterInfo().&lt;field&gt;</c>)。SingleLayerWater でのみ有効(他モードは compile error)。
    /// 値はエンジンテンプレート(WaterMaterial.slang OceanWaterPixelStage)が evalSurface の前に充填する。
    /// </summary>
    public sealed class WaterInfoExpr : MaterialExpr
    {
        public WaterInfoExpr(string field, MaterialValueType type)
        {
            Field = field;
            Type = type;
        }

        /// <summary>WaterInfo のメンバ名(depth / foam / waveHeight / cameraDistance / sunElevation / sunTransmittance / waveNormal / slopeVariance)。</summary>
        public string Field { get; }
    }

    /// <summary>
    /// 粒の色(<c>GetParticleInfo().&lt;field&gt;</c>)。エフェクトの粒用ピクセル段が evalSurface の前に詰める
    /// (ZenMaterial.slang)。粒以外の段では白のまま = どのブレンドモードでもコンパイルできる。
    /// </summary>
    public sealed class ParticleColorExpr : MaterialExpr
    {
        public ParticleColorExpr(string field, MaterialValueType type)
        {
            Field = field;
            Type = type;
        }

        /// <summary>ParticleInfo のメンバ参照(color / color.rgb / color.a)。</summary>
        public string Field { get; }
    }

    public enum CompareOp { Greater, GreaterEqual, Less, LessEqual, Equal }

    /// <summary>
    /// 条件選択 <c>(left OP right) ? whenTrue : whenFalse</c>。比較はスカラ同士(<see cref="Left"/>/<see cref="Right"/> は Float1)、
    /// 分岐の 2 式は結果型へ揃えてから渡す(ノード側がブロードキャストする)。
    /// </summary>
    public sealed class ConditionalExpr : MaterialExpr
    {
        public ConditionalExpr(CompareOp op, MaterialExpr left, MaterialExpr right,
            MaterialExpr whenTrue, MaterialExpr whenFalse, MaterialValueType type)
        {
            Op = op;
            Left = left;
            Right = right;
            WhenTrue = whenTrue;
            WhenFalse = whenFalse;
            Type = type;
        }

        public CompareOp Op { get; }
        public MaterialExpr Left { get; }
        public MaterialExpr Right { get; }
        public MaterialExpr WhenTrue { get; }
        public MaterialExpr WhenFalse { get; }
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
            Model.Nodes.TextureSamplerOverride samplerOverride = Model.Nodes.TextureSamplerOverride.Inherit,
            Model.Nodes.TextureSamplerKind samplerKind = Model.Nodes.TextureSamplerKind.Auto,
            Model.Nodes.TextureSamplerOverride samplerOverrideV = Model.Nodes.TextureSamplerOverride.Inherit,
            Model.Nodes.TextureFilterOverride samplerFilter = Model.Nodes.TextureFilterOverride.Inherit,
            bool isCube = false)
        {
            IsCube = isCube;
            Id = id;
            Name = name;
            Texture = texture;
            Uv = uv;
            SamplerOverride = samplerOverride;
            SamplerKind = samplerKind;
            SamplerOverrideV = samplerOverrideV;
            SamplerFilter = samplerFilter;
            Type = MaterialValueType.Float4;
        }

        /// <summary>パラメータの同一性。集約はこれで行う(表示名ではない)。</summary>
        public Guid Id { get; }

        /// <summary>表示名(生成ソースには出さず、artifact/cook 産物の副索引としてだけ運ぶ)。</summary>
        public string Name { get; }

        /// <summary>参照テクスチャ(データ側で bindless index へ解決する)。</summary>
        public AssetId Texture { get; }

        /// <summary>サンプルする UV(未接続なら <see cref="TexCoordExpr"/>)。キューブ(<see cref="IsCube"/>)では方向(Float3)。</summary>
        public MaterialExpr Uv { get; }

        /// <summary>キューブ欄(TextureCube Sample ノード)。<see cref="Uv"/> は方向。product の欄の次元 = Cube。</summary>
        public bool IsCube { get; }

        /// <summary>
        /// per-sample のサンプラ override(データ側にだけ流れる = 生成ソース/SourceHash 不変)。
        /// 同一 Guid の集約では**最初のノード勝ち**(<see cref="SlangMaterialCompiler"/>)。
        /// </summary>
        public Model.Nodes.TextureSamplerOverride SamplerOverride { get; }

        /// <summary>欄の役割(Auto はコンパイラがグラフから決める。集約は最初のノード勝ち)。</summary>
        public Model.Nodes.TextureSamplerKind SamplerKind { get; }

        /// <summary>V 軸のアドレス override(Inherit = U と同じ)。集約は最初のノード勝ち。</summary>
        public Model.Nodes.TextureSamplerOverride SamplerOverrideV { get; }

        /// <summary>フィルタ override(Inherit = Linear + 異方性)。集約は最初のノード勝ち。</summary>
        public Model.Nodes.TextureFilterOverride SamplerFilter { get; }
    }

    /// <summary>
    /// Material Parameter Collection の値(結果は常に Float4 = レジスタ 1 本)。参照(<see cref="Collection"/> +
    /// <see cref="ParameterName"/>)は <c>GeneratedMaterialParams</c> の <c>uint</c> 欄(コレクションバッファの SRV + レジスタ index
    /// のパック)へ落ち、シェーダには焼かない。同じ(コレクション, 名前)は 1 欄へ集約。
    /// </summary>
    public sealed class CollectionParamExpr : MaterialExpr
    {
        public CollectionParamExpr(AssetId collection, string parameterName)
        {
            Collection = collection;
            ParameterName = parameterName;
            Type = MaterialValueType.Float4;
        }

        /// <summary>参照するコレクション資産(cook の Hard import)。</summary>
        public AssetId Collection { get; }

        /// <summary>コレクション内のパラメータ名(ランタイムがレジスタへ解決する)。</summary>
        public string ParameterName { get; }
    }

    /// <summary>
    /// ユーザ記述の Slang コード(Custom ノード)。コンパイラが自由関数
    /// (<c>customN(&lt;params&gt;) { &lt;code&gt; }</c>)として生成ソースへ埋め込み、呼び出しに落とす。
    /// コードはソースへそのまま焼かれる = 編集すると SourceHash が変わる(定数ノードと同じ扱い)。
    /// 引数は宣言ピンの並び(<see cref="ParamNames"/> / <see cref="ParamTypes"/> / <see cref="Args"/> は同じ長さ)。
    /// </summary>
    public sealed class CustomExpr : MaterialExpr
    {
        public CustomExpr(
            string code,
            System.Collections.Generic.IReadOnlyList<string> paramNames,
            System.Collections.Generic.IReadOnlyList<MaterialValueType> paramTypes,
            System.Collections.Generic.IReadOnlyList<MaterialExpr> args,
            MaterialValueType type)
        {
            Code = code;
            ParamNames = paramNames;
            ParamTypes = paramTypes;
            Args = args;
            Type = type;
        }

        public string Code { get; }
        public System.Collections.Generic.IReadOnlyList<string> ParamNames { get; }
        public System.Collections.Generic.IReadOnlyList<MaterialValueType> ParamTypes { get; }
        public System.Collections.Generic.IReadOnlyList<MaterialExpr> Args { get; }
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
