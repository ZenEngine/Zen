using System;
using System.Collections.Generic;
using System.Globalization;
using System.Linq;
using System.Text;
using ZenEditor.Core.Assets;
using ZenEditor.Material.Model;
using ZenEditor.Mathematics;

namespace ZenEditor.Material.Compiler
{
    public enum DiagnosticSeverity { Error, Warning }

    /// <summary>コンパイル診断。<see cref="Node"/> が原因ノード(エディタでハイライトするため)。</summary>
    public sealed record MaterialDiagnostic(MaterialNode? Node, DiagnosticSeverity Severity, string Message);

    /// <summary>
    /// マテリアルパラメータ 1 つ(<c>GeneratedMaterialParams</c> 構造体の 1 フィールド)。
    /// <see cref="Value"/> は**ソースに焼かず**ランタイムがパラメータバッファへ書く現在値。
    /// 同じトポロジなら値が変わっても生成ソースは不変 = シェーダ permutation が増えない。
    /// </summary>
    public sealed record MaterialParameter(
        Guid Id, string Name, string Field, MaterialValueType Type, Vector4 Value);

    /// <summary>
    /// テクスチャバインディング 1 つ(<c>GeneratedMaterialParams</c> の <c>uint &lt;Field&gt;</c> = bindless SRV index)。
    /// <see cref="Texture"/> は参照アセット。ランタイム/cook が id → SrvIndex を解決してデータ側へ書く。
    /// <see cref="SamplerOverride"/> は product のテクスチャ表(addressOverride)へ落ちるデータで、
    /// 生成ソースには現れない(= SourceHash/PSO 不変)。
    /// </summary>
    public sealed record MaterialTextureBinding(
        Guid Id, string Name, string Field, AssetId Texture,
        Model.Nodes.TextureSamplerOverride SamplerOverride = Model.Nodes.TextureSamplerOverride.Inherit,
        MaterialTextureKind Kind = MaterialTextureKind.Color,
        Model.Nodes.TextureSamplerOverride SamplerOverrideV = Model.Nodes.TextureSamplerOverride.Inherit,
        Model.Nodes.TextureFilterOverride SamplerFilter = Model.Nodes.TextureFilterOverride.Inherit,
        MaterialTextureDimension Dimension = MaterialTextureDimension.Texture2D,
        byte UvSetMask = 0,
        float UvScale = 1.0f,
        Guid UvScaleParameter = default);

    /// <summary>
    /// テクスチャを読む UV の出どころ(ビットの和。wire 値。C++ <c>kMaterialTextureUvSet*</c> / <c>MaterialProductTexture::uvSetMask</c> と一致)。
    /// テクスチャストリーミングの見積もりが、メッシュの UV0 / UV1 のどちらの密度を使うかをこれで決める。
    /// </summary>
    public static class MaterialTextureUvSet
    {
        public const byte Uv0 = 1;
        public const byte Uv1 = 2;
        /// <summary>メッシュの UV から作っていない座標(ワールド位置など)。密度は分からない。</summary>
        public const byte Other = 4;

        /// <summary>UV の式が参照するメッシュの UV を集める。TexCoord が 1 つも無ければ <see cref="Other"/>。</summary>
        public static byte Analyze(MaterialExpr uv)
        {
            byte mask = 0;
            var visited = new HashSet<MaterialExpr>(ReferenceEqualityComparer.Instance);
            var stack = new Stack<MaterialExpr>();
            stack.Push(uv);
            while (stack.Count > 0)
            {
                MaterialExpr expr = stack.Pop();
                if (!visited.Add(expr))
                {
                    continue;
                }
                switch (expr)
                {
                    case TexCoordExpr texCoord:
                        mask |= texCoord.Index == 0 ? Uv0 : Uv1;
                        break;
                    case BinaryExpr binary:
                        stack.Push(binary.Left);
                        stack.Push(binary.Right);
                        break;
                    case CallExpr call:
                        foreach (MaterialExpr arg in call.Args) { stack.Push(arg); }
                        break;
                    case CustomExpr custom:
                        foreach (MaterialExpr arg in custom.Args) { stack.Push(arg); }
                        break;
                    case ConvertExpr convert:
                        stack.Push(convert.Operand);
                        break;
                    case SwizzleExpr swizzle:
                        stack.Push(swizzle.Operand);
                        break;
                    case ObjectTransformExpr transform:
                        stack.Push(transform.Operand);
                        break;
                    case ConditionalExpr conditional:
                        stack.Push(conditional.Left);
                        stack.Push(conditional.Right);
                        stack.Push(conditional.WhenTrue);
                        stack.Push(conditional.WhenFalse);
                        break;
                    case TextureSampleExpr sample:
                        stack.Push(sample.Uv); // 別のテクスチャで UV をずらす形: そのテクスチャの UV も出どころに数える
                        break;
                }
            }
            return mask != 0 ? mask : Other;
        }
    }

    /// <summary>
    /// テクスチャを読む UV に掛かっている倍率(タイリング)。UV の式が「メッシュの UV × 定数 / スカラのパラメータ(+ ずらし)」の形なら、
    /// その倍率を求める。product の <c>uvScale</c> / <c>uvScaleParamOffset</c> へ入り、テクスチャストリーミングの見積もりが
    /// メッシュの UV 密度に掛ける(4 倍にタイリングしたテクスチャは画面上で 1/4 の大きさ = 2 段粗い mip で足りる)。
    /// 分からない式(関数・条件・Custom ノード・UV 同士の積など)は倍率なし(1)= 今までどおり細かい側。
    /// </summary>
    public static class MaterialTextureUvScale
    {
        /// <summary>
        /// 倍率 = <see cref="Constant"/> × |<see cref="Parameter"/> の値|。<see cref="Parameter"/> が空なら定数だけ。
        /// <see cref="ParameterValue"/> はコンパイル時の値(複数の読み方を比べるためだけに使う。product へは位置を書く)。
        /// </summary>
        public readonly record struct Result(float Constant, Guid Parameter, float ParameterValue)
        {
            public static readonly Result One = new(1.0f, Guid.Empty, 1.0f);
            public float Effective => Constant * MathF.Abs(Parameter == Guid.Empty ? 1.0f : ParameterValue);
        }

        /// <summary>UV の式の倍率。分からなければ <see cref="Result.One"/>。</summary>
        public static Result Analyze(MaterialExpr uv)
        {
            Result? scale = ScaleOf(uv, 0);
            return scale is { } known && float.IsFinite(known.Effective) && known.Effective > 0.0f ? known : Result.One;
        }

        /// <summary>同じテクスチャを複数の倍率で読むとき: 小さい倍率(= 一番大きく写る読み方 = 細かい mip が要る側)を残す。</summary>
        /// <remarks>
        /// パラメータの倍率が混ざると、どちらが小さいかはインスタンスの値で変わる(コンパイル時には決められない)。そのときは
        /// パラメータを持たない側の定数と 1 の小さい方(= 倍率を入れる前と同じか、それより細かい側)にする。
        /// </remarks>
        public static Result Combine(Result a, Result b)
        {
            if (a == b)
            {
                return a;
            }
            if (a.Parameter == Guid.Empty && b.Parameter == Guid.Empty)
            {
                return b.Constant < a.Constant ? b : a;
            }
            float constant = 1.0f;
            if (a.Parameter == Guid.Empty)
            {
                constant = MathF.Min(constant, a.Constant);
            }
            if (b.Parameter == Guid.Empty)
            {
                constant = MathF.Min(constant, b.Constant);
            }
            return new Result(constant, Guid.Empty, 1.0f);
        }

        private const int MaxDepth = 64;

        // メッシュの UV に対する倍率。null = 分からない(UV に依らない式もここでは null)。
        private static Result? ScaleOf(MaterialExpr expr, int depth)
        {
            if (depth > MaxDepth)
            {
                return null;
            }
            switch (expr)
            {
                case TexCoordExpr:
                    return Result.One;
                case ConvertExpr convert:
                    return ScaleOf(convert.Operand, depth + 1);
                case SwizzleExpr swizzle:
                    return ScaleOf(swizzle.Operand, depth + 1);
                case BinaryExpr { Op: BinaryOp.Add or BinaryOp.Subtract } sum:
                {
                    // ずらし(スクロール・歪み = UV に依らない式)は倍率を変えない。両側が UV に依るなら分からない
                    // (UV×4 − UV×3 は 1 倍。どちらの倍率でもない)。
                    Result? left = ScaleOf(sum.Left, depth + 1);
                    Result? right = ScaleOf(sum.Right, depth + 1);
                    if (left is not null && right is null && !UsesTexCoord(sum.Right, depth + 1))
                    {
                        return left;
                    }
                    if (right is not null && left is null && !UsesTexCoord(sum.Left, depth + 1))
                    {
                        return right;
                    }
                    return null;
                }
                case BinaryExpr { Op: BinaryOp.Multiply } product:
                {
                    Result? left = ScaleOf(product.Left, depth + 1);
                    Result? right = ScaleOf(product.Right, depth + 1);
                    if (left is { } l && right is null)
                    {
                        return Apply(l, product.Right, false, depth);
                    }
                    if (right is { } r && left is null)
                    {
                        return Apply(r, product.Left, false, depth);
                    }
                    return null; // UV 同士の積・どちらも UV に依らない
                }
                case BinaryExpr { Op: BinaryOp.Divide } quotient:
                {
                    Result? left = ScaleOf(quotient.Left, depth + 1);
                    return left is { } l && ScaleOf(quotient.Right, depth + 1) is null ? Apply(l, quotient.Right, true, depth) : null;
                }
                default:
                    return null;
            }
        }

        // 式がメッシュの UV を読むか(足し算の相手が「ずらし」かどうかを見分ける)。中身を知らない式は読むとみなす(= 分からない側)。
        // テクスチャの読み取り結果は UV の一次式ではないので、ずらし(歪み)として扱う。
        private static bool UsesTexCoord(MaterialExpr expr, int depth)
        {
            if (depth > MaxDepth)
            {
                return true;
            }
            switch (expr)
            {
                case TexCoordExpr:
                    return true;
                case ConstantExpr or ParamExpr or CollectionParamExpr or TimeExpr or TextureSampleExpr or WorldPositionExpr or ObjectPositionExpr
                    or ObjectTransformExpr or ObjectContextExpr or ViewDirectionExpr or VertexNormalExpr or VertexColorExpr or WaterInfoExpr
                    or ParticleColorExpr:
                    return false;
                case ConvertExpr convert:
                    return UsesTexCoord(convert.Operand, depth + 1);
                case SwizzleExpr swizzle:
                    return UsesTexCoord(swizzle.Operand, depth + 1);
                case BinaryExpr binary:
                    return UsesTexCoord(binary.Left, depth + 1) || UsesTexCoord(binary.Right, depth + 1);
                case CallExpr call:
                {
                    foreach (MaterialExpr argument in call.Args)
                    {
                        if (UsesTexCoord(argument, depth + 1))
                        {
                            return true;
                        }
                    }
                    return false;
                }
                default:
                    return true;
            }
        }

        // 倍率 scale に、UV に依らない係数 factor を掛ける(divide = 割る)。係数が「位置で持てるスカラのパラメータ 1 つ」か定数の積と商で
        // 書けなければ null。パラメータを定数へ畳まない(インスタンスが値を下げると粗い側へずれる)。
        private static Result? Apply(Result scale, MaterialExpr factor, bool divide, int depth)
        {
            // スカラのパラメータそのもの(型変換・成分の取り出しは通す)で、まだパラメータを持っていない掛け算だけ、位置で持つ。
            if (!divide && scale.Parameter == Guid.Empty && UnwrapScalarParameter(factor) is { } parameter)
            {
                return scale with { Parameter = parameter.Id, ParameterValue = parameter.Value.X };
            }
            if (Magnitude(factor, depth + 1) is not { } magnitude || !(magnitude > 0.0f))
            {
                return null;
            }
            return scale with { Constant = divide ? scale.Constant / magnitude : scale.Constant * magnitude };
        }

        private static ParamExpr? UnwrapScalarParameter(MaterialExpr expr)
        {
            while (true)
            {
                switch (expr)
                {
                    case ParamExpr { Type: MaterialValueType.Float1 } parameter:
                        return parameter;
                    case ConvertExpr convert:
                        expr = convert.Operand;
                        break;
                    default:
                        return null;
                }
            }
        }

        // UV に依らない係数の大きさ。スカラの定数とその積・商だけ(定数は 1 成分なので、型変換・成分の取り出しを通しても成分ごとの差は無い)。
        // パラメータは null: 今の値で畳むとインスタンスの上書きに追従せず、ベクタは成分ごとに倍率が違いうる(異方性フィルタでは
        // 小さい側の成分が mip を決める)。どちらも粗い側へずれうるので、倍率なしへ倒す。
        private static float? Magnitude(MaterialExpr expr, int depth)
        {
            if (depth > MaxDepth)
            {
                return null;
            }
            switch (expr)
            {
                case ConstantExpr constant:
                    return MathF.Abs(constant.Value);
                case ConvertExpr convert:
                    return Magnitude(convert.Operand, depth + 1);
                case SwizzleExpr swizzle:
                    return Magnitude(swizzle.Operand, depth + 1);
                case BinaryExpr { Op: BinaryOp.Multiply } product:
                    return Magnitude(product.Left, depth + 1) is { } l && Magnitude(product.Right, depth + 1) is { } r ? l * r : null;
                case BinaryExpr { Op: BinaryOp.Divide } quotient:
                    return Magnitude(quotient.Left, depth + 1) is { } n && Magnitude(quotient.Right, depth + 1) is { } d && d > 0.0f ? n / d : null;
                default:
                    return null;
            }
        }
    }

    /// <summary>
    /// product のテクスチャ欄の次元(wire 値。C++ <c>MaterialTextureDimension</c> / <c>MaterialProductTexture::dimension</c> と一致)。
    /// ランタイムはこれで資源の型(2D / キューブ)と既定テクスチャを選ぶ。生成コードのサンプル関数と必ず揃える。
    /// </summary>
    public enum MaterialTextureDimension : byte
    {
        Texture2D = 0,
        Cube = 1,
    }

    /// <summary>
    /// product のテクスチャ欄の役割(wire 値。C++ <c>MaterialTextureKind</c> / <c>MaterialProductTexture::kind</c> と一致)。
    /// ランタイムが読み込み中・欠落のあいだ結線する既定テクスチャを決める。
    /// </summary>
    public enum MaterialTextureKind : byte
    {
        Color = 0,
        Linear = 1,
        Normal = 2,
    }

    /// <summary>
    /// Material Parameter Collection の参照 1 欄(<c>GeneratedMaterialParams</c> の <c>uint &lt;Field&gt;</c> = コレクション
    /// バッファの SRV + レジスタ index のパック。ランタイムが解決して書く)。集約キーは(コレクション, パラメータ名)。
    /// </summary>
    public sealed record MaterialCollectionBinding(string Field, AssetId Collection, string ParameterName);

    /// <summary>
    /// デカールが書く出力の組(Docs/Design/Decal.md §3.1)。値はシェーダの kDecalWrite*(ZnShaders.Shading.DecalMaterial)と一致させる。
    /// </summary>
    [System.Flags]
    public enum DecalWrites
    {
        None = 0,
        /// <summary>Base Color → G-Buffer0。</summary>
        Color = 1,
        /// <summary>Normal → G-Buffer1。</summary>
        Normal = 2,
        /// <summary>Roughness / Metallic → G-Buffer2 の RG(どちらかをつなぐと、つないでいない方はピンの既定値で書く)。</summary>
        RoughnessMetallic = 4,
    }

    public sealed class SlangCompileResult
    {
        public string Source { get; init; } = string.Empty;
        public string MaterialTypeName { get; init; } = "GeneratedMaterial";
        public string ParameterTypeName { get; init; } = "GeneratedMaterialParams";
        public IReadOnlyList<MaterialDiagnostic> Diagnostics { get; init; } = new List<MaterialDiagnostic>();

        /// <summary>このマテリアルが必要とするパラメータ(=データ側へ書く値)。空ならパラメータ無し。</summary>
        public IReadOnlyList<MaterialParameter> Parameters { get; init; } = new List<MaterialParameter>();

        /// <summary>このマテリアルが参照するテクスチャ(=データ側で bindless index へ解決)。空ならテクスチャ無し。</summary>
        public IReadOnlyList<MaterialTextureBinding> Textures { get; init; } = new List<MaterialTextureBinding>();

        /// <summary>このマテリアルが参照する Material Parameter Collection の欄(=データ側でレジスタへ解決)。空なら無し。</summary>
        public IReadOnlyList<MaterialCollectionBinding> Collections { get; init; } = new List<MaterialCollectionBinding>();

        /// <summary>生成ソースの行番号(1始まり)→ 由来ノード。外部コンパイラ(slangc)の診断をノードへ戻すのに使う。</summary>
        public IReadOnlyDictionary<int, MaterialNode> LineToNode { get; init; } =
            new Dictionary<int, MaterialNode>();

        /// <summary>ブレンドモード(出力ノードのプロパティ)。Masked なら生成 PS に discard が入っている。</summary>
        public MaterialBlendMode BlendMode { get; init; } = MaterialBlendMode.Opaque;

        /// <summary>
        /// シェーディングモデル(出力ノードのプロパティ)。Subsurface(かつ Opaque/Masked)なら生成ソースに
        /// evalSubsurfaceThickness のオーバーライドが入り、G-Buffer0 alpha へ厚みが符号化される。
        /// </summary>
        public MaterialShadingModel ShadingModel { get; init; } = MaterialShadingModel.Default;

        /// <summary>
        /// 頂点ステージ(WPO = Position Offset 接続)を持つか。true なら生成ソースに evalVertex が入り、
        /// cook は専用 VS(MeshMaterialVertexStage&lt;GeneratedMaterial&gt;)を焼く。
        /// </summary>
        public bool UsesVertexStage { get; init; }

        /// <summary>両面描画(出力ノードのプロパティ)。ソースには焼かれず product の flags へ載る(Foliage.md M1)。</summary>
        public bool TwoSided { get; init; }

        /// <summary>
        /// 半透明を DOF / モーションブラーの後に合成する(出力ノードの Composite After DOF。半透明のときだけ true)。
        /// ソースには焼かれず product の flags(bit3)へ載る(TranslucencyPass.md §10)。
        /// </summary>
        public bool TranslucencyAfterDof { get; init; }

        /// <summary>
        /// デカール(Blend Mode = Decal)が書く出力の組(<see cref="DecalWrites"/>)。つないだピンから決まり、デカールの PS の
        /// writes 引数に焼かれる(つないでいない出力は書かない。Docs/Design/Decal.md §3.1)。デカール以外は None。
        /// </summary>
        public DecalWrites DecalWrites { get; init; }

        /// <summary>
        /// 表面の評価(evalSurface ほか頂点段以外)が読む画素の文脈(<see cref="SurfaceContextReads"/> の組)。
        /// レイトレのヒット面を焼くとき、これらは中立の値で評価される = 近似になる(Docs/Design/RtSurfaceBake.md §5)。
        /// </summary>
        public SurfaceContextReads ContextReads { get; init; }

        /// <summary>
        /// 肌の拡散の分離が要るか(Shading Model が Subsurface 系で有効なとき)。ソースには焼かれず product の flags(bit1)へ載る。
        /// ランタイムは、これを持つマテリアルがシーンに無ければ分離バッファも SSS パスも作らない(SubsurfaceScattering.md §8.2)。
        /// </summary>
        public bool UsesSubsurface { get; init; }

        /// <summary>
        /// プロファイルの枠番号の欄(<c>GeneratedMaterialParams</c> の <c>uint subsurfaceProfileSlot</c>)を持つか。
        /// Shading Model が SubsurfaceProfile で有効なとき true。cook はブロックの末尾に欄を置き(既定 0 = 既定のプロファイル)、
        /// ランタイムがシーンごとの表の枠番号を書く(SubsurfaceScattering.md §8.1)。
        /// </summary>
        public bool UsesSubsurfaceProfileSlot { get; init; }

        /// <summary>参照するプロファイル資産(未指定 = 無効な id = 枠 0)。ソースには現れない(product の参照欄と Hard import へ載る)。</summary>
        public AssetId SubsurfaceProfile { get; init; }

        /// <summary>レイトレースのベースカラーの所在(BaseColor 式の解析。Docs/Design/RayTracing.md §2.1)。</summary>
        public RtSourceAnalysis RtBaseColor { get; init; } = RtSourceAnalysis.Unsupported("未解析");

        /// <summary>レイトレースのマスクの所在(Masked のときだけ解析。それ以外は Unsupported)。</summary>
        public RtSourceAnalysis RtOpacity { get; init; } = RtSourceAnalysis.Unsupported("Masked ではない");

        public bool HasErrors => Diagnostics.Any(d => d.Severity == DiagnosticSeverity.Error);
    }

    /// <summary>
    /// グラフを型付き IR へ lower → 型チェック → Slang ソースを生成する。
    /// IR は DAG なので各 IR ノードを 1 度だけローカル変数へ展開する(構造的共有=文字列ハッシュ CSE 不要)。
    /// 算術最適化は Slang に任せる。各ローカルに由来ノードをコメントで残し、診断をノードへ戻せるようにする。
    /// </summary>
    public sealed class SlangMaterialCompiler : IMaterialLowering
    {
        private MaterialGraph _graph = null!;
        private readonly Dictionary<MaterialNode, MaterialExpr> _lowered = new();
        private readonly Dictionary<NodePin, MaterialExpr> _loweredOutputs = new();
        private readonly List<MaterialDiagnostic> _diagnostics = new();

        public SlangCompileResult Compile(MaterialGraph graph)
        {
            _graph = graph;
            _lowered.Clear();
            _loweredOutputs.Clear();
            _diagnostics.Clear();

            // 未採番のパラメータノードをここでも採番する。集約キーが Guid なので、Guid.Empty のまま
            // 通すと無関係なパラメータが 1 フィールドへ潰れる — 文書境界を経ずに組まれたグラフ
            // (コードから直接組むテスト等)に対する安全網。
            MaterialParameterIds.Normalize(graph.Nodes);
            CollectNormalTextures(graph);

            bool decal = graph.Output.BlendMode == MaterialBlendMode.Decal;
            DecalWrites decalWrites = decal ? CheckDecalOutputs(graph) : DecalWrites.None;

            // Unlit はライティング入力(Base Color・Roughness・Metallic・Normal)と Alpha を使わない = lower しない(配線は保存したまま
            // 生成ソースから外す。無効表示のピンに繋がった壊れたノードで cook が落ちないように。GBufferEmissiveAoUnlit.md §2.5)。
            bool unlit = graph.Output.IsUnlitActive;
            MaterialExpr baseColor = unlit
                ? Coerce(new ConstantExpr(0f), MaterialValueType.Float3, graph.Output)
                : Coerce(LowerInput(graph.Output.BaseColor), MaterialValueType.Float3, graph.Output);
            MaterialExpr roughness = unlit
                ? new ConstantExpr(1f)
                : Coerce(LowerInput(graph.Output.Roughness), MaterialValueType.Float1, graph.Output);
            MaterialExpr metallic = unlit
                ? new ConstantExpr(0f)
                : Coerce(LowerInput(graph.Output.Metallic), MaterialValueType.Float1, graph.Output);
            MaterialExpr emissive = Coerce(LowerInput(graph.Output.Emissive), MaterialValueType.Float3, graph.Output);
            // Alpha は半透明の Unlit では使う(opacity)。G-Buffer に描く Unlit だけ定数。
            MaterialExpr alpha = graph.Output.IsUnlitGBuffer
                ? new ConstantExpr(1f)
                : Coerce(LowerInput(graph.Output.Alpha), MaterialValueType.Float1, graph.Output);
            // Normal は「接続時のみ」摂動を出す(未接続は頂点法線のまま。ピン既定値 0 を法線にしない)。
            MaterialExpr? normal = unlit ? null : LowerConnectedInput(graph.Output.Normal);
            if (normal != null)
            {
                normal = Coerce(normal, MaterialValueType.Float3, graph.Output);
            }

            // Masked のときだけマスク式とクリップ値を lower する(Opaque の生成ソースは従来とバイト同一 =
            // 既存マテリアルの SourceHash/PSO を動かさない)。クリップ値は well-known Guid のスカラ
            // パラメータとしてブロックに載せる(ソースへ焼かない = 値編集で permutation が増えず、
            // マテリアルインスタンスの override が既存機構のまま効く)。
            MaterialExpr? opacityMask = null;
            MaterialExpr? clipValue = null;
            if (graph.Output.BlendMode == MaterialBlendMode.Masked)
            {
                opacityMask = Coerce(LowerInput(graph.Output.OpacityMask), MaterialValueType.Float1, graph.Output);
                clipValue = new ParamExpr(
                    MaterialParameterIds.OpacityMaskClipValueId,
                    MaterialParameterIds.OpacityMaskClipValueName,
                    MaterialValueType.Float1,
                    graph.Output.OpacityMaskClipValue) { Source = graph.Output };
            }

            // WPO は「接続時のみ」頂点ステージを出す(未接続の生成ソースは従来とバイト同一 =
            // 既存マテリアルの SourceHash/PSO を動かさない)。水は WPO 非対応(頂点変位はエンジン FFT)。
            MaterialExpr? positionOffset =
                graph.Output.BlendMode is MaterialBlendMode.SingleLayerWater or MaterialBlendMode.Decal
                    ? null
                    : LowerConnectedInput(graph.Output.PositionOffset);
            if (positionOffset != null)
            {
                positionOffset = Coerce(positionOffset, MaterialValueType.Float3, graph.Output);
            }

            // SingleLayerWater: 水専用ピンを lower(evalWaterExtras に焼かれる)。他モードでは触らない
            // (生成ソース従来どおり = SourceHash/PSO 不変)。
            MaterialExpr? absorption = null;
            MaterialExpr? refractionStrength = null;
            MaterialExpr? sssStrength = null;
            MaterialExpr? foamColor = null;
            MaterialExpr? foamRoughness = null;
            MaterialExpr? foamMask = null;
            MaterialExpr? specularScale = null;
            MaterialExpr? scatterIntensity = null;
            if (graph.Output.BlendMode == MaterialBlendMode.SingleLayerWater)
            {
                absorption = Coerce(LowerInput(graph.Output.Absorption), MaterialValueType.Float3, graph.Output);
                refractionStrength = Coerce(LowerInput(graph.Output.RefractionStrength), MaterialValueType.Float1, graph.Output);
                sssStrength = Coerce(LowerInput(graph.Output.SssStrength), MaterialValueType.Float1, graph.Output);
                foamColor = Coerce(LowerInput(graph.Output.FoamColor), MaterialValueType.Float3, graph.Output);
                foamRoughness = Coerce(LowerInput(graph.Output.FoamRoughness), MaterialValueType.Float1, graph.Output);
                foamMask = Coerce(LowerInput(graph.Output.FoamMask), MaterialValueType.Float1, graph.Output);
                specularScale = Coerce(LowerInput(graph.Output.SpecularScale), MaterialValueType.Float1, graph.Output);
                scatterIntensity = Coerce(LowerInput(graph.Output.ScatterIntensity), MaterialValueType.Float1, graph.Output);
            }

            // Subsurface(肌): 厚みピンを lower(evalSubsurfaceThickness に焼かれる)。Default / 半透明 / 水では
            // 触らない(生成ソース従来どおり = SourceHash/PSO 不変)。
            MaterialExpr? subsurfaceThickness = null;
            if (graph.Output.IsSubsurfaceActive)
            {
                subsurfaceThickness = Coerce(LowerInput(graph.Output.SubsurfaceThickness), MaterialValueType.Float1, graph.Output);
            }
            // Foliage(植生): 透過量ピンを lower(evalFoliageTranslucency に焼かれる)。他モードでは触らない。
            MaterialExpr? foliageTranslucency = null;
            if (graph.Output.IsFoliageActive)
            {
                foliageTranslucency = Coerce(LowerInput(graph.Output.FoliageTranslucency), MaterialValueType.Float1, graph.Output);
            }
            // Clear Coat: 量/粗さの 2 ピンを lower(evalClearCoat に焼かれる)。他モードでは触らない。
            MaterialExpr? clearCoat = null;
            MaterialExpr? clearCoatRoughness = null;
            if (graph.Output.IsClearCoatActive)
            {
                clearCoat = Coerce(LowerInput(graph.Output.ClearCoat), MaterialValueType.Float1, graph.Output);
                clearCoatRoughness = Coerce(LowerInput(graph.Output.ClearCoatRoughness), MaterialValueType.Float1, graph.Output);
            }

            // マテリアル AO: 接続されているか既定値(1)以外のときだけ lower(evalAmbientOcclusion に焼かれる)。それ以外・Unlit・
            // 半透明/水では触らない(生成ソース従来どおり = SourceHash/PSO 不変)。
            MaterialExpr? ambientOcclusion = null;
            if (graph.Output.IsAmbientOcclusionUsable
                && (graph.ConnectionTo(graph.Output.AmbientOcclusion) != null || graph.Output.AmbientOcclusion.DefaultValue != 1.0f))
            {
                ambientOcclusion = Coerce(LowerInput(graph.Output.AmbientOcclusion), MaterialValueType.Float1, graph.Output);
            }

            // Subsurface Scale(SubsurfaceProfile だけ): 接続されているか既定値(1)以外のときだけ lower(evalSubsurfaceScale に焼かれる)。
            // 未使用なら生成ソースは Subsurface と同じ(SourceHash/PSO 不変)。
            MaterialExpr? subsurfaceScale = null;
            if (graph.Output.IsSubsurfaceProfileActive
                && (graph.ConnectionTo(graph.Output.SubsurfaceScale) != null || graph.Output.SubsurfaceScale.DefaultValue != 1.0f))
            {
                subsurfaceScale = Coerce(LowerInput(graph.Output.SubsurfaceScale), MaterialValueType.Float1, graph.Output);
            }

            string source = Emit(baseColor, roughness, metallic, emissive, alpha, normal, opacityMask, clipValue,
                positionOffset, absorption, refractionStrength, sssStrength, foamColor, foamRoughness,
                foamMask, specularScale, scatterIntensity, subsurfaceThickness, foliageTranslucency,
                clearCoat, clearCoatRoughness, ambientOcclusion, graph.Output.IsUnlitActive, subsurfaceScale,
                graph.Output.IsSubsurfaceProfileActive, graph.Output.IsSpecularAntiAliasingActive);
            // 半透明はモードをソースへ焼き込む: Translucent と Additive の差は forward エントリの
            // alpha 出力だけでグラフ本体には現れないため、これが無いと同一グラフの両モードが
            // SourceHash 衝突を起こし、ランタイム PSO キャッシュ(hash × path)が PS を取り違える。
            // Opaque/Masked のソースは従来とバイト同一 = 既存の SourceHash/PSO を動かさない。
            if (graph.Output.BlendMode is MaterialBlendMode.Translucent or MaterialBlendMode.Additive
                or MaterialBlendMode.SingleLayerWater)
            {
                source += $"// BlendMode: {graph.Output.BlendMode}\n";
            }
            // デカールは書く出力の組がエントリに焼かれる = 組が違えば PS が違う(SourceHash に含める)。
            if (decal)
            {
                source += $"// BlendMode: Decal Writes: {(int)decalWrites}\n";
            }
            ReportDuplicateDisplayNames();
            return new SlangCompileResult
            {
                Source = source,
                BlendMode = graph.Output.BlendMode,
                ShadingModel = graph.Output.IsSubsurfaceProfileActive ? MaterialShadingModel.SubsurfaceProfile
                    : graph.Output.IsSubsurfaceActive ? MaterialShadingModel.Subsurface
                    : graph.Output.IsFoliageActive ? MaterialShadingModel.Foliage
                    : graph.Output.IsClearCoatActive ? MaterialShadingModel.ClearCoat
                    : graph.Output.IsUnlitActive ? MaterialShadingModel.Unlit : MaterialShadingModel.Default,
                UsesVertexStage = positionOffset != null,
                ContextReads = _contextReads,
                // 両面は水以外(半透明も cull None + 裏面の法線反転。LitTranslucency.md §2.4)。
                TwoSided = graph.Output.TwoSided
                    && graph.Output.BlendMode is not (MaterialBlendMode.SingleLayerWater or MaterialBlendMode.Decal),
                TranslucencyAfterDof = graph.Output.IsCompositeAfterDepthOfFieldActive, // 半透明だけ(flags bit3)
                DecalWrites = decalWrites,
                UsesSubsurface = graph.Output.IsSubsurfaceActive,
                UsesSubsurfaceProfileSlot = graph.Output.IsSubsurfaceProfileActive,
                SubsurfaceProfile = graph.Output.IsSubsurfaceProfileActive ? graph.Output.SubsurfaceProfile.Value : default,
                MaterialTypeName = "GeneratedMaterial",
                ParameterTypeName = "GeneratedMaterialParams",
                Diagnostics = new List<MaterialDiagnostic>(_diagnostics),
                Parameters = new List<MaterialParameter>(_params),
                Textures = _textures.ConvertAll(t =>
                {
                    MaterialTextureUvScale.Result scale = _textureUvScale.GetValueOrDefault(t.Id, MaterialTextureUvScale.Result.One);
                    return t with
                    {
                        UvSetMask = _textureUvMask.GetValueOrDefault(t.Id),
                        UvScale = scale.Constant,
                        UvScaleParameter = scale.Parameter,
                    };
                }),
                Collections = new List<MaterialCollectionBinding>(_collections),
                LineToNode = new Dictionary<int, MaterialNode>(_lineToNode),
                // レイトレースは生成 PS を実行できないので、ベースカラーとマスクの式の形を解析して所在だけを記録する。
                RtBaseColor = RtSurfaceAnalysis.AnalyzeColor(baseColor, _textures),
                RtOpacity = opacityMask != null
                    ? RtSurfaceAnalysis.AnalyzeScalar(opacityMask, _textures)
                    : RtSourceAnalysis.Unsupported("Masked ではない"),
            };
        }

        // ===== lower(型チェック込み)=====

        public MaterialExpr LowerInput(NodePin inputPin)
        {
            MaterialConnection? connection = _graph.ConnectionTo(inputPin);
            if (connection == null)
            {
                return new ConstantExpr(inputPin.DefaultValue);
            }
            return LowerOutput(connection.From);
        }

        public MaterialExpr? LowerConnectedInput(NodePin inputPin)
        {
            MaterialConnection? connection = _graph.ConnectionTo(inputPin);
            return connection == null ? null : LowerOutput(connection.From);
        }

        // 出力ピン単位の lower。単一出力は基底式そのまま、複数出力はノードにピン→式を選ばせる
        // (TextureSample の RGB/A 分離等)。ピン単位でメモ化し、同じ出力を共有させる。
        public MaterialExpr LowerOutput(NodePin outputPin)
        {
            if (_loweredOutputs.TryGetValue(outputPin, out MaterialExpr? cached))
            {
                return cached;
            }
            MaterialExpr baseExpr = LowerNode(outputPin.Owner);
            MaterialExpr result = outputPin.Owner.Outputs.Count == 1
                ? baseExpr
                : outputPin.Owner.LowerOutput(outputPin, baseExpr);
            _loweredOutputs[outputPin] = result;
            return result;
        }

        /// <summary>頂点段以外で読んだ画素の文脈を記録する(RT の焼きの近似の印)。</summary>
        private void NoteRead(SurfaceContextReads read)
        {
            if (!_vertexScope)
            {
                _contextReads |= read;
            }
        }

        /// <summary>法線(接線フレーム)を読んだ印を付ける(式の中で使うため空文字を返す)。</summary>
        private string NoteNormalRead()
        {
            NoteRead(SurfaceContextReads.Normal);
            return string.Empty;
        }

        /// <summary>オブジェクトの文脈を読んだ印を付ける(式の中で使うため空文字を返す)。</summary>
        private string NoteObjectRead()
        {
            NoteRead(SurfaceContextReads.Object);
            return string.Empty;
        }

        // Masked は VisBuffer のマスクの PS も焼き、その PS は行列を持たない(MaterialObjectContext.md O5 まで)。経路で許可を変えない。
        private static string ObjectInMaskMessage(string node) =>
            $"{node} は Opacity Mask では使えません(VisBuffer のマスクの評価はオブジェクトの行列を持たない)。";

        /// <summary>UV 直結のテクスチャは EmitExpr(tex.Uv) を通らない(sampleBindless2D(ctx, …) が ctx.uv0 を読む)ので、ここで記録する。</summary>
        private bool NoteTextureUv(TextureSampleExpr tex)
        {
            if (tex.Uv is TexCoordExpr direct)
            {
                NoteRead(direct.Index == 0 ? SurfaceContextReads.Uv0 : SurfaceContextReads.Uv1);
            }
            return true;
        }

        /// <summary>
        /// デカール(Docs/Design/Decal.md §3.1)の出力の検査: 使えないピン(発光・頂点のオフセット・マスク・AO・シェーディングモデル固有・
        /// 水専用)がつながっていたらエラー(黙って捨てない)。書く出力の組を返す(色 / 法線 / 粗さ・金属のどれもつないでいなければエラー)。
        /// </summary>
        private DecalWrites CheckDecalOutputs(MaterialGraph graph)
        {
            ZenEditor.Material.Model.Nodes.MaterialOutputNode output = graph.Output;
            foreach (NodePin pin in output.Inputs)
            {
                if (graph.ConnectionTo(pin) != null && !output.IsInputUsable(pin))
                {
                    Error(output, $"デカールのマテリアルでは {pin.Name} ピンを使えません(使えるのは Base Color / Roughness / Metallic / Normal / Alpha)。");
                }
            }
            if (output.ShadingModel != MaterialShadingModel.Default)
            {
                Error(output, "デカールのマテリアルはシェーディングモデルを持ちません(Shading Model は Default にしてください)。");
            }
            DecalWrites writes = DecalWrites.None;
            if (graph.ConnectionTo(output.BaseColor) != null)
            {
                writes |= DecalWrites.Color;
            }
            if (graph.ConnectionTo(output.Normal) != null)
            {
                writes |= DecalWrites.Normal;
            }
            if (graph.ConnectionTo(output.Roughness) != null || graph.ConnectionTo(output.Metallic) != null)
            {
                writes |= DecalWrites.RoughnessMetallic;
            }
            if (writes == DecalWrites.None)
            {
                Error(output, "デカールのマテリアルが何も書きません(Base Color / Normal / Roughness / Metallic のどれかをつないでください)。");
            }
            return writes;
        }

        public void Error(MaterialNode? node, string message) =>
            _diagnostics.Add(new MaterialDiagnostic(node, DiagnosticSeverity.Error, message));

        private void Warn(MaterialNode? node, string message) =>
            _diagnostics.Add(new MaterialDiagnostic(node, DiagnosticSeverity.Warning, message));

        private MaterialExpr LowerNode(MaterialNode node)
        {
            if (_lowered.TryGetValue(node, out MaterialExpr? expr))
            {
                return expr; // DAG: 同一ノードは 1 度だけ lower(共有)
            }
            expr = node.Lower(this);
            _lowered[node] = expr;
            return expr;
        }

        // 必要なら出力先の型へブロードキャスト/変換。不可なら診断。
        private MaterialExpr Coerce(MaterialExpr expr, MaterialValueType target, MaterialNode? at)
        {
            if (expr.Type == target)
            {
                return expr;
            }
            if (MaterialTypeRules.CanBroadcast(expr.Type, target))
            {
                return new ConvertExpr(expr, target) { Source = expr.Source };
            }
            Error(at, $"型 {expr.Type} を {target} へ変換できません。");
            return new ConvertExpr(expr, target) { Source = expr.Source };
        }

        // ===== emit(IR DAG → Slang)=====

        private StringBuilder _body = new();
        private readonly Dictionary<MaterialExpr, string> _symbols = new();
        private readonly Dictionary<int, MaterialNode> _lineToNode = new();

        // パラメータ(=GeneratedMaterialParams のフィールド)。値はソースに焼かずここへ集める。
        private readonly List<MaterialParameter> _params = new();
        private readonly Dictionary<Guid, MaterialParameter> _paramById = new();

        // テクスチャバインディング(=GeneratedMaterialParams の uint フィールド)。同一 Guid は 1 フィールドへ集約。
        private readonly List<MaterialTextureBinding> _textures = new();
        private readonly Dictionary<Guid, MaterialTextureBinding> _textureById = new();
        // テクスチャ(Guid)ごとの「読む UV の出どころ」の和。同じテクスチャを複数の UV で読めば全部が立つ(MaterialTextureUvSet)。
        private readonly Dictionary<Guid, byte> _textureUvMask = new();
        private readonly Dictionary<Guid, MaterialTextureUvScale.Result> _textureUvScale = new();
        private readonly HashSet<Guid> _normalTextureIds = new(); // Auto の役割推定: Output.Normal へ届くサンプル
        private readonly List<MaterialCollectionBinding> _collections = new();
        private readonly Dictionary<(AssetId, string), MaterialCollectionBinding> _collectionByKey = new();

        // Guid → 由来ノード(表示名重複の警告をノードへ紐づけるため)。
        private readonly Dictionary<Guid, MaterialNode?> _paramSource = new();

        // body は header の行数が確定してから絶対行へ直す(struct のフィールド数で header 長が変わるため)。
        private readonly Dictionary<int, MaterialNode> _bodyLineToNode = new();
        private int _counter;
        private int _bodyLines;
        // 頂点スコープ(evalVertex 本体)を emit 中か。Texture Sample の SampleLevel 切替に使う。
        private bool _vertexScope;
        // マスク(alphaTestPasses 本体)を emit 中か。マスクの評価経路(VisBuffer マスク・影)は視線と法線を持たないので、
        // それらのノードをエラーにする。
        private bool _maskScope;
        // 頂点段以外で読んだ画素の文脈(RT の焼きの近似の印)。
        private SurfaceContextReads _contextReads;

        // Custom ノードの自由関数(登録順に customN と命名し header へ埋め込む)。
        // 登録は式の emit 順 = DAG 走査順で決定的(同じグラフ → 同じソース)。
        private readonly List<(CustomExpr Expr, string Name)> _customFunctions = new();
        private readonly Dictionary<CustomExpr, string> _customNames = new();

        private string ResolveCustom(CustomExpr expr)
        {
            if (_customNames.TryGetValue(expr, out string? name))
            {
                return name; // 同一ノードは 1 関数(ノード lower のメモ化により式も同一)
            }
            name = $"custom{_customFunctions.Count}";
            _customNames[expr] = name;
            _customFunctions.Add((expr, name));
            return name;
        }

        private string Emit(
            MaterialExpr baseColorRoot,
            MaterialExpr roughnessRoot,
            MaterialExpr metallicRoot,
            MaterialExpr emissiveRoot,
            MaterialExpr alphaRoot,
            MaterialExpr? normalRoot,
            MaterialExpr? opacityMaskRoot = null,
            MaterialExpr? clipValueRoot = null,
            MaterialExpr? positionOffsetRoot = null,
            MaterialExpr? absorptionRoot = null,
            MaterialExpr? refractionStrengthRoot = null,
            MaterialExpr? sssStrengthRoot = null,
            MaterialExpr? foamColorRoot = null,
            MaterialExpr? foamRoughnessRoot = null,
            MaterialExpr? foamMaskRoot = null,
            MaterialExpr? specularScaleRoot = null,
            MaterialExpr? scatterIntensityRoot = null,
            MaterialExpr? subsurfaceThicknessRoot = null,
            MaterialExpr? foliageTranslucencyRoot = null,
            MaterialExpr? clearCoatRoot = null,
            MaterialExpr? clearCoatRoughnessRoot = null,
            MaterialExpr? ambientOcclusionRoot = null,
            bool unlit = false,
            MaterialExpr? subsurfaceScaleRoot = null,
            bool subsurfaceProfileSlot = false,
            bool specularAntiAliasing = false)
        {
            _body = new StringBuilder();
            _symbols.Clear();
            _lineToNode.Clear();
            _bodyLineToNode.Clear();
            _params.Clear();
            _paramById.Clear();
            _textures.Clear();
            _collections.Clear();
            _collectionByKey.Clear();
            _textureById.Clear();
            _textureUvMask.Clear();
            _textureUvScale.Clear();
            _paramSource.Clear();
            _customFunctions.Clear();
            _customNames.Clear();
            _counter = 0;
            _bodyLines = 0;
            _contextReads = SurfaceContextReads.None;
            _maskScope = false;

            // ---- WPO: evalVertex の本体を独立スコープで先に出す(alphaTest と同じ流儀。パラメータ/
            //      テクスチャ登録は共有 = パラメータブロックは 1 つ)。頂点ステージには スクリーン微分が
            //      無いため、スコープ中の Texture Sample は SampleLevel(mip 0)版で出す(_vertexScope)。
            string? vertexBody = null;
            Dictionary<int, MaterialNode> vertexLineToNode = new();
            if (positionOffsetRoot != null)
            {
                _vertexScope = true;
                string offset = EmitExpr(positionOffsetRoot);
                _body.AppendLine("    VertexResult vertex;");
                _bodyLines++;
                _body.AppendLine($"    vertex.positionOffsetOS = {offset};  // WPO(オブジェクト空間)");
                _bodyLines++;
                if (positionOffsetRoot.Source != null)
                {
                    _bodyLineToNode[_bodyLines] = positionOffsetRoot.Source;
                }
                _body.AppendLine("    return vertex;");
                _bodyLines++;
                vertexBody = _body.ToString();
                vertexLineToNode = new Dictionary<int, MaterialNode>(_bodyLineToNode);
                _body = new StringBuilder();
                _symbols.Clear();
                _bodyLineToNode.Clear();
                _bodyLines = 0;
                _vertexScope = false;
            }

            // ---- SingleLayerWater: evalWaterExtras の本体を独立スコープで先に出す(WPO/alphaTest と
            //      同じ流儀。パラメータ/テクスチャ登録は共有 = パラメータブロックは 1 つ)。 ----
            string? waterBody = null;
            Dictionary<int, MaterialNode> waterLineToNode = new();
            if (absorptionRoot != null && refractionStrengthRoot != null && sssStrengthRoot != null
                && foamColorRoot != null && foamRoughnessRoot != null
                && foamMaskRoot != null && specularScaleRoot != null && scatterIntensityRoot != null)
            {
                string absorption = EmitExpr(absorptionRoot);
                string refraction = EmitExpr(refractionStrengthRoot);
                string sss = EmitExpr(sssStrengthRoot);
                string foamColor = EmitExpr(foamColorRoot);
                string foamRoughness = EmitExpr(foamRoughnessRoot);
                string foamMask = EmitExpr(foamMaskRoot);
                string specularScale = EmitExpr(specularScaleRoot);
                string scatterIntensity = EmitExpr(scatterIntensityRoot);
                _body.AppendLine("    WaterMaterialExtras extras;");
                _bodyLines++;
                _body.AppendLine($"    extras.absorption = {absorption};");
                _bodyLines++;
                _body.AppendLine($"    extras.refractionStrength = {refraction};");
                _bodyLines++;
                _body.AppendLine($"    extras.sssStrength = {sss};");
                _bodyLines++;
                _body.AppendLine($"    extras.foamColor = {foamColor};");
                _bodyLines++;
                _body.AppendLine($"    extras.foamRoughness = {foamRoughness};");
                _bodyLines++;
                _body.AppendLine($"    extras.foamMask = {foamMask};");
                _bodyLines++;
                _body.AppendLine($"    extras.specularScale = {specularScale};");
                _bodyLines++;
                _body.AppendLine($"    extras.scatterIntensity = {scatterIntensity};");
                _bodyLines++;
                _body.AppendLine("    return extras;");
                _bodyLines++;
                waterBody = _body.ToString();
                waterLineToNode = new Dictionary<int, MaterialNode>(_bodyLineToNode);
                _body = new StringBuilder();
                _symbols.Clear();
                _bodyLineToNode.Clear();
                _bodyLines = 0;
            }

            // ---- Subsurface: evalSubsurfaceThickness の本体を独立スコープで先に出す(alphaTest と同じ流儀。
            //      パラメータ/テクスチャ登録は共有 = パラメータブロックは 1 つ)。 ----
            string? subsurfaceBody = null;
            Dictionary<int, MaterialNode> subsurfaceLineToNode = new();
            if (subsurfaceThicknessRoot != null)
            {
                string thickness = EmitExpr(subsurfaceThicknessRoot);
                _body.AppendLine($"    return saturate({thickness});  // Subsurface(厚み 0 = 薄い / 1 = 厚い)");
                _bodyLines++;
                if (subsurfaceThicknessRoot.Source != null)
                {
                    _bodyLineToNode[_bodyLines] = subsurfaceThicknessRoot.Source;
                }
                subsurfaceBody = _body.ToString();
                subsurfaceLineToNode = new Dictionary<int, MaterialNode>(_bodyLineToNode);
                _body = new StringBuilder();
                _symbols.Clear();
                _bodyLineToNode.Clear();
                _bodyLines = 0;
            }

            // ---- Foliage: evalFoliageTranslucency の本体を独立スコープで先に出す(Subsurface と同じ流儀)。 ----
            string? foliageBody = null;
            Dictionary<int, MaterialNode> foliageLineToNode = new();
            if (foliageTranslucencyRoot != null)
            {
                string translucency = EmitExpr(foliageTranslucencyRoot);
                _body.AppendLine($"    return saturate({translucency});  // Foliage(葉の透過量 0 = 不透過 / 1 = 最大)");
                _bodyLines++;
                if (foliageTranslucencyRoot.Source != null)
                {
                    _bodyLineToNode[_bodyLines] = foliageTranslucencyRoot.Source;
                }
                foliageBody = _body.ToString();
                foliageLineToNode = new Dictionary<int, MaterialNode>(_bodyLineToNode);
                _body = new StringBuilder();
                _symbols.Clear();
                _bodyLineToNode.Clear();
                _bodyLines = 0;
            }

            // ---- Clear Coat: evalClearCoat の本体を独立スコープで先に出す(Foliage と同じ流儀)。x = 量 / y = 粗さ。 ----
            string? clearCoatBody = null;
            Dictionary<int, MaterialNode> clearCoatLineToNode = new();
            if (clearCoatRoot != null && clearCoatRoughnessRoot != null)
            {
                string amount = EmitExpr(clearCoatRoot);
                string coatRoughness = EmitExpr(clearCoatRoughnessRoot);
                _body.AppendLine($"    return float2(saturate({amount}), saturate({coatRoughness}));  // Clear Coat(x = 量 0..1 / y = 粗さ 0..1)");
                _bodyLines++;
                if (clearCoatRoot.Source != null)
                {
                    _bodyLineToNode[_bodyLines] = clearCoatRoot.Source;
                }
                clearCoatBody = _body.ToString();
                clearCoatLineToNode = new Dictionary<int, MaterialNode>(_bodyLineToNode);
                _body = new StringBuilder();
                _symbols.Clear();
                _bodyLineToNode.Clear();
                _bodyLines = 0;
            }

            // ---- マテリアル AO: evalAmbientOcclusion の本体を独立スコープで先に出す(Clear Coat と同じ流儀)。 ----
            string? aoBody = null;
            Dictionary<int, MaterialNode> aoLineToNode = new();
            if (ambientOcclusionRoot != null)
            {
                string ao = EmitExpr(ambientOcclusionRoot);
                _body.AppendLine($"    return saturate({ao});  // マテリアル AO(1 = 遮蔽なし)");
                _bodyLines++;
                if (ambientOcclusionRoot.Source != null)
                {
                    _bodyLineToNode[_bodyLines] = ambientOcclusionRoot.Source;
                }
                aoBody = _body.ToString();
                aoLineToNode = new Dictionary<int, MaterialNode>(_bodyLineToNode);
                _body = new StringBuilder();
                _symbols.Clear();
                _bodyLineToNode.Clear();
                _bodyLines = 0;
            }

            // ---- Subsurface Scale: evalSubsurfaceScale の本体を独立スコープで先に出す(マテリアル AO と同じ流儀)。 ----
            string? subsurfaceScaleBody = null;
            Dictionary<int, MaterialNode> subsurfaceScaleLineToNode = new();
            if (subsurfaceScaleRoot != null)
            {
                string scale = EmitExpr(subsurfaceScaleRoot);
                _body.AppendLine($"    return saturate({scale});  // Subsurface Scale(0 = 既定モデルと同じ / 1 = 肌)");
                _bodyLines++;
                if (subsurfaceScaleRoot.Source != null)
                {
                    _bodyLineToNode[_bodyLines] = subsurfaceScaleRoot.Source;
                }
                subsurfaceScaleBody = _body.ToString();
                subsurfaceScaleLineToNode = new Dictionary<int, MaterialNode>(_bodyLineToNode);
                _body = new StringBuilder();
                _symbols.Clear();
                _bodyLineToNode.Clear();
                _bodyLines = 0;
            }

            // ---- Masked: alphaTestPasses の本体を**独立スコープ**で先に出す(evalSurface とローカル記号を
            //      共有しない = 関数を跨いだ参照を作らない)。パラメータ/テクスチャ登録(_params/_textures)は
            //      共有(パラメータブロックは 1 つ)。discard は生成コードへ焼かない — 消費テンプレート側が
            //      usesAlphaTest でゲートして行う(VisBuffer マスクラスタ PS / G-Buffer / シャドウが同じ
            //      alphaTestPasses を使い、リゾルブは呼ばない=可視性はラスタで確定済みの契約)。
            string? alphaTestBody = null;
            Dictionary<int, MaterialNode> alphaTestLineToNode = new();
            if (opacityMaskRoot != null && clipValueRoot != null)
            {
                _maskScope = true;
                string mask = EmitExpr(opacityMaskRoot);
                _maskScope = false;
                string clip = EmitExpr(clipValueRoot); // ParamExpr → params.pN(インライン)
                _body.AppendLine($"    return !({mask} < {clip});  // Masked(アルファテスト。NaN は不合格側)");
                _bodyLines++;
                if (opacityMaskRoot.Source != null)
                {
                    _bodyLineToNode[_bodyLines] = opacityMaskRoot.Source;
                }
                alphaTestBody = _body.ToString();
                alphaTestLineToNode = new Dictionary<int, MaterialNode>(_bodyLineToNode);
                _body = new StringBuilder();
                _symbols.Clear();
                _bodyLineToNode.Clear();
                _bodyLines = 0;
            }
            string baseColor = EmitExpr(baseColorRoot);
            string roughness = EmitExpr(roughnessRoot);
            string metallic = EmitExpr(metallicRoot);
            string emissive = EmitExpr(emissiveRoot);
            string alpha = EmitExpr(alphaRoot);
            string? normal = normalRoot != null ? EmitExpr(normalRoot) : null;

            bool hasFields = _params.Count > 0 || _textures.Count > 0 || _collections.Count > 0 || subsurfaceProfileSlot;

            var header = new StringBuilder();
            header.AppendLine("// Auto-generated material (Slang)");
            header.AppendLine("import ZnShaders.Scene.ZenMaterial;");
            header.AppendLine();
            // ---- Custom ノードの自由関数(本体の emit 中に登録済み)。コードはユーザ記述のまま
            //      埋め込む(検証は slangc)。行 → ノードを記録し、slangc 診断を由来ノードへ逆引きする。
            //      header は最終ソースの先頭部なので、ここでの行番号 = 絶対行番号。
            foreach ((CustomExpr custom, string functionName) in _customFunctions)
            {
                string signature = string.Join(", ", custom.ParamTypes
                    .Zip(custom.ParamNames, (t, n) => $"{t.SlangType()} {n}"));
                int signatureLine = CountNewlines(header) + 1;
                header.AppendLine($"{custom.Type.SlangType()} {functionName}({signature})  // Custom");
                header.AppendLine("{");
                if (custom.Source != null)
                {
                    _lineToNode[signatureLine] = custom.Source;
                }
                // `return` を含まないコードは式とみなして包む(1 行式の書き味を UE Custom に合わせる)。
                string body = custom.Code.Contains("return", StringComparison.Ordinal)
                    ? custom.Code
                    : $"return ({custom.Code.Trim().TrimEnd(';')});";
                foreach (string line in body.Replace("\r\n", "\n").Split('\n'))
                {
                    int bodyLine = CountNewlines(header) + 1;
                    header.AppendLine($"    {line}");
                    if (custom.Source != null)
                    {
                        _lineToNode[bodyLine] = custom.Source;
                    }
                }
                header.AppendLine("}");
                header.AppendLine();
            }
            header.AppendLine("public struct GeneratedMaterialParams");
            header.AppendLine("{");
            header.AppendLine("// フィールド名は宣言順の連番(p0.. / t0..)。表示名は意図的にここへ出さない —");
            header.AppendLine("// リネームで生成ソースが変わると SourceHash が動き PSO 同一性が壊れるため。");
            header.AppendLine("// 表示名との対応は cook 産物のパラメータ表を参照。");
            if (hasFields)
            {
                // パラメータ値はシェーダに焼かずデータ側(このフィールド=パラメータバッファ)に置く。
                // 同じトポロジなら値が変わってもソースは不変 → permutation が増えない。
                foreach (MaterialParameter p in _params)
                {
                    header.AppendLine($"    public {p.Type.SlangType()} {p.Field};");
                }
                // テクスチャは bindless SRV index(uint)。ランタイムが解決値を書く。
                foreach (MaterialTextureBinding t in _textures)
                {
                    header.AppendLine($"    public uint {t.Field};");
                }
                // Material Parameter Collection の参照欄(uint = コレクションバッファ SRV + レジスタ index)。ランタイムが書く。
                foreach (MaterialCollectionBinding c in _collections)
                {
                    header.AppendLine($"    public uint {c.Field};");
                }
                // サブサーフェスのプロファイルの枠番号(uint。シーンごとの表の枠。ランタイムが書く。既定 0 = 既定のプロファイル)。
                // 欄は常に末尾(cook の BuildParamBlock と同じ並び)。資産の同一性はここに現れない = 差し替えてもソース不変。
                if (subsurfaceProfileSlot)
                {
                    header.AppendLine("    public uint subsurfaceProfileSlot;");
                }
            }
            else
            {
                // Slang の実装差異を避けるため、空の parameter struct にはしない。
                header.AppendLine("    public uint _unused;");
            }
            header.AppendLine("};");
            header.AppendLine();
            header.AppendLine(waterBody != null
                ? "public struct GeneratedMaterial : IWaterMaterial"
                : "public struct GeneratedMaterial : IMaterial");
            header.AppendLine("{");
            header.AppendLine("    typedef GeneratedMaterialParams ParameterType;");
            header.AppendLine();
            header.AppendLine($"    public static const bool usesVertexStage = {(positionOffsetRoot != null ? "true" : "false")};");
            header.AppendLine($"    public static const bool usesAlphaTest = {(opacityMaskRoot != null ? "true" : "false")};");
            header.AppendLine();
            header.AppendLine("    public MaterialSurface evalSurface(SurfaceContext ctx, GeneratedMaterialParams params)");
            header.AppendLine("    {");

            int headerLines = CountNewlines(header); // 本体直前までの行数

            var sb = new StringBuilder();
            sb.Append(header);
            sb.Append(_body);
            sb.AppendLine("    MaterialSurface surface;");
            sb.AppendLine($"    surface.baseColor = {baseColor};");
            // Normal 接続時はタンジェント空間法線([0,1]符号化)を微分 TBN でワールドへ(ZenMaterial.slang)。
            sb.AppendLine(normal != null
                ? $"    surface.normalWS = PerturbNormalFromMap(ctx, {normal});"
                : "    surface.normalWS = ctx.normalWS;");
            sb.AppendLine($"    surface.roughness = {roughness};");
            sb.AppendLine($"    surface.metallic = {metallic};");
            sb.AppendLine($"    surface.emissive = {emissive};");
            sb.AppendLine($"    surface.alpha = {alpha};");
            sb.AppendLine("    return surface;");
            sb.AppendLine("    }");
            int alphaTestStartLines = 0;
            if (alphaTestBody != null)
            {
                sb.AppendLine();
                // 既定実装(IMaterial)のオーバーライドは Slang の `override` 必須。
                sb.AppendLine("    public override bool alphaTestPasses(SurfaceContext ctx, GeneratedMaterialParams params)");
                sb.AppendLine("    {");
                alphaTestStartLines = CountNewlines(sb); // 本体直前までの行数
                sb.Append(alphaTestBody);
                sb.AppendLine("    }");
            }
            int vertexStartLines = 0;
            if (vertexBody != null)
            {
                sb.AppendLine();
                // WPO(頂点ステージ)。既定実装(IMaterial)のオーバーライドは `override` 必須。
                sb.AppendLine("    public override VertexResult evalVertex(VertexContext ctx, GeneratedMaterialParams params)");
                sb.AppendLine("    {");
                vertexStartLines = CountNewlines(sb); // 本体直前までの行数
                sb.Append(vertexBody);
                sb.AppendLine("    }");
            }
            int waterStartLines = 0;
            if (waterBody != null)
            {
                sb.AppendLine();
                // SingleLayerWater の物性(IWaterMaterial。既定実装なし = override 不要)。
                sb.AppendLine("    public WaterMaterialExtras evalWaterExtras(SurfaceContext ctx, GeneratedMaterialParams params)");
                sb.AppendLine("    {");
                waterStartLines = CountNewlines(sb); // 本体直前までの行数
                sb.Append(waterBody);
                sb.AppendLine("    }");
            }
            int subsurfaceStartLines = 0;
            if (subsurfaceBody != null)
            {
                sb.AppendLine();
                // Subsurface の厚み(IMaterial の既定実装 = -1(非対応)のオーバーライド。`override` 必須)。
                sb.AppendLine("    public override float evalSubsurfaceThickness(SurfaceContext ctx, GeneratedMaterialParams params)");
                sb.AppendLine("    {");
                subsurfaceStartLines = CountNewlines(sb); // 本体直前までの行数
                sb.Append(subsurfaceBody);
                sb.AppendLine("    }");
            }
            int foliageStartLines = 0;
            if (foliageBody != null)
            {
                sb.AppendLine();
                // Foliage の透過量(IMaterial の既定実装 = -1(非対応)のオーバーライド。`override` 必須)。
                sb.AppendLine("    public override float evalFoliageTranslucency(SurfaceContext ctx, GeneratedMaterialParams params)");
                sb.AppendLine("    {");
                foliageStartLines = CountNewlines(sb); // 本体直前までの行数
                sb.Append(foliageBody);
                sb.AppendLine("    }");
            }
            int clearCoatStartLines = 0;
            if (clearCoatBody != null)
            {
                sb.AppendLine();
                // Clear Coat の量/粗さ(IMaterial の既定実装 = (-1, 0)(非対応)のオーバーライド。`override` 必須)。
                sb.AppendLine("    public override float2 evalClearCoat(SurfaceContext ctx, GeneratedMaterialParams params)");
                sb.AppendLine("    {");
                clearCoatStartLines = CountNewlines(sb); // 本体直前までの行数
                sb.Append(clearCoatBody);
                sb.AppendLine("    }");
            }
            int aoStartLines = 0;
            if (aoBody != null)
            {
                sb.AppendLine();
                // マテリアル AO(IMaterial の既定実装 = 1(遮蔽なし)のオーバーライド。`override` 必須)。
                sb.AppendLine("    public override float evalAmbientOcclusion(SurfaceContext ctx, GeneratedMaterialParams params)");
                sb.AppendLine("    {");
                aoStartLines = CountNewlines(sb); // 本体直前までの行数
                sb.Append(aoBody);
                sb.AppendLine("    }");
            }
            if (subsurfaceProfileSlot)
            {
                sb.AppendLine();
                // プロファイルの枠番号(IMaterial の既定実装 = 0(既定のプロファイル)のオーバーライド)。
                sb.AppendLine("    public override float evalSubsurfaceProfile(SurfaceContext ctx, GeneratedMaterialParams params)");
                sb.AppendLine("    {");
                sb.AppendLine("        return float(params.subsurfaceProfileSlot);");
                sb.AppendLine("    }");
            }
            int subsurfaceScaleStartLines = 0;
            if (subsurfaceScaleBody != null)
            {
                sb.AppendLine();
                // Subsurface Scale(IMaterial の既定実装 = 1(肌)のオーバーライド。`override` 必須)。
                sb.AppendLine("    public override float evalSubsurfaceScale(SurfaceContext ctx, GeneratedMaterialParams params)");
                sb.AppendLine("    {");
                subsurfaceScaleStartLines = CountNewlines(sb); // 本体直前までの行数
                sb.Append(subsurfaceScaleBody);
                sb.AppendLine("    }");
            }
            if (unlit)
            {
                sb.AppendLine();
                // Unlit(IMaterial の既定実装 = false のオーバーライド。色は evalSurface の emissive)。
                sb.AppendLine("    public override bool isUnlit()");
                sb.AppendLine("    {");
                sb.AppendLine("        return true;");
                sb.AppendLine("    }");
            }
            if (specularAntiAliasing)
            {
                sb.AppendLine();
                // 幾何スペキュラ AA の opt-in(IMaterial の既定実装 = false のオーバーライド。RenderPipeline.md §2-1-b)。
                sb.AppendLine("    public override bool usesSpecularAntiAliasing()");
                sb.AppendLine("    {");
                sb.AppendLine("        return true;");
                sb.AppendLine("    }");
            }
            sb.AppendLine("}");

            // body 相対行 → 絶対行へ(診断のノード逆引き用)。
            foreach (KeyValuePair<int, MaterialNode> kv in _bodyLineToNode)
            {
                _lineToNode[headerLines + kv.Key] = kv.Value;
            }
            foreach (KeyValuePair<int, MaterialNode> kv in alphaTestLineToNode)
            {
                _lineToNode[alphaTestStartLines + kv.Key] = kv.Value;
            }
            foreach (KeyValuePair<int, MaterialNode> kv in vertexLineToNode)
            {
                _lineToNode[vertexStartLines + kv.Key] = kv.Value;
            }
            foreach (KeyValuePair<int, MaterialNode> kv in waterLineToNode)
            {
                _lineToNode[waterStartLines + kv.Key] = kv.Value;
            }
            foreach (KeyValuePair<int, MaterialNode> kv in subsurfaceLineToNode)
            {
                _lineToNode[subsurfaceStartLines + kv.Key] = kv.Value;
            }
            foreach (KeyValuePair<int, MaterialNode> kv in foliageLineToNode)
            {
                _lineToNode[foliageStartLines + kv.Key] = kv.Value;
            }
            foreach (KeyValuePair<int, MaterialNode> kv in clearCoatLineToNode)
            {
                _lineToNode[clearCoatStartLines + kv.Key] = kv.Value;
            }
            foreach (KeyValuePair<int, MaterialNode> kv in aoLineToNode)
            {
                _lineToNode[aoStartLines + kv.Key] = kv.Value;
            }
            foreach (KeyValuePair<int, MaterialNode> kv in subsurfaceScaleLineToNode)
            {
                _lineToNode[subsurfaceScaleStartLines + kv.Key] = kv.Value;
            }
            return sb.ToString();
        }

        private string EmitExpr(MaterialExpr expr)
        {
            if (_symbols.TryGetValue(expr, out string? symbol))
            {
                return symbol; // 共有ノードは記号を再利用
            }

            // 定数・パラメータ・UV はインライン(let を作らない)。パラメータはデータ参照に化ける。
            switch (expr)
            {
                case ConstantExpr c:
                    return Literal(c.Value);
                case ParamExpr p:
                    return $"params.{ResolveParam(p)}";
                case TexCoordExpr texCoord:
                    if (texCoord.Index != 0 && _vertexScope)
                    {
                        // 頂点段のコンテキスト(VertexContext)は UV0 だけを持つ(VertexColorUv1.md §1)。
                        Error(texCoord.Source, "Texture Coordinate (UV1) は Position Offset(頂点段)では使えません。");
                        return "float2(0.0, 0.0)";
                    }
                    NoteRead(texCoord.Index == 0 ? SurfaceContextReads.Uv0 : SurfaceContextReads.Uv1);
                    return texCoord.Index == 0 ? "ctx.uv0" : "ctx.uv1";
                case VertexColorExpr vertexColor:
                    if (_vertexScope)
                    {
                        Error(vertexColor.Source, "Vertex Color は Position Offset(頂点段)では使えません。");
                        return vertexColor.Type switch
                        {
                            MaterialValueType.Float1 => "1.0",
                            MaterialValueType.Float3 => "float3(1.0, 1.0, 1.0)",
                            _ => "float4(1.0, 1.0, 1.0, 1.0)",
                        };
                    }
                    NoteRead(SurfaceContextReads.VertexColor);
                    return vertexColor.Swizzle.Length == 0 ? "ctx.color0" : $"ctx.color0.{vertexColor.Swizzle}";
                case TimeExpr:
                    NoteRead(SurfaceContextReads.Time);
                    return "ctx.time";
                case WorldPositionExpr worldPosition:
                    if (_vertexScope)
                    {
                        Error(worldPosition.Source, "World Position は Position Offset(頂点段)では使えません。");
                        return "float3(0.0, 0.0, 0.0)";
                    }
                    NoteRead(SurfaceContextReads.WorldPosition);
                    return "ctx.positionWS";
                case ViewDirectionExpr viewDirection:
                    if (_vertexScope || _maskScope)
                    {
                        Error(viewDirection.Source, _vertexScope
                            ? "View Direction は Position Offset(頂点段)では使えません。"
                            : "View Direction は Opacity Mask では使えません(影の段では視点が定まらない)。");
                        return "float3(0.0, 0.0, 1.0)";
                    }
                    NoteRead(SurfaceContextReads.ViewDirection);
                    return "ctx.viewDirWS";
                case VertexNormalExpr vertexNormal:
                    if (_vertexScope || _maskScope)
                    {
                        Error(vertexNormal.Source, _vertexScope
                            ? "Vertex Normal は Position Offset(頂点段)では使えません。"
                            : "Vertex Normal は Opacity Mask では使えません(マスクの評価経路は法線を持たない)。");
                        return "float3(0.0, 0.0, 1.0)";
                    }
                    NoteRead(SurfaceContextReads.Normal);
                    return "ctx.normalWS";
                case ObjectPositionExpr objectPosition:
                    if (_maskScope)
                    {
                        Error(objectPosition.Source, ObjectInMaskMessage("Object Position"));
                        return "float3(0.0, 0.0, 0.0)";
                    }
                    NoteRead(SurfaceContextReads.Object);
                    return "ObjectPositionFromLocalToWorld(ctx.localToWorld)";
                case ObjectContextExpr objectContext:
                    if (_maskScope || (_vertexScope && !objectContext.AllowVertex))
                    {
                        Error(objectContext.Source, _maskScope
                            ? ObjectInMaskMessage(objectContext.NodeTitle)
                            : $"{objectContext.NodeTitle} は Position Offset(頂点段)では使えません。");
                        return objectContext.Type == MaterialValueType.Float1 ? "0.0" : "float3(0.0, 0.0, 0.0)";
                    }
                    NoteRead(SurfaceContextReads.Object);
                    return objectContext.Field == "inverseExposure"
                        ? "(1.0 / max(ctx.exposure, 1.0e-8))"
                        : $"ctx.{objectContext.Field}";
                case ObjectTransformExpr { IsTangent: true } tangentTransform when _maskScope || _vertexScope:
                    Error(tangentTransform.Source, _vertexScope
                        ? "Transform Vector の接線空間は Position Offset(頂点段)では使えません(接線フレームは画素の文脈)。"
                        : ObjectInMaskMessage("Transform Vector の接線空間"));
                    return "float3(0.0, 0.0, 0.0)";
                case ObjectTransformExpr objectTransform when _maskScope:
                    Error(objectTransform.Source, ObjectInMaskMessage("Transform"));
                    return "float3(0.0, 0.0, 0.0)";
                case WaterInfoExpr water:
                    // 水情報はエンジンの水テンプレート(WaterMaterial.slang)が充填する = SingleLayerWater 限定。
                    if (_graph == null || _graph.Output.BlendMode != MaterialBlendMode.SingleLayerWater)
                    {
                        Error(water.Source, "Water Info ノードは Blend Mode = Single Layer Water のマテリアルでのみ使えます。");
                        return "0.0";
                    }
                    return $"GetWaterInfo().{water.Field}";
                case ParticleColorExpr particle:
                    // エフェクトの粒用ピクセル段だけが値を詰める(それ以外の段では白 = メッシュに貼っても色は変わらない)。
                    return $"GetParticleInfo().{particle.Field}";
            }

            string code = expr switch
            {
                BinaryExpr b => $"{EmitExpr(b.Left)} {OpString(b.Op)} {EmitExpr(b.Right)}",
                CallExpr call => $"{call.Function}({string.Join(", ", call.Args.Select(EmitExpr))})",
                ConvertExpr cv => ConvertCode(EmitExpr(cv.Operand), cv.Operand.Type, cv.Type),
                // 接線空間は画素の接線フレーム(法線・接線)を読む = 焼きの近似の印は Normal。
                ObjectTransformExpr { IsTangent: true } tt => NoteNormalRead() + $"{tt.Function}(ctx, {EmitExpr(tt.Operand)})",
                ObjectTransformExpr t => NoteObjectRead() + $"{t.Function}(ctx.localToWorld, {EmitExpr(t.Operand)})",
                // UV 未接続(= 素の ctx.uv0)は解析的勾配版(SampleGrad)へ。VisBuffer リゾルブでも三角形境界で
                // ミップ選択が破綻しない。グラフで加工した UV は従来の暗黙微分版(ラスタでは正確・リゾルブでは
                // 近似 = ノード微分か SampleLevel 強制が要る既知の残課題。REAC 2025 Capcom スライド 35 の tier 分け)。
                // 頂点スコープ(evalVertex)には スクリーン微分が存在しないため SampleLevel(mip 0)固定版。
                // キューブ欄(TextureCube Sample): 方向で引く。頂点段は mip 0、表面は暗黙のスクリーン微分(加工 UV の 2D と同じ扱い)。
                TextureSampleExpr { IsCube: true } cube => _vertexScope
                    ? $"sampleBindlessCubeLevel0(params.{ResolveTexture(cube)}, {EmitExpr(cube.Uv)})"
                    : $"sampleBindlessCube(params.{ResolveTexture(cube)}, {EmitExpr(cube.Uv)})",
                TextureSampleExpr tex => NoteTextureUv(tex) && _vertexScope
                    ? $"sampleBindless2DLevel0(params.{ResolveTexture(tex)}, {EmitExpr(tex.Uv)})"
                    : tex.Uv is TexCoordExpr { Index: 0 }
                        ? $"sampleBindless2D(ctx, params.{ResolveTexture(tex)})"
                        // UV1 直結も解析的勾配(リゾルブは uv1Ddx/Ddy を重心の解析的微分で埋める)。
                        : tex.Uv is TexCoordExpr { Index: 1 }
                            ? $"sampleBindless2DGrad(params.{ResolveTexture(tex)}, ctx.uv1, ctx.uv1Ddx, ctx.uv1Ddy)"
                            : $"sampleBindless2D(params.{ResolveTexture(tex)}, {EmitExpr(tex.Uv)})",
                SwizzleExpr sw => $"{EmitExpr(sw.Operand)}.{sw.Mask}",
                // Material Parameter Collection: 参照欄(uint)からレジスタ 1 本(float4)を読む(未解決は 0)。
                CollectionParamExpr col => $"loadCollectionParameter(params.{ResolveCollection(col)})",
                // Custom ノード: 自由関数(header へ埋め込み)の呼び出しに落とす。関数は emit 順に登録。
                CustomExpr cu => $"{ResolveCustom(cu)}({string.Join(", ", cu.Args.Select(EmitExpr))})",
                ConditionalExpr cond =>
                    $"({EmitExpr(cond.Left)} {CompareString(cond.Op)} {EmitExpr(cond.Right)}) ? {EmitExpr(cond.WhenTrue)} : {EmitExpr(cond.WhenFalse)}",
                _ => "0.0",
            };

            symbol = $"n{_counter++}";
            string tag = expr.Source != null ? $"  // {expr.Source.Title}" : string.Empty;
            _body.AppendLine($"    {expr.Type.SlangType()} {symbol} = {code};{tag}");
            _symbols[expr] = symbol;

            // この let の body 相対行 → 由来ノード(後で絶対行へ直す)。
            _bodyLines++;
            if (expr.Source != null)
            {
                _bodyLineToNode[_bodyLines] = expr.Source;
            }
            return symbol;
        }

        // 同一 Guid のパラメータは 1 フィールドへ集約(同一性=Guid。表示名ではない)。
        // フィールド名は**表示名から独立**した宣言順の連番。名前は生成ソースに一切現れないので、
        // リネームしても生成ソースはバイト単位で不変 = SourceHash 不変 = PSO 同一性が保たれる。
        // 表示名 ↔ Guid ↔ フィールドの対応は MaterialCompileArtifact.Parameters が持つ。
        private string ResolveParam(ParamExpr p)
        {
            if (_paramById.TryGetValue(p.Id, out MaterialParameter? existing))
            {
                return existing.Field;
            }
            string field = $"p{_params.Count}";
            var param = new MaterialParameter(p.Id, p.Name, field, p.Type, p.Value);
            _paramById[p.Id] = param;
            _paramSource[p.Id] = p.Source;
            _params.Add(param);
            return field;
        }

        // 同一 Guid のテクスチャは 1 フィールドへ集約。フィールド名は接頭辞が違うのでパラメータと衝突しない。
        // SamplerOverride も**最初に解決されたノード勝ち**(集約キー=Guid。後続ノードの override は捨てる —
        // 同一 Guid は「同じパラメータの複数配置」であり、値が割れたら真実は 1 つに揃えるべきという規約)。
        private string ResolveTexture(TextureSampleExpr t)
        {
            MaterialTextureDimension dimension = t.IsCube ? MaterialTextureDimension.Cube : MaterialTextureDimension.Texture2D;
            _textureUvMask[t.Id] = (byte)(_textureUvMask.GetValueOrDefault(t.Id) | MaterialTextureUvSet.Analyze(t.Uv));
            if (!t.IsCube)
            {
                // UV の倍率(タイリング)。同じテクスチャを複数の倍率で読むなら小さい方(大きく写る読み方)。
                MaterialTextureUvScale.Result scale = MaterialTextureUvScale.Analyze(t.Uv);
                _textureUvScale[t.Id] = _textureUvScale.TryGetValue(t.Id, out MaterialTextureUvScale.Result seen)
                    ? MaterialTextureUvScale.Combine(seen, scale) : scale;
            }
            if (_textureById.TryGetValue(t.Id, out MaterialTextureBinding? existing))
            {
                if (existing.Dimension != dimension)
                {
                    // 1 欄 = 1 つの型の SRV。2D とキューブを同じパラメータにすると、どちらかの関数が誤った型の SRV を読む。
                    Error(t.Source, $"テクスチャパラメータ '{t.Name}' を 2D とキューブの両方で使っています(別のパラメータにしてください)。");
                }
                return existing.Field;
            }
            string field = $"t{_textures.Count}";
            var binding = new MaterialTextureBinding(t.Id, t.Name, field, t.Texture, t.SamplerOverride, ResolveKind(t),
                t.SamplerOverrideV, t.SamplerFilter, dimension);
            _textureById[t.Id] = binding;
            _paramSource[t.Id] = t.Source;
            _textures.Add(binding);
            return field;
        }

        private MaterialTextureKind ResolveKind(TextureSampleExpr t) => t.SamplerKind switch
        {
            Model.Nodes.TextureSamplerKind.Color => MaterialTextureKind.Color,
            Model.Nodes.TextureSamplerKind.Linear => MaterialTextureKind.Linear,
            Model.Nodes.TextureSamplerKind.Normal => MaterialTextureKind.Normal,
            _ => _normalTextureIds.Contains(t.Id) ? MaterialTextureKind.Normal : MaterialTextureKind.Color,
        };

        // Auto の役割推定: Output.Normal から上流へたどって届く Texture Sample を法線欄とする(ノードグラフで判定 =
        // 式の種類に依らない)。関数ノードの内側は見ない(必要なら明示指定する)。
        private void CollectNormalTextures(Model.MaterialGraph graph)
        {
            _normalTextureIds.Clear();
            var visited = new HashSet<Model.MaterialNode>();
            var pending = new Stack<Model.NodePin>();
            pending.Push(graph.Output.Normal);
            while (pending.Count > 0)
            {
                Model.MaterialConnection? connection = graph.ConnectionTo(pending.Pop());
                if (connection == null || !visited.Add(connection.From.Owner))
                {
                    continue;
                }
                Model.MaterialNode node = connection.From.Owner;
                if (node is Model.Nodes.TextureSampleNode sample)
                {
                    _normalTextureIds.Add(sample.ParameterId);
                }
                foreach (Model.NodePin input in node.Inputs)
                {
                    pending.Push(input);
                }
            }
        }

        // 同じ(コレクション, パラメータ名)は 1 欄へ集約。フィールド名は接頭辞 c で他と衝突しない。
        private string ResolveCollection(CollectionParamExpr c)
        {
            (AssetId, string) key = (c.Collection, c.ParameterName ?? string.Empty);
            if (_collectionByKey.TryGetValue(key, out MaterialCollectionBinding? existing))
            {
                return existing.Field;
            }
            if (!c.Collection.IsValid)
            {
                Warn(c.Source, "Collection Parameter にコレクション資産が設定されていません(値は 0 になります)。");
            }
            if (string.IsNullOrEmpty(c.ParameterName))
            {
                Warn(c.Source, "Collection Parameter のパラメータ名が空です(値は 0 になります)。");
            }
            string field = $"c{_collections.Count}";
            var binding = new MaterialCollectionBinding(field, c.Collection, c.ParameterName ?? string.Empty);
            _collectionByKey[key] = binding;
            _collections.Add(binding);
            return field;
        }

        /// <summary>
        /// 表示名の重複を警告する。同一性は Guid なので重複しても生成は破綻しないが、表示名は
        /// スクリプト API(name → Guid 解決)の副索引でもあるため、重複すると引けなくなる。
        /// 意図的な共有は「同じ Guid のパラメータノード」で表現する(同名の別ノードではない)。
        /// </summary>
        private void ReportDuplicateDisplayNames()
        {
            var seen = new Dictionary<string, MaterialNode?>(StringComparer.Ordinal);
            foreach ((string name, MaterialNode? source) in
                _params.Select(p => (p.Name, SourceOf(p.Id)))
                    .Concat(_textures.Select(t => (t.Name, SourceOf(t.Id)))))
            {
                if (seen.ContainsKey(name))
                {
                    Warn(source, $"パラメータの表示名 '{name}' が重複しています。"
                        + "名前でパラメータを引くスクリプト API から一意に解決できません。");
                    continue;
                }
                seen[name] = source;
            }
        }

        private MaterialNode? SourceOf(Guid id) => _paramSource.TryGetValue(id, out MaterialNode? node) ? node : null;

        private static int CountNewlines(StringBuilder sb)
        {
            string s = sb.ToString();
            int count = 0;
            foreach (char c in s)
            {
                if (c == '\n') { count++; }
            }
            return count;
        }

        // 4 桁固定小数を基本とし(既存生成ソースのバイト互換)、それで値が落ちる場合(1e-5 等)だけ
        // 往復精度表記へ切り替える(しきい値のような微小定数が 0.0 に潰れて意味が変わるのを防ぐ)。
        private static string Literal(float value)
        {
            string fixedForm = value.ToString("0.0###", CultureInfo.InvariantCulture);
            if (float.Parse(fixedForm, CultureInfo.InvariantCulture) == value)
            {
                return fixedForm;
            }
            string exact = value.ToString("R", CultureInfo.InvariantCulture).ToLowerInvariant();
            return exact.Contains('.') || exact.Contains('e') ? exact : exact + ".0";
        }

        private static string OpString(BinaryOp op) => op switch
        {
            BinaryOp.Add => "+",
            BinaryOp.Subtract => "-",
            BinaryOp.Multiply => "*",
            BinaryOp.Divide => "/",
            _ => "+",
        };

        private static string CompareString(CompareOp op) => op switch
        {
            CompareOp.Greater => ">",
            CompareOp.GreaterEqual => ">=",
            CompareOp.Less => "<",
            CompareOp.LessEqual => "<=",
            CompareOp.Equal => "==",
            _ => throw new ArgumentOutOfRangeException(nameof(op)),
        };

        private static string ConvertCode(string operand, MaterialValueType from, MaterialValueType to) =>
            from == to ? operand : $"{to.SlangType()}({operand})"; // スカラ → ベクタのブロードキャスト等
    }

    /// <summary>マテリアルが読む画素の文脈(<see cref="SlangCompileResult.ContextReads"/>)。product の印と一致させる。</summary>
    [System.Flags]
    public enum SurfaceContextReads : byte
    {
        None = 0,
        Time = 1 << 0,
        VertexColor = 1 << 1,
        WorldPosition = 1 << 2,
        ViewDirection = 1 << 3,
        Normal = 1 << 4,
        Uv0 = 1 << 5,
        Uv1 = 1 << 6,
        /// <summary>
        /// オブジェクト・ビューの文脈(Object Position / Transform / Bounds / Per-Instance Random / Exposure。
        /// Docs/Design/MaterialObjectContext.md)。焼きでは単位行列・0・露出 1 = 近似。
        /// </summary>
        Object = 1 << 7,
    }
}
