using System;
using System.Collections.Generic;
using System.IO;
using System.Linq;
using System.Threading.Tasks;
using ZenEditor.Core.Services;
using ZenEditor.Material;
using ZenEditor.Material.Model;
using ZenEditor.Material.Model.Nodes;

namespace ZenEditor.Core.Assets
{
    /// <summary>
    /// シーン(FBX)アセット合成パイプラインの実装(<see cref="ISceneAssetPipeline"/>)。
    /// Import Into Level から抽出した共有部: テクスチャ解決 → MaterialAsset 復元 → メッシュ組み立て
    /// (composer。skinned は Skeleton 参照込み)+ 骨格/クリップの編集用参照の結線。
    /// エンティティ配置は含まない — コンテンツブラウザの FBX インポートでもこのまま使える。
    /// </summary>
    public sealed class SceneAssetPipeline : ISceneAssetPipeline
    {
        private readonly IAssetImportService _importService;
        private readonly ISourceRootRegistry _roots; // 封筒の取り込み記録を可搬参照で刻む // テクスチャ取り込み(単一ファイル経路)
        private readonly IAssetRegistry _registry;
        private readonly IContentStore _content;
        private readonly IContentMount _mount; // 再インポート上書き(in-place マージ)の実パス解決
        private readonly IAssetManager _manager;
        private readonly ISceneMeshComposer _meshComposer;
        private readonly AssetSerializer _serializer;
        private readonly ILogService _log;

        public SceneAssetPipeline(
            IAssetImportService importService,
            IAssetRegistry registry,
            IContentStore content,
            IContentMount mount,
            IAssetManager manager,
            ISceneMeshComposer meshComposer,
            AssetSerializer serializer,
            ILogService log,
            ISourceRootRegistry roots)
        {
            _importService = importService;
            _roots = roots;
            _registry = registry;
            _content = content;
            _mount = mount;
            _manager = manager;
            _meshComposer = meshComposer;
            _serializer = serializer;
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
                : await CreateMaterialsAsync(manifest, sourceAbsolutePath, folderVirtual, progress, result,
                    importTextures: options?.ImportTextures ?? true);
            foreach (string message in manifest.Unsupported)
            {
                result.AddGap(message);
            }
            foreach ((string name, AssetId id) in materialIds)
            {
                result.MaterialIdsByName[name] = id;
            }
            ComposeMeshAssets(outcome, manifest, materialIds, folderVirtual, sourceAbsolutePath, progress, result);
            BindClipsToSkeleton(outcome, manifest);
            return result;
        }

        /// <summary>
        /// 採用済み AnimClip へ、同じソースの骨格を書き込む(エディタ専用参照)。
        /// これがクリップ→骨格の唯一の出どころになり、プレビュー等の推測が要らなくなる
        /// 取り込み時に確定する(採用時にも結ぶ。ここは合成後の最終確認)。
        /// </summary>
        private void BindClipsToSkeleton(SceneImportOutcome outcome, FbxSceneManifest manifest)
        {
            if (manifest.Clips.Count == 0 || string.IsNullOrEmpty(manifest.Skeleton)
                || !outcome.AdoptedAssets.TryGetValue(manifest.Skeleton, out string? skeletonVirtual)
                || !_registry.TryGetAsset(skeletonVirtual, out AssetRecord skeletonRecord))
            {
                return;
            }

            bool nativeOpaqueWarned = false;
            foreach (FbxSceneClip clip in manifest.Clips)
            {
                if (string.IsNullOrEmpty(clip.File)
                    || !outcome.AdoptedAssets.TryGetValue(clip.File, out string? clipVirtual)
                    || !_mount.TryResolve(clipVirtual, out string clipReal) || string.IsNullOrEmpty(clipReal))
                {
                    continue;
                }
                try
                {
                    // ネイティブツールが書いた AnimClip は payload が ZTFS ではない(native-opaque)ため
                    // C# からプロパティを書けない。黙って諦めず一度だけ理由を出す。
                    if (AssetFile.TryReadHeader(clipReal, out AssetFileHeader probe)
                        && !AssetFile.PayloadLooksTagged(clipReal, probe))
                    {
                        if (!nativeOpaqueWarned)
                        {
                            nativeOpaqueWarned = true;
                            _log.Log(LogLevel.Warning,
                                $"FBX import: AnimClip の payload が native 形式のため骨格参照を書き込めません "
                                + $"({clipVirtual} 他)。ツール側が書くか、封筒の ImportMap で持つ必要があります。",
                                category: "Import");
                        }
                        continue;
                    }
                    if (_serializer.Read(clipReal) is not AnimClipAsset clipAsset
                        || clipAsset.Skeleton.Value == skeletonRecord.AssetId)
                    {
                        continue; // 型違い、または既に同じ骨格 = 書き直さない
                    }
                    // 封筒の編集用メタデータ(取り込み記録)は必ず引き継ぐ — null を渡すと消える。
                    string? editorMetadata = AssetFile.TryReadHeader(clipReal, out AssetFileHeader clipHeader)
                        ? clipHeader.EditorMetadata : null;
                    clipAsset.Skeleton = (HardAssetId<SkeletonAsset>)skeletonRecord.AssetId;
                    File.WriteAllBytes(clipReal,
                        _serializer.Write(clipAsset, clipAsset.AssetId, editorMetadata));
                }
                catch (Exception e) when (e is IOException or InvalidDataException or InvalidOperationException)
                {
                    _log.Log(LogLevel.Warning,
                        $"FBX import: AnimClip へ骨格を書き込めませんでした: {clipVirtual} ({e.Message})",
                        category: "Import");
                }
            }
        }

        /// <summary>
        /// メッシュ(オーサリング型)を組み立てる: geometry artifact + slot 名 → MaterialAsset 対応から
        /// StaticMeshAsset/SkinnedMeshAsset を構築し content へ書く(composer が GUID 採番・
        /// ImportMap は Visitor 機械生成)。1 メッシュずつ読み・組み・解放する。
        /// </summary>
        private void ComposeMeshAssets(
            SceneImportOutcome outcome, FbxSceneManifest manifest,
            Dictionary<string, AssetId> materialIds, string folderVirtual, string sourceAbsolutePath,
            IProgressHandle? progress, SceneAssetComposeResult result)
        {
            var skinnedBySkeleton = new Dictionary<AssetId, List<AssetId>>(); // 骨格の既定プレビューメッシュ(先頭)の結線用
            // メッシュ資産の名前(取り込みオプション。既定 = 最初に使ったノードの名前)。
            var meshNames = new SceneMeshAssetNames(
                (outcome.Options as SceneImportOptions)?.MeshAssetNames ?? SceneMeshAssetNaming.NodeName);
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
                string meshAssetName = meshNames.Resolve(node);
                string meshFileName = AssetNaming.SanitizeFileName(meshAssetName + AssetFile.Extension);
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
                    folderVirtual, meshFileName, meshAssetName, geometry, node.Skinned, skeleton, slots,
                    geometryLods);
                if (id is { } meshId)
                {
                    // 封筒へ取り込み記録(ソース)を刻む: composer は記録を持たないため後刻印
                    // (右クリック Reimport がシーン由来メッシュでも成立する。payload/bulk はバイト保存)。
                    if (_mount.TryResolve(folderVirtual + "/" + meshFileName, out string meshReal)
                        && !string.IsNullOrEmpty(meshReal) && File.Exists(meshReal))
                    {
                        AssetFile.ReplaceEditorMetadata(meshReal,
                            AssetImportInfo.SerializeStamped(sourceAbsolutePath, outcome.Options, _roots));
                    }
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
            // SkinnedMesh は composer が後から組む(採用時点では存在しない)ため、骨格のプレビューメッシュはここで結ぶ。
            foreach ((AssetId skeleton, List<AssetId> meshes) in skinnedBySkeleton)
            {
                BindPreviewMeshToSkeleton(skeleton, meshes[0]);
            }
        }

        /// <summary>
        /// 骨格の既定プレビューメッシュ(同ソースの先頭 SkinnedMesh)を書き込む。既に有効な参照が
        /// あれば触らない(ユーザーの差し替えを再インポートで潰さない)。
        /// </summary>
        private void BindPreviewMeshToSkeleton(AssetId skeleton, AssetId mesh)
        {
            if (!_registry.TryGetAsset(skeleton, out AssetRecord record)
                || !_mount.TryResolve(record.Path, out string realPath) || string.IsNullOrEmpty(realPath))
            {
                return;
            }
            try
            {
                if (_serializer.Read(realPath) is not SkeletonAsset skeletonAsset
                    || skeletonAsset.PreviewMesh.Value.IsValid)
                {
                    return;
                }
                string? editorMetadata = AssetFile.TryReadHeader(realPath, out AssetFileHeader header)
                    ? header.EditorMetadata : null;
                skeletonAsset.PreviewMesh = (HardAssetId<SkinnedMeshAsset>)mesh;
                File.WriteAllBytes(realPath,
                    _serializer.Write(skeletonAsset, skeletonAsset.AssetId, editorMetadata));
            }
            catch (Exception e) when (e is IOException or InvalidDataException or InvalidOperationException)
            {
                _log.Log(LogLevel.Warning,
                    $"FBX import: Skeleton へプレビューメッシュを書き込めませんでした: {record.Path} ({e.Message})",
                    category: "Import");
            }
        }

        // ===== マテリアル復元 =====

        /// <summary>マニフェストのマテリアル定義から MaterialAsset(.znasset)を生成する。名前 → AssetId を返す。</summary>
        private async Task<Dictionary<string, AssetId>> CreateMaterialsAsync(
            FbxSceneManifest manifest, string sourcePath, string folderVirtual, IProgressHandle? progress,
            SceneAssetComposeResult result, bool importTextures = true)
        {
            string sourceDir = Path.GetDirectoryName(sourcePath) ?? ".";
            AssetTypeId textureTypeId = AssetTypeId.Of(typeof(Texture2DAsset));

            // 既存テクスチャアセットの再利用表(ファイル名ステム → AssetId)。再インポートの重複を避ける。
            var textureByStem = new Dictionary<string, AssetId>(StringComparer.OrdinalIgnoreCase);
            foreach (AssetRecord record in _registry.Enumerate())
            {
                if (record.TypeId == textureTypeId)
                {
                    textureByStem.TryAdd(Path.GetFileNameWithoutExtension(record.Path), record.AssetId);
                }
            }
            // glTF: 別モデル・同じモデル内の別ディレクトリでも同じ画像名を使うので、ファイル名では同一視しない。
            // この取り込みの中だけで「ソース画像のフルパス + 圧縮用途」が同じものを共有する(GltfFeatureTests.md §5.2)。
            // 既存アセットは再利用しない(取り込み先は操作の専有フォルダで、置き換えは丸ごと作り直す)。
            var gltfTextures = new Dictionary<string, AssetId>(StringComparer.OrdinalIgnoreCase);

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

                if (material.IsGltf)
                {
                    MaterialGraph gltfGraph = await BuildGltfGraphAsync(
                        material, sourceDir, folderVirtual, gltfTextures, importTextures, result);
                    AssetId gltfId = AssetId.New();
                    byte[] gltfBytes = _serializer.Write(
                        new MaterialAsset { Graph = MaterialGraphDocument.FromGraph(gltfGraph) }, gltfId, editorMetadata: null);
                    if (!_content.TryWriteAsset(folderVirtual, "M_" + material.Name + AssetFile.Extension, gltfBytes, out _))
                    {
                        // 黙って続けるとスロットが空のメッシュができ、参照表にも載らない(閉包の検証で見えない)。
                        throw new InvalidOperationException($"glTF import: cannot write material M_{material.Name} into {folderVirtual}");
                    }
                    materialIds[material.Name] = gltfId;
                    continue;
                }

                // 役割ごとに圧縮を指定する(sRGB は Compression から導出=BaseColor のみ sRGB)。
                // 色=BC1/BC3、法線=BC5、ラフネス/メタリック=パックマスク(PackedMask)。
                // Import Textures OFF: 参照を解決しない(既存の再利用もしない)= 係数だけのマテリアル。
                AssetId albedoId = default, normalId = default, roughnessId = default, metallicId = default, opacityId = default;
                bool opacityFromAlbedoAlpha = false;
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
                    // 透過スロットが albedo と同じ画像(アルファを切り抜きに使う書き出し)なら、albedo の A をマスクにする。
                    // 別に解決すると同じアセットの役割が単チャンネルへ上書きされ、albedo が linear・R マスクになってしまう。
                    opacityFromAlbedoAlpha = albedoId.IsValid
                        && SameTextureStem(material.OpacityTexture, material.OpacityTextureRelative,
                            material.AlbedoTexture, material.AlbedoTextureRelative);
                    if (!opacityFromAlbedoAlpha)
                    {
                        opacityId = await ResolveTextureAsync(
                            sourceDir, folderVirtual, textureByStem, material.OpacityTexture, material.OpacityTextureRelative,
                            compression: TextureCompression.Grayscale);
                    }
                }

                // グラフ構築: Albedo テクスチャがあれば TextureSample.RGB → BaseColor、
                // 無ければ Vector3(baseColor 係数)→ BaseColor。Roughness/Metallic もテクスチャがあれば
                // TextureSample.R(単一チャネル・linear)→ ピンへ接続、無ければピン既定値へフォールバック。
                var graph = new MaterialGraph();
                graph.Output.Roughness.DefaultValue = material.Roughness;
                graph.Output.Metallic.DefaultValue = material.Metallic;
                TextureSampleNode? albedoSample = null;
                if (albedoId.IsValid)
                {
                    var sample = albedoSample = new TextureSampleNode
                    {
                        Texture = new HardAssetId<Texture2DAsset>(albedoId),
                        ParameterName = "Albedo",
                        SamplerKind = TextureSamplerKind.Color,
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
                        Texture = new HardAssetId<Texture2DAsset>(normalId),
                        ParameterName = "Normal",
                        SamplerKind = TextureSamplerKind.Normal,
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
                        Texture = new HardAssetId<Texture2DAsset>(roughnessId),
                        ParameterName = "Roughness",
                        SamplerKind = TextureSamplerKind.Linear,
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
                        Texture = new HardAssetId<Texture2DAsset>(metallicId),
                        ParameterName = "Metallic",
                        SamplerKind = TextureSamplerKind.Linear,
                        EditorX = 160,
                        EditorY = 760,
                    };
                    graph.Add(metallicSample);
                    graph.Connect(
                        metallicSample.Outputs.First(p => p.Name == ChannelPinName(material.MetallicChannel)),
                        graph.Output.Metallic);
                }
                // 切り抜き(葉・鎖など): マスクがあれば Masked・両面(薄い板の裏からも見える)。
                // 白 = 不透明として読む(Sponza などの *_Opacity 画像の慣例。FBX の透過スロットの本来の意味 = 1 が透明 とは逆)。
                // マスク画像は R、albedo と同じ画像なら albedo の A。
                NodePin? maskPin = null;
                if (opacityId.IsValid)
                {
                    var opacitySample = new TextureSampleNode
                    {
                        Texture = new HardAssetId<Texture2DAsset>(opacityId),
                        ParameterName = "Opacity",
                        SamplerKind = TextureSamplerKind.Linear,
                        EditorX = 160,
                        EditorY = 960,
                    };
                    graph.Add(opacitySample);
                    maskPin = opacitySample.Outputs.First(p => p.Name == "R");
                }
                else if (opacityFromAlbedoAlpha && albedoSample != null)
                {
                    maskPin = albedoSample.Outputs.First(p => p.Name == "A");
                }
                if (maskPin != null)
                {
                    graph.Output.BlendMode = MaterialBlendMode.Masked;
                    graph.Output.OpacityMaskClipValue = FbxOpacityClip;
                    graph.Output.TwoSided = true;
                    graph.Connect(maskPin, graph.Output.OpacityMask);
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

        // ===== glTF のマテリアル(materialModel = "gltf"。GltfFeatureTests.md §5.3) =====

        /// <summary>
        /// glTF の意味でグラフを組む: 係数 × テクスチャ、alphaMode / doubleSided / emissive / clearcoat / normal scale /
        /// KHR_texture_transform / サンプラ。エンジンで表現できないものは近い方へ寄せ、<paramref name="result"/> の既知の差へ記録する。
        /// </summary>
        private async Task<MaterialGraph> BuildGltfGraphAsync(
            FbxSceneMaterial material, string sourceDir, string folderVirtual, Dictionary<string, AssetId> textures,
            bool importTextures, SceneAssetComposeResult result)
        {
            string name = material.Name;
            void Gap(string message) => result.AddGap($"material '{name}': {message}");

            async Task<AssetId> Resolve(string path, TextureCompression compression)
            {
                if (!importTextures || string.IsNullOrEmpty(path))
                {
                    return default;
                }
                string key = Path.GetFullPath(path) + "#" + compression;
                if (textures.TryGetValue(key, out AssetId existing))
                {
                    return existing;
                }
                if (!File.Exists(path))
                {
                    _log.Log(LogLevel.Warning, $"glTF import: texture not found: {path}", category: "LogImport");
                    Gap($"テクスチャ {Path.GetFileName(path)} が見つからない");
                    return default;
                }
                string? virtualPath = await _importService.ImportIntoAsync(folderVirtual, path);
                if (virtualPath is null || !_registry.TryGetAsset(virtualPath, out AssetRecord record))
                {
                    Gap($"テクスチャ {Path.GetFileName(path)} の取り込みに失敗");
                    return default;
                }
                textures[key] = record.AssetId;
                // glTF の法線マップは OpenGL 流(+Y = 画像の上)。エンジンの接線空間(+Y = +V = 画像の下)へ cook で合わせる。
                await ApplyTextureRoleAsync(record.AssetId, compression,
                    flipGreenChannel: compression == TextureCompression.NormalMap);
                return record.AssetId;
            }

            // テクスチャを役割ごとに先に解決してから、グラフは純関数で組む(GltfMaterialGraph。単体テスト可能)。
            var resolved = new GltfMaterialGraph.Textures(
                Albedo: await Resolve(material.AlbedoTexture, TextureCompression.BaseColor),
                MetallicRoughness: await Resolve(material.RoughnessTexture, TextureCompression.PackedMask),
                Normal: await Resolve(material.NormalTexture, TextureCompression.NormalMap),
                Emissive: await Resolve(material.EmissiveTexture, TextureCompression.BaseColor),
                Clearcoat: material.HasClearcoat ? await Resolve(material.ClearcoatTexture, TextureCompression.PackedMask) : default,
                ClearcoatRoughness: material.HasClearcoat
                    ? await Resolve(material.ClearcoatRoughnessTexture, TextureCompression.PackedMask) : default,
                // ORM の 1 枚パックなら metallicRoughness と同じキー(パス#圧縮)= 同じアセット。
                Occlusion: material.Unlit ? default : await Resolve(material.OcclusionTexture, TextureCompression.PackedMask));
            return GltfMaterialGraph.Build(material, resolved, Gap);
        }

        /// <summary>
        /// manifest のチャネル指定("r"/"g"/"b"/"a")→ TextureSampleNode の出力ピン名。
        /// 不明値は "R"(FBX manifest のキー無し既定と同じ挙動)。
        /// </summary>
        internal static string ChannelPinName(string? channel) => channel?.ToUpperInvariant() switch
        {
            "G" => "G",
            "B" => "B",
            "A" => "A",
            _ => "R",
        };

        /// <summary>FBX のオパシティマップ(白 = 不透明)の切り抜きのしきい値。マスクは 2 値に近いので中間で切る。</summary>
        internal const float FbxOpacityClip = 0.5f;

        /// <summary>
        /// 2 つのテクスチャ参照が同じ画像か(ResolveTextureAsync と同じく、ファイル名のステムで同一視する)。
        /// </summary>
        private static bool SameTextureStem(string absoluteA, string relativeA, string absoluteB, string relativeB)
        {
            static string Stem(string absolute, string relative) =>
                Path.GetFileNameWithoutExtension(Path.GetFileName(!string.IsNullOrEmpty(relative) ? relative : absolute) ?? string.Empty);
            string a = Stem(absoluteA, relativeA);
            return a.Length > 0 && string.Equals(a, Stem(absoluteB, relativeB), StringComparison.OrdinalIgnoreCase);
        }

        /// <summary>FBX のテクスチャ参照を実体へ当てるときに試す拡張子(テクスチャインポータの対応形式・この順で探す)。</summary>
        private static readonly string[] FbxTextureExtensions = { ".tga", ".png", ".jpg", ".jpeg" };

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
            // 参照どおりの拡張子もインポータ対応形式のときだけ候補にする: 参照先が .dds で実体も残っていると、
            // 隣に変換済みの .tga を置いても .dds が先に「見つかり」、取り込みに失敗して定数色へ落ちていた。
            var candidates = new List<string>();
            void AddWithExtensionVariants(string path)
            {
                if (string.IsNullOrEmpty(path))
                {
                    return;
                }
                if (FbxTextureExtensions.Contains(Path.GetExtension(path), StringComparer.OrdinalIgnoreCase))
                {
                    candidates.Add(path);
                }
                foreach (string extension in FbxTextureExtensions)
                {
                    candidates.Add(Path.ChangeExtension(path, extension));
                }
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
        private async Task ApplyTextureRoleAsync(AssetId id, TextureCompression compression, bool flipGreenChannel = false)
        {
            if (compression == TextureCompression.BaseColor && !flipGreenChannel)
            {
                return; // アセット既定のまま(Compression=BaseColor)
            }
            AssetHandle<Texture2DAsset> handle = await _manager.LoadAssetAsync<Texture2DAsset>(id);
            if (!handle.Id.IsValid || !_manager.TryGet(handle, out Texture2DAsset tex))
            {
                return;
            }
            if (tex.Compression != compression || tex.FlipGreenChannel != flipGreenChannel)
            {
                tex.Compression = compression;
                tex.FlipGreenChannel = flipGreenChannel;
                await _manager.SaveAsync(tex);
            }
        }
    }
}
