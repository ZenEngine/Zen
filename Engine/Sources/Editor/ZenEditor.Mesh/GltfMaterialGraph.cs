using System;
using System.Linq;
using ZenEditor.Material;
using ZenEditor.Material.Model;
using ZenEditor.Material.Model.Nodes;

namespace ZenEditor.Core.Assets
{
    /// <summary>
    /// glTF のマテリアル(manifest の <c>materialModel = "gltf"</c>)からマテリアルグラフを組む純関数(Docs/Design/GltfFeatureTests.md §5.3)。
    /// 係数 × テクスチャ、alphaMode / doubleSided / emissive / clearcoat / normal scale / KHR_texture_transform / サンプラ。
    /// エンジンで表現できないものは近い方へ寄せ、<c>gap</c> へ既知の差として報告する。テクスチャの解決(取り込み)は呼び出し側
    /// (<see cref="SceneAssetPipeline"/>)が済ませて渡す = ここは入出力だけで決まり、単体テストで固定できる。
    /// </summary>
    public static class GltfMaterialGraph
    {
        /// <summary>役割ごとの解決済みテクスチャ(無効 = 無し)。metallicRoughness は 1 枚(G = roughness / B = metallic)。</summary>
        public sealed record Textures(
            AssetId Albedo = default, AssetId MetallicRoughness = default, AssetId Normal = default, AssetId Emissive = default,
            AssetId Clearcoat = default, AssetId ClearcoatRoughness = default);

        public static MaterialGraph Build(FbxSceneMaterial material, Textures textures, Action<string> gap)
        {
            void Gap(string message) => gap(message);

            var graph = new MaterialGraph();
            MaterialOutputNode output = graph.Output;
            int row = 0;
            (float X, float Y) NextPosition() => (160f, 160f + 220f * row++);

            // テクスチャサンプル 1 つ(サンプラ・UV 変換・UV セットを glTF の参照どおりに。表現できないものは既知の差)。
            TextureSampleNode Sample(AssetId id, string parameter, TextureSamplerKind kind, FbxSceneTextureInfo? info)
            {
                (float x, float y) = NextPosition();
                var sample = new TextureSampleNode
                {
                    Texture = new HardAssetId<Texture2DAsset>(id),
                    ParameterName = parameter,
                    SamplerKind = kind,
                    EditorX = x,
                    EditorY = y,
                };
                graph.Add(sample);
                if (info == null)
                {
                    return sample;
                }
                sample.SamplerOverride = ToSamplerOverride(info.WrapS);
                if (info.WrapS != info.WrapT)
                {
                    Gap($"{parameter}: U/V で違うラップ({info.WrapS}/{info.WrapT})は未対応 → U のラップに統一(段 3)");
                }
                if (info.UsesNearest)
                {
                    Gap($"{parameter}: Nearest フィルタは未対応 → Linear(段 3)");
                }
                if (info.EffectiveTexCoord != 0)
                {
                    Gap($"{parameter}: TEXCOORD_{info.EffectiveTexCoord} は未対応 → UV0 で代用(段 3)");
                }
                if (info.Transform is { } transform)
                {
                    var uv = new TextureCoordinateNode { EditorX = x - 520f, EditorY = y };
                    graph.Add(uv);
                    // KHR_texture_transform: uv' = T · R · S · uv(R は仕様の行列。向きは TextureTransformTest のマーカーで確認)。
                    var custom = new CustomNode
                    {
                        InputsSpec = "UV:float2",
                        OutputType = MaterialValueType.Float2,
                        Code = string.Format(System.Globalization.CultureInfo.InvariantCulture,
                            "float2 s = UV * float2({0:R}, {1:R}); float c = cos({2:R}); float n = sin({2:R}); "
                            + "return float2(c * s.x + n * s.y, -n * s.x + c * s.y) + float2({3:R}, {4:R});",
                            At(transform.Scale, 0, 1f), At(transform.Scale, 1, 1f),
                            transform.Rotation, At(transform.Offset, 0, 0f), At(transform.Offset, 1, 0f)),
                        EditorX = x - 260f,
                        EditorY = y,
                    };
                    graph.Add(custom);
                    graph.Connect(uv.Outputs[0], custom.Inputs[0]);
                    graph.Connect(custom.Outputs[0], sample.Inputs.First(p => p.Name == "UV"));
                }
                return sample;
            }

            ConstantNode Constant(float value)
            {
                (float x, float y) = NextPosition();
                var node = new ConstantNode { Value = value, EditorX = x - 260f, EditorY = y };
                graph.Add(node);
                return node;
            }

            NodePin Multiply(NodePin a, NodePin b)
            {
                (float x, float y) = NextPosition();
                var node = new MultiplyNode { EditorX = x + 260f, EditorY = y };
                graph.Add(node);
                graph.Connect(a, node.Inputs[0]);
                graph.Connect(b, node.Inputs[1]);
                return node.Outputs[0];
            }

            static NodePin Pin(MaterialNode node, string pinName) => node.Outputs.First(p => p.Name == pinName);
            static float At(float[] values, int index, float fallback) => values.Length > index ? values[index] : fallback;

            // ---- ブレンド・両面 ----
            switch (material.AlphaMode)
            {
                case "MASK":
                    output.BlendMode = MaterialBlendMode.Masked;
                    output.OpacityMaskClipValue = material.AlphaCutoff;
                    break;
                case "BLEND":
                    output.BlendMode = MaterialBlendMode.Translucent;
                    Gap("alphaMode BLEND: 半透明は Unlit 限定(ライティング無し。段 3)");
                    break;
            }
            output.TwoSided = material.DoubleSided;

            // ---- BaseColor / Alpha ----
            float[] factor = material.BaseColor;
            float Factor(int index, float fallback) => factor.Length > index ? factor[index] : fallback;
            var colorFactor = new Vector3Node { X = Factor(0, 1f), Y = Factor(1, 1f), Z = Factor(2, 1f) };
            (colorFactor.EditorX, colorFactor.EditorY) = NextPosition();
            graph.Add(colorFactor);
            float alphaFactor = Factor(3, 1f);
            AssetId albedoId = textures.Albedo;
            NodePin? alpha = null;
            if (albedoId.IsValid)
            {
                TextureSampleNode albedo = Sample(albedoId, "BaseColor", TextureSamplerKind.Color, material.TextureInfo("albedo"));
                bool unitColor = Factor(0, 1f) == 1f && Factor(1, 1f) == 1f && Factor(2, 1f) == 1f;
                graph.Connect((unitColor ? Pin(albedo, "RGB") : Multiply(colorFactor.Outputs[0], Pin(albedo, "RGB"))),
                    output.BaseColor);
                alpha = alphaFactor == 1f ? Pin(albedo, "A") : Multiply(Constant(alphaFactor).Outputs[0], Pin(albedo, "A"));
            }
            else
            {
                graph.Connect(colorFactor.Outputs[0], output.BaseColor);
                alpha = Constant(alphaFactor).Outputs[0];
            }
            if (output.BlendMode == MaterialBlendMode.Masked)
            {
                graph.Connect(alpha!, output.OpacityMask);
            }
            else if (output.BlendMode == MaterialBlendMode.Translucent)
            {
                graph.Connect(alpha!, output.Alpha);
            }

            // ---- Metallic / Roughness(係数 × テクスチャ G / B) ----
            output.Roughness.DefaultValue = material.Roughness;
            output.Metallic.DefaultValue = material.Metallic;
            AssetId metallicRoughnessId = textures.MetallicRoughness;
            if (metallicRoughnessId.IsValid)
            {
                TextureSampleNode mr = Sample(metallicRoughnessId, "MetallicRoughness", TextureSamplerKind.Linear,
                    material.TextureInfo("roughness"));
                NodePin roughness = Pin(mr, SceneAssetPipeline.ChannelPinName(material.RoughnessChannel));
                NodePin metallic = Pin(mr, SceneAssetPipeline.ChannelPinName(material.MetallicChannel));
                graph.Connect((material.Roughness == 1f ? roughness : Multiply(Constant(material.Roughness).Outputs[0], roughness)),
                    output.Roughness);
                graph.Connect((material.Metallic == 1f ? metallic : Multiply(Constant(material.Metallic).Outputs[0], metallic)),
                    output.Metallic);
            }

            // ---- Normal(scale ≠ 1 は復号 → XY×scale → 正規化 → 再符号化。§5.3) ----
            AssetId normalId = textures.Normal;
            // scale 0 = 平らな法線: サンプルしない(Normal ピン未接続 = 頂点法線)。式に通すと t=±1 の画素で normalize(0) になる。
            if (normalId.IsValid && material.NormalScale != 0f)
            {
                TextureSampleNode normal = Sample(normalId, "Normal", TextureSamplerKind.Normal, material.TextureInfo("normal"));
                if (material.NormalScale == 1f)
                {
                    graph.Connect(Pin(normal, "RGB"), output.Normal);
                }
                else
                {
                    (float x, float y) = NextPosition();
                    var scaled = new CustomNode
                    {
                        InputsSpec = "T:float3",
                        OutputType = MaterialValueType.Float3,
                        Code = string.Format(System.Globalization.CultureInfo.InvariantCulture,
                            "float2 t = T.xy * 2.0 - 1.0; float z = sqrt(saturate(1.0 - dot(t, t))); "
                            + "float3 n = normalize(float3(t * {0:R}, z)); return float3(n.xy * 0.5 + 0.5, 1.0);",
                            material.NormalScale),
                        EditorX = x + 260f,
                        EditorY = y,
                    };
                    graph.Add(scaled);
                    graph.Connect(Pin(normal, "RGB"), scaled.Inputs[0]);
                    graph.Connect(scaled.Outputs[0], output.Normal);
                }
            }

            // ---- Emissive(係数 × 強さ × テクスチャ) ----
            float[] emissive = material.Emissive;
            float strength = material.EmissiveStrength;
            float E(int index) => (emissive.Length > index ? emissive[index] : 0f) * strength;
            bool hasEmissiveFactor = E(0) != 0f || E(1) != 0f || E(2) != 0f;
            AssetId emissiveId = textures.Emissive;
            if (hasEmissiveFactor)
            {
                var emissiveFactor = new Vector3Node { X = E(0), Y = E(1), Z = E(2) };
                (emissiveFactor.EditorX, emissiveFactor.EditorY) = NextPosition();
                graph.Add(emissiveFactor);
                NodePin emissiveColor = emissiveFactor.Outputs[0];
                if (emissiveId.IsValid)
                {
                    TextureSampleNode emissiveSample = Sample(emissiveId, "Emissive", TextureSamplerKind.Color,
                        material.TextureInfo("emissive"));
                    emissiveColor = Multiply(emissiveColor, Pin(emissiveSample, "RGB"));
                }
                graph.Connect(emissiveColor, output.Emissive);
                if (output.BlendMode is MaterialBlendMode.Opaque or MaterialBlendMode.Masked)
                {
                    Gap("emissive: 不透明マテリアルのエミッシブは描画されない(G-Buffer に置き場が無い。段 3)");
                }
            }

            // ---- Clear coat(量 = 係数 × R、粗さ = 係数 × G) ----
            if (material.HasClearcoat)
            {
                if (output.BlendMode is MaterialBlendMode.Opaque or MaterialBlendMode.Masked)
                {
                    output.ShadingModel = MaterialShadingModel.ClearCoat;
                }
                else
                {
                    Gap("clearcoat: 半透明マテリアルではクリアコートは効かない");
                }
                NodePin coat = Constant(material.Clearcoat).Outputs[0];
                AssetId coatId = textures.Clearcoat;
                if (coatId.IsValid)
                {
                    TextureSampleNode coatSample = Sample(coatId, "ClearCoat", TextureSamplerKind.Linear, material.TextureInfo("clearcoat"));
                    coat = Multiply(coat, Pin(coatSample, SceneAssetPipeline.ChannelPinName(material.ClearcoatChannel)));
                }
                graph.Connect(coat, output.ClearCoat);
                NodePin coatRoughness = Constant(material.ClearcoatRoughness).Outputs[0];
                AssetId coatRoughnessId = textures.ClearcoatRoughness;
                if (coatRoughnessId.IsValid)
                {
                    TextureSampleNode coatRoughnessSample = Sample(coatRoughnessId, "ClearCoatRoughness", TextureSamplerKind.Linear,
                        material.TextureInfo("clearcoatRoughness"));
                    coatRoughness = Multiply(coatRoughness, Pin(coatRoughnessSample, SceneAssetPipeline.ChannelPinName(material.ClearcoatRoughnessChannel)));
                }
                graph.Connect(coatRoughness, output.ClearCoatRoughness);
            }

            // ---- エンジンに入口が無いもの(運ぶだけ) ----
            if (!string.IsNullOrEmpty(material.OcclusionTexture))
            {
                Gap("occlusionTexture: AO テクスチャは未対応(段 3)");
            }
            if (material.Unlit)
            {
                Gap("KHR_materials_unlit: Unlit のシェーディングは未対応(段 3)");
            }
            foreach (string message in material.Unsupported)
            {
                Gap(message);
            }
            return graph;
        }

        /// <summary>glTF の wrap(GL 列挙値)→ TextureSampleNode のアドレス上書き。</summary>
        internal static TextureSamplerOverride ToSamplerOverride(int wrap) => wrap switch
        {
            FbxSceneTextureInfo.ClampToEdge => TextureSamplerOverride.Clamp,
            FbxSceneTextureInfo.MirroredRepeat => TextureSamplerOverride.Mirror,
            _ => TextureSamplerOverride.Wrap,
        };
    }
}
