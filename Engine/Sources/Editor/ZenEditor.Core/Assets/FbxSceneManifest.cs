using System;
using System.Collections.Generic;
using System.IO;
using System.Text.Json;
using System.Text.Json.Serialization;

namespace ZenEditor.Core.Assets
{
    /// <summary>
    /// Zen-Fbx2Asset が per-node インポート時に出力するシーンマニフェスト(scene.json)。
    /// Import Into Level がこれを読み、エンティティ生成(配置 transform)とマテリアル復元
    /// (係数+テクスチャ参照 → MaterialAsset)を行う。座標系は FBX のまま、単位は
    /// **インポータ側で m へ変換済み**(頂点・translation とも。Zen の規約 1 unit = 1 m)。
    /// UnitScaleFactor は変換に使った元 FBX の係数の記録であり、再適用しないこと。
    /// </summary>
    public sealed class FbxSceneManifest
    {
        [JsonPropertyName("source")] public string Source { get; set; } = string.Empty;
        [JsonPropertyName("unitScaleFactor")] public double UnitScaleFactor { get; set; } = 1.0;
        /// <summary>インポータが頂点/translation に適用済みの m 変換係数(記録のみ。再適用しないこと)。</summary>
        [JsonPropertyName("appliedMetersPerUnit")] public double AppliedMetersPerUnit { get; set; } = 1.0;
        [JsonPropertyName("materials")] public List<FbxSceneMaterial> Materials { get; set; } = new();
        [JsonPropertyName("nodes")] public List<FbxSceneNode> Nodes { get; set; } = new();
        [JsonPropertyName("lights")] public List<FbxSceneLight> Lights { get; set; } = new();

        public const string FileName = "scene.json";

        public static FbxSceneManifest? TryLoad(string path)
        {
            try
            {
                if (!File.Exists(path))
                {
                    return null;
                }
                return JsonSerializer.Deserialize<FbxSceneManifest>(File.ReadAllText(path));
            }
            catch (Exception ex) when (ex is JsonException or IOException)
            {
                return null;
            }
        }
    }

    public sealed class FbxSceneMaterial
    {
        [JsonPropertyName("name")] public string Name { get; set; } = string.Empty;
        [JsonPropertyName("baseColor")] public float[] BaseColor { get; set; } = { 0.8f, 0.8f, 0.8f };
        [JsonPropertyName("roughness")] public float Roughness { get; set; } = 0.8f;
        [JsonPropertyName("metallic")] public float Metallic { get; set; }
        [JsonPropertyName("albedoTexture")] public string AlbedoTexture { get; set; } = string.Empty;
        [JsonPropertyName("albedoTextureRelative")] public string AlbedoTextureRelative { get; set; } = string.Empty;
        [JsonPropertyName("normalTexture")] public string NormalTexture { get; set; } = string.Empty;
        [JsonPropertyName("normalTextureRelative")] public string NormalTextureRelative { get; set; } = string.Empty;
        [JsonPropertyName("roughnessTexture")] public string RoughnessTexture { get; set; } = string.Empty;
        [JsonPropertyName("roughnessTextureRelative")] public string RoughnessTextureRelative { get; set; } = string.Empty;
        [JsonPropertyName("metallicTexture")] public string MetallicTexture { get; set; } = string.Empty;
        [JsonPropertyName("metallicTextureRelative")] public string MetallicTextureRelative { get; set; } = string.Empty;
    }

    public sealed class FbxSceneNode
    {
        [JsonPropertyName("name")] public string Name { get; set; } = string.Empty;

        /// <summary>ツールが出力した .znasset のファイル名(採用後の仮想パス解決キー)。</summary>
        [JsonPropertyName("file")] public string File { get; set; } = string.Empty;

        [JsonPropertyName("translation")] public float[] Translation { get; set; } = { 0, 0, 0 };

        /// <summary>クォータニオン x, y, z, w。</summary>
        [JsonPropertyName("rotation")] public float[] Rotation { get; set; } = { 0, 0, 0, 1 };

        [JsonPropertyName("scale")] public float[] Scale { get; set; } = { 1, 1, 1 };

        /// <summary>materialSlot 順のマテリアル名(<see cref="FbxSceneManifest.Materials"/> の Name を引く)。</summary>
        [JsonPropertyName("materials")] public List<string> Materials { get; set; } = new();
    }

    /// <summary>
    /// FBX ライト(Import Into Level が PointLight/DirectionalLightComponent を生成する)。
    /// <see cref="Type"/>: 0=point / 1=directional / 2=spot(現状はスポット未実装のため point 扱い)。
    /// 位置/回転は m 変換済み・FBX 座標系のまま。<see cref="Radius"/> は減衰半径(m。0=エディタ既定)。
    /// </summary>
    public sealed class FbxSceneLight
    {
        [JsonPropertyName("name")] public string Name { get; set; } = string.Empty;
        [JsonPropertyName("type")] public int Type { get; set; }
        [JsonPropertyName("translation")] public float[] Translation { get; set; } = { 0, 0, 0 };
        [JsonPropertyName("rotation")] public float[] Rotation { get; set; } = { 0, 0, 0, 1 };
        [JsonPropertyName("color")] public float[] Color { get; set; } = { 1, 1, 1 };
        [JsonPropertyName("intensity")] public float Intensity { get; set; } = 1f;
        [JsonPropertyName("radius")] public float Radius { get; set; }
        [JsonPropertyName("innerAngle")] public float InnerAngle { get; set; }
        [JsonPropertyName("outerAngle")] public float OuterAngle { get; set; }
    }

    /// <summary>
    /// シーンインポート(FBX → メッシュ群 + マニフェスト)の成果。
    /// <see cref="AdoptedAssets"/> はツール出力ファイル名 → 採用後の仮想パス。
    /// </summary>
    public sealed class SceneImportOutcome
    {
        public FbxSceneManifest? Manifest { get; init; }
        public required IReadOnlyDictionary<string, string> AdoptedAssets { get; init; }
    }
}
