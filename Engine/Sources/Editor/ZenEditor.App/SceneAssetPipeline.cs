using System;
using System.Collections.Generic;
using System.IO;
using System.Linq;
using System.Threading.Tasks;
using ZenEditor.Core.Assets;
using ZenEditor.Core.Services;
using ZenEditor.Material;
using ZenEditor.Material.Model;
using ZenEditor.Material.Model.Nodes;

namespace ZenEditor.App
{
    /// <summary>
    /// シーン(FBX)アセット合成パイプラインの実装(<see cref="ISceneAssetPipeline"/>)。
    /// Import Into Level から抽出した共有部: テクスチャ解決 → MaterialAsset 復元 → メッシュ組み立て
    /// (composer。skinned は Skeleton 参照込み)+ ImportGroupIndex への SkinnedMesh 候補追記。
    /// エンティティ配置は含まない — コンテンツブラウザの FBX インポートでもこのまま使える。
    /// </summary>
    internal sealed class SceneAssetPipeline : ISceneAssetPipeline
    {
        private readonly IAssetImportService _importService; // テクスチャ取り込み(単一ファイル経路)
        private readonly IAssetRegistry _registry;
        private readonly IContentStore _content;
        private readonly IContentMount _mount; // 再インポート上書き(in-place マージ)の実パス解決
        private readonly IAssetManager _manager;
        private readonly ISceneMeshComposer _meshComposer;
        private readonly AssetSerializer _serializer;
        private readonly IImportGroupIndex _importGroups;
        private readonly ILogService _log;

        public SceneAssetPipeline(
            IAssetImportService importService,
            IAssetRegistry registry,
            IContentStore content,
            IContentMount mount,
            IAssetManager manager,
            ISceneMeshComposer meshComposer,
            AssetSerializer serializer,
            IImportGroupIndex importGroups,
            ILogService log)
        {
            _importService = importService;
            _registry = registry;
            _content = content;
            _mount = mount;
            _manager = manager;
            _meshComposer = meshComposer;
            _serializer = serializer;
            _importGroups = importGroups;
            _log = log;
        }

        /// <summary>
        /// 対象フォルダに同名アセットが既にあれば実体を返す(再インポート上書きの突き合わせ。
        /// ファイル名は <see cref="AssetNaming.SanitizeFileName"/> 適用後で比較)。
        /// </summary>
        private bool TryFindExisting(string folderVirtual, string fileName,
            out string existingVirtual, out string existingReal)
        {
            existingVirtual = string.Empty;
            existingReal = string.Empty;
            if (!_content.FolderExists(folderVirtual))
            {
                return false;
            }
            foreach (string virtualPath in _content.EnumerateFiles(folderVirtual))
            {
                string tail = virtualPath[(virtualPath.LastIndexOf('/') + 1)..];
                if (string.Equals(tail, fileName, StringComparison.OrdinalIgnoreCase)
                    && _mount.TryResolve(virtualPath, out string real)
                    && !string.IsNullOrEmpty(real) && File.Exists(real))
                {
                    existingVirtual = virtualPath;
                    existingReal = real;
                    return true;
                }
            }
            return false;
        }

        public async Task<SceneAssetComposeResult> ComposeAsync(
            SceneImportOutcome outcome, string sourceAbsolutePath, string folderVirtual,
            IProgressHandle? progress)
        {
            var result = new SceneAssetComposeResult();
            FbxSceneManifest? manifest = outcome.Manifest;
            if (manifest == null)
            {
                return result; // マニフェスト無し = 合成対象なし(skeleton/clip の採用だけで完結)
            }

            // 順序が本質: slot 名 → MaterialAsset の対応を知ってからメッシュ(オーサリング型)を組む。
            // インポート設定(ダイアログ/台帳): マテリアル生成 OFF はスロット名だけ(未割当)、テクスチャ OFF は定数色。
            var options = outcome.Options as SceneImportOptions;
            Dictionary<string, AssetId> materialIds = options is { ImportMaterials: false }
                ? new Dictionary<string, AssetId>(StringComparer.Ordinal)
                : await CreateMaterialsAsync(manifest, sourceAbsolutePath, folderVirtual, progress,
                    importTextures: options?.ImportTextures ?? true);
            foreach ((string name, AssetId id) in materialIds)
            {
                result.MaterialIdsByName[name] = id;
            }
            ComposeMeshAssets(outcome, manifest, materialIds, folderVirtual, progress, result);
            return result;
        }

        /// <summary>
        /// メッシュ(オーサリング型)を組み立てる: geometry artifact + slot 名 → MaterialAsset 対応から
        /// StaticMeshAsset/SkinnedMeshAsset を構築し content へ書く(composer が GUID 採番・
        /// ImportMap は Visitor 機械生成)。1 メッシュずつ読み・組み・解放する。
        /// </summary>
        private void ComposeMeshAssets(
            SceneImportOutcome outcome, FbxSceneManifest manifest,
            Dictionary<string, AssetId> materialIds, string folderVirtual, IProgressHandle? progress,
            SceneAssetComposeResult result)
        {
            var skinnedBySkeleton = new Dictionary<AssetId, List<AssetId>>(); // プレビューメッシュ候補の索引追記用
            int total = manifest.Nodes.Count;
            int index = 0;
            foreach (FbxSceneNode node in manifest.Nodes)
            {
                progress?.Report("メッシュを組み立て中…", ++index, total);
                if (node.Geometry == null || result.MeshIdsByGeometryFile.ContainsKey(node.Geometry.File))
                {
                    continue;
                }
                if (!outcome.TryReadGeometry(node.Geometry, out byte[] geometry))
                {
                    _log.Log(LogLevel.Error,
                        $"FBX import: geometry artifact が読めません: {node.Geometry.File}(codec/version 不一致 or 破損)",
                        category: "LogImport");
                    continue;
                }

                var slots = new List<(string ImportedName, AssetId Material)>(node.Materials.Count);
                foreach (string materialName in node.Materials)
                {
                    slots.Add((materialName,
                        materialIds.TryGetValue(materialName, out AssetId materialId) ? materialId : default));
                }

                // skinned はスケルトン必須(採用済み .znasset を索引から引く)。
                AssetId skeleton = default;
                if (node.Skinned
                    && outcome.AdoptedAssets.TryGetValue(node.Skeleton, out string? skeletonVirtual)
                    && _registry.TryGetAsset(skeletonVirtual, out AssetRecord skeletonRecord))
                {
                    skeleton = skeletonRecord.AssetId;
                }

                // 離散 LOD(LOD1..。個数任意。skinned のみ。SkinnedMeshLod.md)。読めた分だけ束ねる。
                IReadOnlyList<byte[]>? geometryLods = null;
                if (node.Skinned && node.Lods.Count > 0)
                {
                    List<byte[]> lods = outcome.ReadLodGeometries(node);
                    if (lods.Count < node.Lods.Count)
                    {
                        _log.Log(LogLevel.Warning,
                            $"FBX import: '{node.Name}' の LOD artifact {node.Lods.Count - lods.Count} 個が" +
                            $"読めません(破損)。読めた分だけ束ねます",
                            category: "LogImport");
                    }
                    geometryLods = lods.Count > 0 ? lods : null;
                }
                // 再インポート(同名アセットが既にある)は in-place マージ: AssetId・ユーザーの
                // マテリアル割当を保持したまま geometry(LOD 込み)を差し替える。「name 2」重複は作らない。
                AssetId? id = null;
                string meshFileName = AssetNaming.SanitizeFileName(node.Name + AssetFile.Extension);
                if (TryFindExisting(folderVirtual, meshFileName, out _, out string existingReal))
                {
                    if (_meshComposer.MergeReimport(existingReal, geometry, node.Materials, geometryLods)
                        && AssetFile.TryReadHeader(existingReal, out AssetFileHeader mergedHeader))
                    {
                        id = mergedHeader.AssetId;
                    }
                    else
                    {
                        _log.Log(LogLevel.Warning,
                            $"FBX import: 既存メッシュ '{meshFileName}' の in-place マージに失敗。新規採用へフォールバックします",
                            category: "LogImport");
                    }
                }
                id ??= _meshComposer.ComposeInto(
                    folderVirtual, meshFileName, node.Name, geometry, node.Skinned, skeleton, slots,
                    geometryLods);
                if (id is { } meshId)
                {
                    result.MeshIdsByGeometryFile[node.Geometry.File] = meshId;
                    if (node.Skinned && skeleton.IsValid)
                    {
                        (skinnedBySkeleton.TryGetValue(skeleton, out List<AssetId>? list)
                            ? list
                            : skinnedBySkeleton[skeleton] = new List<AssetId>()).Add(meshId);
                    }
                }
                else
                {
                    _log.Log(LogLevel.Error,
                        $"FBX import: メッシュ組み立てに失敗: {node.Name}", category: "LogImport");
                }
            }
            // SkinnedMesh は composer が後から組む(採用時点では存在しない)ため、ここで索引へ追記する。
            foreach ((AssetId skeleton, List<AssetId> meshes) in skinnedBySkeleton)
            {
                _importGroups.AddSkinnedMeshes(skeleton, meshes);
            }
        }

        // ===== マテリアル復元 =====

        /// <summary>マニフェストのマテリアル定義から MaterialAsset(.znasset)を生成する。名前 → AssetId を返す。</summary>
        private async Task<Dictionary<string, AssetId>> CreateMaterialsAsync(
            FbxSceneManifest manifest, string sourcePath, string folderVirtual, IProgressHandle? progress,
            bool importTextures = true)
        {
            string sourceDir = Path.GetDirectoryName(sourcePath) ?? ".";
            uint textureTypeId = AssetTypeKey.Of(typeof(Texture2DAsset));

            // 既存テクスチャアセットの再利用表(ファイル名ステム → AssetId)。再インポートの重複を避ける。
            var textureByStem = new Dictionary<string, AssetId>(StringComparer.OrdinalIgnoreCase);
            foreach (AssetRecord record in _registry.Enumerate())
            {
                if (record.TypeId == textureTypeId)
                {
                    textureByStem.TryAdd(Path.GetFileNameWithoutExtension(record.Path), record.AssetId);
                }
            }

            var materialIds = new Dictionary<string, AssetId>(StringComparer.Ordinal);
            int total = manifest.Materials.Count;
            int index = 0;
            foreach (FbxSceneMaterial material in manifest.Materials)
            {
                progress?.Report("マテリアルを復元中…(テクスチャ取り込み)", ++index, total);
                if (string.IsNullOrEmpty(material.Name) || materialIds.ContainsKey(material.Name))
                {
                    continue;
                }

                // 再インポート: 同名 M_ アセットが既にあれば再利用する(ユーザー編集済みの可能性が
                // あるグラフを上書きしない。割当保持は composer の slot マージ側が担う)。
                string materialFileName = AssetNaming.SanitizeFileName("M_" + material.Name + AssetFile.Extension);
                if (TryFindExisting(folderVirtual, materialFileName, out _, out string existingMaterialReal)
                    && AssetFile.TryReadHeader(existingMaterialReal, out AssetFileHeader existingMaterialHeader)
                    && existingMaterialHeader.AssetId.IsValid)
                {
                    materialIds[material.Name] = existingMaterialHeader.AssetId;
                    continue;
                }

                // 役割ごとに圧縮を指定する(sRGB は Compression から導出=BaseColor のみ sRGB)。
                // 色=BC1/BC3、法線=BC5、ラフネス/メタリック=パックマスク(PackedMask)。
                // Import Textures OFF: 参照を解決しない(既存の再利用もしない)= 係数だけのマテリアル。
                AssetId albedoId = default, normalId = default, roughnessId = default, metallicId = default;
                if (importTextures)
                {
                    albedoId = await ResolveTextureAsync(
                        sourceDir, folderVirtual, textureByStem, material.AlbedoTexture, material.AlbedoTextureRelative,
                        compression: TextureCompression.BaseColor);
                    normalId = await ResolveTextureAsync(
                        sourceDir, folderVirtual, textureByStem, material.NormalTexture, material.NormalTextureRelative,
                        compression: TextureCompression.NormalMap);
                    roughnessId = await ResolveTextureAsync(
                        sourceDir, folderVirtual, textureByStem, material.RoughnessTexture, material.RoughnessTextureRelative,
                        compression: TextureCompression.PackedMask);
                    metallicId = await ResolveTextureAsync(
                        sourceDir, folderVirtual, textureByStem, material.MetallicTexture, material.MetallicTextureRelative,
                        compression: TextureCompression.PackedMask);
                }

                // グラフ構築: Albedo テクスチャがあれば TextureSample.RGB → BaseColor、
                // 無ければ Vector3(baseColor 係数)→ BaseColor。Roughness/Metallic もテクスチャがあれば
                // TextureSample.R(単一チャネル・linear)→ ピンへ接続、無ければピン既定値へフォールバック。
                var graph = new MaterialGraph();
                graph.Output.Roughness.DefaultValue = material.Roughness;
                graph.Output.Metallic.DefaultValue = material.Metallic;
                if (albedoId.IsValid)
                {
                    var sample = new TextureSampleNode
                    {
                        Texture = new AssetId<Texture2DAsset>(albedoId),
                        ParameterName = "Albedo",
                        EditorX = 160,
                        EditorY = 160,
                    };
                    graph.Add(sample);
                    graph.Connect(sample.Outputs.First(p => p.Name == "RGB"), graph.Output.BaseColor);
                }
                else
                {
                    float[] color = material.BaseColor;
                    var constant = new Vector3Node
                    {
                        X = color.Length > 0 ? color[0] : 0.8f,
                        Y = color.Length > 1 ? color[1] : 0.8f,
                        Z = color.Length > 2 ? color[2] : 0.8f,
                        EditorX = 160,
                        EditorY = 160,
                    };
                    graph.Add(constant);
                    graph.Connect(constant.Outputs[0], graph.Output.BaseColor);
                }
                // ノーマルマップ: Output.Normal へ接続(生成コードが微分 TBN でワールドへ変換する)。
                if (normalId.IsValid)
                {
                    var normalSample = new TextureSampleNode
                    {
                        Texture = new AssetId<Texture2DAsset>(normalId),
                        ParameterName = "Normal",
                        EditorX = 160,
                        EditorY = 360,
                    };
                    graph.Add(normalSample);
                    graph.Connect(normalSample.Outputs.First(p => p.Name == "RGB"), graph.Output.Normal);
                }
                // ラフネス/メタリック: スカラ(linear)なので単一チャネルを対応ピンへ接続する。
                // チャネルは manifest 指定(glTF の metallicRoughness は G=roughness / B=metallic パック。
                // FBX はキー無し=既定 "r")。テクスチャは linear データなので色空間変換は不要。
                if (roughnessId.IsValid)
                {
                    var roughnessSample = new TextureSampleNode
                    {
                        Texture = new AssetId<Texture2DAsset>(roughnessId),
                        ParameterName = "Roughness",
                        EditorX = 160,
                        EditorY = 560,
                    };
                    graph.Add(roughnessSample);
                    graph.Connect(
                        roughnessSample.Outputs.First(p => p.Name == ChannelPinName(material.RoughnessChannel)),
                        graph.Output.Roughness);
                }
                if (metallicId.IsValid)
                {
                    var metallicSample = new TextureSampleNode
                    {
                        Texture = new AssetId<Texture2DAsset>(metallicId),
                        ParameterName = "Metallic",
                        EditorX = 160,
                        EditorY = 760,
                    };
                    graph.Add(metallicSample);
                    graph.Connect(
                        metallicSample.Outputs.First(p => p.Name == ChannelPinName(material.MetallicChannel)),
                        graph.Output.Metallic);
                }

                var asset = new MaterialAsset
                {
                    Graph = MaterialGraphDocument.FromGraph(graph),
                };
                // AssetId は自前採番(索引の反映を待たずに参照へ使える)。cook はランタイム解決時に走る。
                AssetId id = AssetId.New();
                byte[] bytes = _serializer.Write(asset, id, editorMetadata: null);
                if (_content.TryWriteAsset(folderVirtual, "M_" + material.Name + AssetFile.Extension, bytes, out _))
                {
                    materialIds[material.Name] = id;
                }
            }
            return materialIds;
        }

        /// <summary>
        /// manifest のチャネル指定("r"/"g"/"b"/"a")→ TextureSampleNode の出力ピン名。
        /// 不明値は "R"(FBX manifest のキー無し既定と同じ挙動)。
        /// </summary>
        private static string ChannelPinName(string? channel) => channel?.ToUpperInvariant() switch
        {
            "G" => "G",
            "B" => "B",
            "A" => "A",
            _ => "R",
        };

        /// <summary>
        /// FBX が参照するテクスチャを AssetId へ解決する。既存アセット(ファイル名ステム一致)を優先し、
        /// 無ければ実ファイル(絶対 → FBX 相対 → FBX 隣のファイル名)を探してインポートする。
        /// </summary>
        private async Task<AssetId> ResolveTextureAsync(
            string sourceDir, string folderVirtual, Dictionary<string, AssetId> textureByStem,
            string absolute, string relative, TextureCompression compression)
        {
            string fileName = Path.GetFileName(!string.IsNullOrEmpty(relative) ? relative : absolute);
            if (string.IsNullOrEmpty(fileName))
            {
                return default; // テクスチャ参照なし
            }

            string stem = Path.GetFileNameWithoutExtension(fileName);
            if (textureByStem.TryGetValue(stem, out AssetId existing))
            {
                // 既存(共有 or 再インポート)テクスチャも役割どおりの圧縮へ矯正する。
                // 変更するとソース payload が変わり、cook-on-resolve が自動で焼き直す。
                await ApplyTextureRoleAsync(existing, compression);
                return existing;
            }

            // オーサリング時の絶対パスは大抵無効なので、FBX 起点の相対を優先的に探す。
            // 拡張子は参照どおり → .tga → .png → .jpg の順で試す(FBX が .png を参照していても
            // 手元の実体が .tga(等)のことはよくある。インポータ対応形式に限る)。
            var candidates = new List<string>();
            void AddWithExtensionVariants(string path)
            {
                if (string.IsNullOrEmpty(path))
                {
                    return;
                }
                candidates.Add(path);
                candidates.Add(Path.ChangeExtension(path, ".tga"));
                candidates.Add(Path.ChangeExtension(path, ".png"));
                candidates.Add(Path.ChangeExtension(path, ".jpg"));
                candidates.Add(Path.ChangeExtension(path, ".jpeg"));
            }
            AddWithExtensionVariants(string.IsNullOrEmpty(relative) ? string.Empty : Path.Combine(sourceDir, relative));
            AddWithExtensionVariants(Path.Combine(sourceDir, fileName));
            AddWithExtensionVariants(absolute);
            string? found = candidates.FirstOrDefault(c => !string.IsNullOrEmpty(c) && File.Exists(c));
            if (found is null)
            {
                // 実体無し。FBX と同じフォルダに画像(.tga/.png/.jpg)を置けば拾える(参照と拡張子が違ってもよい)。
                _log.Log(LogLevel.Warning,
                    $"FBX import: texture not found: {fileName}(FBXフォルダ {sourceDir} に実体がありません。マテリアルは baseColor へフォールバック)",
                    category: "LogImport");
                return default;
            }

            string? virtualPath = await _importService.ImportIntoAsync(folderVirtual, found);
            if (virtualPath is null || !_registry.TryGetAsset(virtualPath, out AssetRecord record))
            {
                _log.Log(LogLevel.Warning,
                    $"FBX import: texture import failed: {found}", category: "LogImport");
                return default;
            }
            textureByStem[stem] = record.AssetId;
            await ApplyTextureRoleAsync(record.AssetId, compression);
            return record.AssetId;
        }

        /// <summary>
        /// テクスチャアセットの Compression を役割どおりに矯正する(色=BaseColor / 法線=NormalMap /
        /// ラフネス・メタリック=PackedMask)。sRGB は cook 時に Compression から導出される(BaseColor のみ sRGB)。
        /// アセット既定は Compression=BaseColor。変更時はソース payload が変わり、cook-on-resolve
        /// (ソースハッシュ判定)が自動で再 cook する(texcook が payload の Compression を読んでフォーマット/sRGB を決める)。
        /// </summary>
        private async Task ApplyTextureRoleAsync(AssetId id, TextureCompression compression)
        {
            if (compression == TextureCompression.BaseColor)
            {
                return; // アセット既定のまま(Compression=BaseColor)
            }
            AssetHandle<Texture2DAsset> handle = await _manager.LoadAssetAsync(new AssetId<Texture2DAsset>(id));
            if (!handle.Id.IsValid || !_manager.TryGet(handle, out Texture2DAsset tex))
            {
                return;
            }
            if (tex.Compression != compression)
            {
                tex.Compression = compression;
                await _manager.SaveAsync(tex);
            }
        }
    }
}
