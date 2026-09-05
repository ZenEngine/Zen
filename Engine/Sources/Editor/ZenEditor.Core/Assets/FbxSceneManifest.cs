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

        /// <summary>
        /// シーンの骨格 .znasset ファイル名(スキン無しソースは空。AdoptedAssets のキー)。
        /// クリップと骨格の関係はここが唯一の出どころ — 採用後は ImportGroupIndex が永続化する
        /// (AnimClip product は pathHash しか持たないため)。
        /// </summary>
        [JsonPropertyName("skeleton")] public string Skeleton { get; set; } = string.Empty;

        /// <summary>骨格に付随するアニメクリップ(スキン無しソースは空)。</summary>
        [JsonPropertyName("clips")] public List<FbxSceneClip> Clips { get; set; } = new();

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

    /// <summary>アニメクリップ 1 本(クリップ名+ツール出力 .znasset ファイル名=AdoptedAssets のキー)。</summary>
    public sealed class FbxSceneClip
    {
        [JsonPropertyName("name")] public string Name { get; set; } = string.Empty;
        [JsonPropertyName("file")] public string File { get; set; } = string.Empty;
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

        /// <summary>
        /// roughness テクスチャのサンプルチャネル("r"/"g"/"b"/"a")。glTF は metallicRoughness を
        /// 1 枚に G=roughness / B=metallic とパックするため、Gltf2Asset が "g"/"b" を書く。
        /// キー無し(FBX manifest)は既定 "r" = 従来挙動不変。
        /// </summary>
        [JsonPropertyName("roughnessChannel")] public string RoughnessChannel { get; set; } = "r";

        /// <summary>metallic テクスチャのサンプルチャネル(<see cref="RoughnessChannel"/> と同様)。</summary>
        [JsonPropertyName("metallicChannel")] public string MetallicChannel { get; set; } = "r";
    }

    /// <summary>
    /// ノードのジオメトリ artifact 記述(一時輸送物)。C# は拡張子でなく**この記述**で扱う —
    /// codec/version は blob 自身の magic/version と突き合わせて検証する。
    /// </summary>
    public sealed class FbxSceneGeometry
    {
        /// <summary>出力ディレクトリ相対パス(例 "geometry/0000.bin")。Content Browser には現れない。</summary>
        [JsonPropertyName("file")] public string File { get; set; } = string.Empty;

        /// <summary>"static" / "skinned"。</summary>
        [JsonPropertyName("kind")] public string Kind { get; set; } = string.Empty;

        [JsonPropertyName("codec")] public string Codec { get; set; } = string.Empty;

        [JsonPropertyName("version")] public int Version { get; set; }
    }

    public sealed class FbxSceneNode
    {
        [JsonPropertyName("name")] public string Name { get; set; } = string.Empty;

        /// <summary>ジオメトリ artifact(メッシュノードのみ)。最終 .znasset は C# composer が作る。</summary>
        [JsonPropertyName("geometry")] public FbxSceneGeometry? Geometry { get; set; }

        /// <summary>
        /// 追加 LOD(LOD1..)の geometry artifact(skinned のみ・<see cref="Geometry"/>=LOD0)。
        /// composer が 1 つの SkinnedMeshAsset の LOD bulk として束ねる(Docs/Design/SkinnedMeshLod.md)。
        /// </summary>
        [JsonPropertyName("lods")] public List<FbxSceneGeometry> Lods { get; set; } = new();

        [JsonPropertyName("translation")] public float[] Translation { get; set; } = { 0, 0, 0 };

        /// <summary>クォータニオン x, y, z, w。</summary>
        [JsonPropertyName("rotation")] public float[] Rotation { get; set; } = { 0, 0, 0, 1 };

        [JsonPropertyName("scale")] public float[] Scale { get; set; } = { 1, 1, 1 };

        /// <summary>materialSlot 順のマテリアル名(<see cref="FbxSceneManifest.Materials"/> の Name を引く)。</summary>
        [JsonPropertyName("materials")] public List<string> Materials { get; set; } = new();

        [JsonPropertyName("skinned")] public bool Skinned { get; set; }

        /// <summary>skinned 時のスケルトン .znasset ファイル名(ツール出力名=AdoptedAssets のキー)。</summary>
        [JsonPropertyName("skeleton")] public string Skeleton { get; set; } = string.Empty;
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
    /// シーンインポート(FBX → geometry artifact 群 + skeleton/clip .znasset + マニフェスト)の成果。
    /// <see cref="AdoptedAssets"/> はツール出力ファイル名 → 採用後の仮想パス(skeleton/clip のみ。
    /// メッシュは C# composer が組む)。**一時ディレクトリを compose 完了まで保持**するため IDisposable —
    /// 呼び出し側は geometry を読み終えたら Dispose すること(シーン全体を byte[] で保持しない)。
    /// </summary>
    public sealed class SceneImportOutcome : IDisposable
    {
        public FbxSceneManifest? Manifest { get; init; }
        public required IReadOnlyDictionary<string, string> AdoptedAssets { get; init; }

        /// <summary>このインポートに使った設定(<see cref="SceneImportOptions"/> 等)。合成側がマテリアル/テクスチャの可否に使う。null = 既定。</summary>
        public object? Options { get; init; }

        /// <summary>ツール出力の一時ディレクトリ(geometry artifact の親)。Dispose で削除。</summary>
        public required string TempDirectory { get; init; }

        private const uint GeometryMagic = 0x49474D5Au; // 'ZMGI'(ImportedMeshGeometry)
        // C++ kImportedMeshGeometryVersion のミラー。v2 = StaticMeshVertex 48B(MikkTSpace tangent 追加)。
        private const int GeometryVersion = 2;

        /// <summary>
        /// geometry artifact を 1 メッシュぶん読む。manifest 記述(codec/version/kind)と
        /// blob 自身のヘッダを両方検証する(不一致 = false・fail-loud)。
        /// </summary>
        public bool TryReadGeometry(FbxSceneGeometry geometry, out byte[] bytes)
        {
            bytes = Array.Empty<byte>();
            if (geometry.Codec != "ImportedMeshGeometry" || geometry.Version != GeometryVersion)
            {
                return false;
            }
            string path = Path.Combine(TempDirectory, geometry.File);
            try
            {
                bytes = File.ReadAllBytes(path);
            }
            catch (IOException)
            {
                return false;
            }
            if (bytes.Length < 8
                || BitConverter.ToUInt32(bytes, 0) != GeometryMagic
                || BitConverter.ToUInt16(bytes, 4) != GeometryVersion)
            {
                return false;
            }
            ushort kind = BitConverter.ToUInt16(bytes, 6); // 1=static / 2=skinned
            return geometry.Kind switch
            {
                "static" => kind == 1,
                "skinned" => kind == 2,
                _ => false,
            };
        }

        /// <summary>
        /// ノードの追加 LOD(LOD1..)geometry を読めた分だけ順に返す(個数任意)。
        /// 読めなかった LOD の警告は呼び出し側の責務 — 戻り値の Count と node.Lods.Count を比べる。
        /// </summary>
        public List<byte[]> ReadLodGeometries(FbxSceneNode node)
        {
            var lods = new List<byte[]>();
            foreach (FbxSceneGeometry lod in node.Lods)
            {
                if (TryReadGeometry(lod, out byte[] bytes))
                {
                    lods.Add(bytes);
                }
            }
            return lods;
        }

        public void Dispose()
        {
            try { Directory.Delete(TempDirectory, recursive: true); } catch (IOException) { }
        }
    }
}
