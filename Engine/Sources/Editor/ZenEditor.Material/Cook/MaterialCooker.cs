using System.Collections.Generic;
using ZenEditor.Core.Assets;
using ZenEditor.Core.Serialization;
using ZenEditor.Material.Model;
using ZenEditor.Material.Model.Nodes;

namespace ZenEditor.Material.Cook
{
    /// <summary>
    /// マテリアル(.material)を、ランタイムの固定 <c>GpuMaterial</c> に落ちる中間形式へ cook する(MVP)。
    /// 生成 Slang は使わず、グラフの Material Output 直結ノードを固定PBRへ還元する:
    /// BaseColor(定数/Vector/テクスチャ)・Roughness/Metallic(定数)。対応外は既定+警告。
    ///
    /// 出力 payload = <see cref="CookedMaterial"/> を <b>tagged binary(ZTBS)</b>で直列化したもの。
    /// C++ 側は <c>ParseTaggedBinary</c> で同じ形式を読む(生バイト固定形式でなく C#/C++ 共通の直列化)。
    /// </summary>
    public sealed class MaterialCooker : AssetCooker<MaterialAsset>
    {
        public MaterialCooker(IAssetTypeRegistry types) : base(types) { }

        public override AssetCookResult Cook(MaterialAsset asset, AssetCookContext context)
        {
            var warnings = new List<string>();
            Reduced r = Reduce(asset.ToGraph(), warnings);

            var cooked = new CookedMaterial
            {
                BaseColorR = r.R,
                BaseColorG = r.G,
                BaseColorB = r.B,
                BaseColorA = r.A,
                Roughness = r.Roughness,
                Metallic = r.Metallic,
                AlbedoTexLow = r.AlbedoTex.Low,
                AlbedoTexHigh = r.AlbedoTex.High,
            };
            // cooked は全フィールドを書く(既定差分を切る)ので、ランタイムは常に名前で引ける。
            byte[] payload = new TaggedBinarySerializer().SerializeRuntime(
                cooked, new TaggedBinarySerializerOptions { OmitDefaultValues = false });

            if (!AssetFile.TryReadHeader(context.AssetFilePath, out AssetFileHeader src))
            {
                return AssetCookResult.Fail($"Could not read source header '{context.AssetFilePath}'.");
            }
            var header = new AssetFileHeader
            {
                AssetId = src.AssetId,
                AssetTypeId = src.AssetTypeId,
                SchemaVersion = 1,
            };
            AssetFile.Save(context.OutputPath, header, payload);
            // cooked が参照するアセット(albedo テクスチャ)を宣言する。cook-on-resolve(SceneSync)が
            // これを辿って依存の RegisterAssetPath も送る(ランタイムの Guid→SRV 解決に必要)。
            System.Collections.Generic.IReadOnlyList<AssetId> dependencies = r.AlbedoTex.IsValid
                ? new[] { r.AlbedoTex }
                : System.Array.Empty<AssetId>();
            return AssetCookResult.Ok(dependencies, warnings.ToArray());
        }

        private readonly record struct Reduced(
            float R, float G, float B, float A, float Roughness, float Metallic, AssetId AlbedoTex);

        private static Reduced Reduce(MaterialGraph graph, List<string> warnings)
        {
            MaterialOutputNode o = graph.Output;
            (float r, float g, float b, float a) = ReduceColor(graph, o.BaseColor, warnings);
            float rough = ReduceScalar(graph, o.Roughness, "Roughness", warnings);
            float metal = ReduceScalar(graph, o.Metallic, "Metallic", warnings);
            AssetId albedo = ReduceAlbedoTexture(graph, o.BaseColor);
            return new Reduced(r, g, b, a, rough, metal, albedo);
        }

        // BaseColor 入力を固定 RGBA へ。定数/Vector はそのまま、テクスチャは白(色はテクスチャ由来)。
        private static (float, float, float, float) ReduceColor(MaterialGraph g, NodePin pin, List<string> w)
        {
            MaterialConnection? c = g.ConnectionTo(pin);
            if (c == null)
            {
                float d = pin.DefaultValue;
                return (d, d, d, 1f);
            }
            switch (c.From.Owner)
            {
                case Vector3Node v: return (v.X, v.Y, v.Z, 1f);
                case Vector4Node v: return (v.X, v.Y, v.Z, v.W);
                case ConstantNode k: return (k.Value, k.Value, k.Value, 1f);
                case TextureSampleNode: return (1f, 1f, 1f, 1f);
                default:
                    w.Add($"BaseColor: 固定cook非対応ノード '{c.From.Owner.Title}' → 白で代用。");
                    return (1f, 1f, 1f, 1f);
            }
        }

        private static float ReduceScalar(MaterialGraph g, NodePin pin, string name, List<string> w)
        {
            MaterialConnection? c = g.ConnectionTo(pin);
            if (c == null)
            {
                return pin.DefaultValue;
            }
            if (c.From.Owner is ConstantNode k)
            {
                return k.Value;
            }
            w.Add($"{name}: 固定cook非対応ノード '{c.From.Owner.Title}' → 既定 {pin.DefaultValue} で代用。");
            return pin.DefaultValue;
        }

        // BaseColor がテクスチャサンプル直結なら、その参照テクスチャ Guid を albedo に。
        private static AssetId ReduceAlbedoTexture(MaterialGraph g, NodePin baseColor)
        {
            MaterialConnection? c = g.ConnectionTo(baseColor);
            return c?.From.Owner is TextureSampleNode t ? t.Texture.Value : AssetId.Empty;
        }
    }
}
