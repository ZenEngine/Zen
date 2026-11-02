using System;
using System.Collections.Generic;
using ZenEditor.Material.Model;
using ZenEditor.Mathematics;

namespace ZenEditor.Material.Compiler
{
    /// <summary>
    /// レイトレースで読む値(ベースカラー / マスク)の所在(<c>MaterialProductRtSource</c> の C# 側)。
    /// 生成 PS はレイから実行できないので、lower 済みの式が「テクスチャ(高々 1 つ)× 動的係数(高々 1 つ)× 頂点カラー(高々 1 つ)
    /// × 定数倍率」の形のときだけ <see cref="Supported"/> になる(Docs/Design/RayTracing.md §2.1)。
    /// </summary>
    public sealed record RtSourceAnalysis
    {
        public static RtSourceAnalysis Unsupported(string reason) => new() { Supported = false, Reason = reason };

        public bool Supported { get; init; }

        /// <summary>テクスチャ表(<see cref="SlangCompileResult.Textures"/>)の index。-1 = テクスチャ項無し。</summary>
        public int TextureIndex { get; init; } = -1;

        /// <summary>テクスチャの成分(マスク: 0..3)。ベースカラーは rgb 固定で 0。</summary>
        public int TextureChannel { get; init; }

        /// <summary>サンプルする UV(0 = UV0 / 1 = UV1)。</summary>
        public int UvSet { get; init; }

        /// <summary>動的係数のパラメータ。<see cref="Guid.Empty"/> = 無し。</summary>
        public Guid FactorParameterId { get; init; }

        /// <summary>動的係数として読む先頭成分(パラメータのベクトル内 0..3)。</summary>
        public int FactorComponent { get; init; }

        /// <summary>読む成分数(1 = スカラ / 3 = rgb)。0 = 動的係数無し。</summary>
        public int FactorComponentCount { get; init; }

        /// <summary>定数項の積(マスクは X だけ使う)。</summary>
        public Vector3 ConstantScale { get; init; } = new(1.0f, 1.0f, 1.0f);

        /// <summary>
        /// 頂点カラーを掛ける(マスク = <c>color0.a</c> / ベースカラー = <c>color0.rgb</c>)。glTF の取り込み(COLOR_0 を持つメッシュ)が
        /// BaseColor と Alpha に掛ける形(GltfMaterialGraph)。
        /// </summary>
        public bool VertexColor { get; init; }

        /// <summary>受けなかった理由(診断表示用)。</summary>
        public string? Reason { get; init; }
    }

    /// <summary>
    /// BaseColor / OpacityMask の式をレイトレース用に解析する。乗算を項へ平坦化し、各項を
    /// テクスチャ項(<c>Tex(uv).c</c> / <c>Tex(uv).rgb</c>、UV は UV0/UV1 素通し)・動的係数項(<see cref="ParamExpr"/> とその成分)・
    /// 頂点カラー項(マスク = <c>color0.a</c> / ベースカラー = <c>color0.rgb</c>)・定数項(<see cref="ConstantExpr"/> / <c>float3(定数×3)</c>)へ
    /// 分類する。それ以外の項・テクスチャ 2 つ以上・動的係数 2 つ以上・頂点カラー 2 つ以上は受けない。
    /// </summary>
    public static class RtSurfaceAnalysis
    {
        /// <summary>スカラ(マスク)の式を解析する。</summary>
        public static RtSourceAnalysis AnalyzeScalar(MaterialExpr? expr, IReadOnlyList<MaterialTextureBinding> textures)
            => Analyze(expr, textures, vector: false);

        /// <summary>ベクトル(ベースカラー、Float3)の式を解析する。</summary>
        public static RtSourceAnalysis AnalyzeColor(MaterialExpr? expr, IReadOnlyList<MaterialTextureBinding> textures)
            => Analyze(expr, textures, vector: true);

        private static RtSourceAnalysis Analyze(MaterialExpr? expr, IReadOnlyList<MaterialTextureBinding> textures, bool vector)
        {
            if (expr == null)
            {
                return RtSourceAnalysis.Unsupported("式が無い");
            }
            var terms = new List<MaterialExpr>();
            Flatten(expr, terms);

            int textureIndex = -1;
            int textureChannel = 0;
            int uvSet = 0;
            Guid factorId = Guid.Empty;
            int factorComponent = 0;
            int factorCount = 0;
            Vector3 scale = new(1.0f, 1.0f, 1.0f);
            bool vertexColor = false;

            foreach (MaterialExpr term in terms)
            {
                if (IsVertexColor(term, vector))
                {
                    if (vertexColor)
                    {
                        return RtSourceAnalysis.Unsupported("頂点カラーの項が 2 つ以上ある");
                    }
                    vertexColor = true;
                    continue;
                }
                if (TryTexture(term, vector, out Guid textureId, out int channel, out int uv))
                {
                    if (textureIndex >= 0)
                    {
                        return RtSourceAnalysis.Unsupported("テクスチャ項が 2 つ以上ある");
                    }
                    textureIndex = IndexOfTexture(textures, textureId);
                    if (textureIndex < 0)
                    {
                        return RtSourceAnalysis.Unsupported("テクスチャがテクスチャ表に無い");
                    }
                    if (textureIndex >= 0xFF)
                    {
                        return RtSourceAnalysis.Unsupported("テクスチャ表の 255 番目以降は所在に書けない");
                    }
                    textureChannel = channel;
                    uvSet = uv;
                }
                else if (TryParameter(term, vector, out Guid parameterId, out int component, out int count))
                {
                    if (factorCount != 0)
                    {
                        return RtSourceAnalysis.Unsupported("動的係数(パラメータ)が 2 つ以上ある");
                    }
                    factorId = parameterId;
                    factorComponent = component;
                    factorCount = count;
                }
                else if (TryConstant(term, out Vector3 constant))
                {
                    scale = new Vector3(scale.X * constant.X, scale.Y * constant.Y, scale.Z * constant.Z);
                }
                else
                {
                    return RtSourceAnalysis.Unsupported($"受けない項({term.GetType().Name})がある");
                }
            }

            return new RtSourceAnalysis
            {
                Supported = true,
                TextureIndex = textureIndex,
                TextureChannel = vector ? 0 : textureChannel,
                UvSet = uvSet,
                FactorParameterId = factorId,
                FactorComponent = factorComponent,
                FactorComponentCount = factorCount,
                ConstantScale = vector ? scale : new Vector3(scale.X, 1.0f, 1.0f),
                VertexColor = vertexColor,
            };
        }

        /// <summary>
        /// 頂点カラー項: マスク(スカラ)は <c>color0.a</c>、ベースカラー(ベクトル)は <c>color0.rgb</c> だけ(実行時が掛ける成分)。
        /// <c>color0.r</c> などの別の成分は受けない(呼び側で「受けない項」になる)。
        /// </summary>
        private static bool IsVertexColor(MaterialExpr term, bool vector)
        {
            string swizzle;
            switch (term)
            {
                case VertexColorExpr color:
                    swizzle = color.Swizzle;
                    break;
                case SwizzleExpr { Operand: VertexColorExpr { Swizzle: "" } } outer:
                    swizzle = outer.Mask;
                    break;
                default:
                    return false;
            }
            return vector ? IsRgb(swizzle) : swizzle is "a" or "w";
        }

        /// <summary>乗算を項へ平坦化する(型変換 = スカラのブロードキャストは素通し)。</summary>
        private static void Flatten(MaterialExpr expr, List<MaterialExpr> terms)
        {
            switch (expr)
            {
                case BinaryExpr { Op: BinaryOp.Multiply } binary:
                    Flatten(binary.Left, terms);
                    Flatten(binary.Right, terms);
                    break;
                case ConvertExpr convert:
                    Flatten(convert.Operand, terms);
                    break;
                default:
                    terms.Add(expr);
                    break;
            }
        }

        /// <summary>テクスチャ項: <c>Tex(uv).c</c>(スカラ)/ <c>Tex(uv).rgb</c>(ベクトル)。UV は TexCoord 素通しだけ。</summary>
        private static bool TryTexture(MaterialExpr term, bool vector, out Guid textureId, out int channel, out int uvSet)
        {
            textureId = Guid.Empty;
            channel = 0;
            uvSet = 0;
            if (term is not SwizzleExpr { Operand: TextureSampleExpr sample } swizzle || sample.Uv is not TexCoordExpr texCoord)
            {
                return false;
            }
            if (vector)
            {
                if (!IsRgb(swizzle.Mask))
                {
                    return false;
                }
            }
            else
            {
                if (swizzle.Mask.Length != 1 || !TryComponent(swizzle.Mask[0], out channel))
                {
                    return false;
                }
            }
            if (texCoord.Index is < 0 or > 1)
            {
                return false;
            }
            textureId = sample.Id;
            uvSet = texCoord.Index;
            return true;
        }

        /// <summary>
        /// 動的係数項: スカラパラメータ(1 成分)、ベクトルパラメータの 1 成分、ベースカラーなら rgb(3 成分)も可。
        /// スカラはベクトルの式でもよい(rgb へのブロードキャスト = Flatten が型変換を外している)。
        /// </summary>
        private static bool TryParameter(MaterialExpr term, bool vector, out Guid parameterId, out int component, out int count)
        {
            parameterId = Guid.Empty;
            component = 0;
            count = 0;
            switch (term)
            {
                case ParamExpr { Type: MaterialValueType.Float1 } scalar:
                    parameterId = scalar.Id;
                    count = 1;
                    return true;
                case ParamExpr { Type: MaterialValueType.Float3 or MaterialValueType.Float4 } whole when vector:
                    parameterId = whole.Id; // ベクトルパラメータを rgb として読む(先頭 3 成分)
                    count = 3;
                    return true;
                case SwizzleExpr { Operand: ParamExpr parameter } swizzle:
                    if (swizzle.Mask.Length == 1 && TryComponent(swizzle.Mask[0], out int single))
                    {
                        parameterId = parameter.Id;
                        component = single;
                        count = 1;
                        return true;
                    }
                    if (vector && IsRgb(swizzle.Mask))
                    {
                        parameterId = parameter.Id;
                        count = 3;
                        return true;
                    }
                    return false;
                default:
                    return false;
            }
        }

        /// <summary>定数項: スカラ定数(全成分へ)/ <c>float3(定数×3)</c> / <c>float4(定数×4)</c>(先頭 3 成分)。</summary>
        private static bool TryConstant(MaterialExpr term, out Vector3 value)
        {
            value = new Vector3(1.0f, 1.0f, 1.0f);
            switch (term)
            {
                case ConstantExpr constant:
                    value = new Vector3(constant.Value, constant.Value, constant.Value);
                    return true;
                case CallExpr { Function: "float3" or "float4" } call
                    when call.Args.Count >= 3 && call.Args[0] is ConstantExpr x && call.Args[1] is ConstantExpr y && call.Args[2] is ConstantExpr z:
                    if (call.Function == "float4" && (call.Args.Count < 4 || call.Args[3] is not ConstantExpr))
                    {
                        return false;
                    }
                    value = new Vector3(x.Value, y.Value, z.Value);
                    return true;
                case SwizzleExpr { Operand: CallExpr inner } swizzle when IsRgb(swizzle.Mask):
                    return TryConstant(inner, out value);
                default:
                    return false;
            }
        }

        private static bool IsRgb(string mask) => mask is "rgb" or "xyz";

        private static bool TryComponent(char c, out int component)
        {
            component = c switch
            {
                'r' or 'x' => 0,
                'g' or 'y' => 1,
                'b' or 'z' => 2,
                'a' or 'w' => 3,
                _ => -1,
            };
            return component >= 0;
        }

        private static int IndexOfTexture(IReadOnlyList<MaterialTextureBinding> textures, Guid id)
        {
            for (int i = 0; i < textures.Count; i++)
            {
                if (textures[i].Id == id)
                {
                    return i;
                }
            }
            return -1;
        }
    }
}
