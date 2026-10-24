using System;
using System.Collections.Generic;
using System.IO;
using ZenEditor.Core.Assets;
using ZenEditor.Core.Modules;
using ZenEditor.Core.Services;

namespace ZenEditor.Mesh
{
    /// <summary>
    /// Skeleton/AnimClip の最終アセット組み立て(AssetSystemV2 三態)。ツールが出す authoring artifact
    /// ('ZSKA' = joint 木+バインドポーズ / 'ZANA' = シーンレートで一様に再サンプルした非圧縮トラック)を source の
    /// bulk スロット(<see cref="SkeletonAsset.Joints"/> / <see cref="AnimClipAsset.Tracks"/>)に保持し、
    /// 編集プロパティ(EditorOnly 参照・cook 設定)は通常の ZTFS payload に載せる。
    /// cook は <see cref="SkeletonCooker"/> / <see cref="AnimClipCooker"/>(MeshCookHost)が product を生成する。
    /// artifact のレイアウトの真実は C++(MeshCook/ImportedAnimation.h)。ここでは magic だけ見る(早期 fail-loud)。
    /// </summary>
    public sealed class SceneAnimationComposer : ISceneAnimationComposer
    {
        private static readonly AssetTypeId SkeletonTypeId = AssetTypeId.Of(typeof(SkeletonAsset));
        private static readonly AssetTypeId AnimClipTypeId = AssetTypeId.Of(typeof(AnimClipAsset));
        private const uint SkeletonMagic = 0x414B535Au; // 'ZSKA'(LE)。ImportedAnimation.h と同値
        private const uint AnimClipMagic = 0x414E415Au; // 'ZANA'(LE)

        private readonly AssetSerializer _serializer;

        public SceneAnimationComposer(AssetSerializer serializer) => _serializer = serializer;

        public AssetTypeId TypeIdOf(SceneAnimationKind kind) => kind == SceneAnimationKind.Skeleton ? SkeletonTypeId : AnimClipTypeId;

        public bool Owns(AssetTypeId assetTypeId) => assetTypeId == SkeletonTypeId || assetTypeId == AnimClipTypeId;

        /// <summary>artifact の magic が種別に合うか(ZSKA ⇄ Skeleton / ZANA ⇄ Clip)。</summary>
        public static bool LooksLikeArtifact(byte[] artifact, SceneAnimationKind kind)
        {
            if (artifact.Length < 16)
            {
                return false;
            }
            uint magic = BitConverter.ToUInt32(artifact, 0);
            return magic == (kind == SceneAnimationKind.Skeleton ? SkeletonMagic : AnimClipMagic);
        }

        public byte[]? Compose(SceneAnimationKind kind, byte[] artifact, string name, AssetId id, string? editorMetadata,
            AssetId skeleton = default)
        {
            if (!LooksLikeArtifact(artifact, kind))
            {
                return null;
            }
            return _serializer.Write(NewAsset(kind, name, artifact, skeleton), id, editorMetadata);
        }

        public bool MergeReimport(SceneAnimationKind kind, string existingRealPath, byte[] artifact, string? editorMetadata,
            AssetId skeleton = default)
        {
            if (!AssetFile.TryReadHeader(existingRealPath, out AssetFileHeader header)
                || header.AssetTypeId != TypeIdOf(kind) || !LooksLikeArtifact(artifact, kind))
            {
                return false;
            }
            Asset? loaded = AssetFile.PayloadLooksTagged(existingRealPath, header) ? SafeRead(existingRealPath) : null;
            // 封筒の取り込み記録は「今回の値 → 既存」の順で保つ(null を渡すと消えるため)。
            editorMetadata ??= header.EditorMetadata;
            Asset merged;
            switch (loaded)
            {
                case SkeletonAsset existingSkeleton:
                    existingSkeleton.Joints = new AssetBulkData(artifact);
                    merged = existingSkeleton;
                    break;
                case AnimClipAsset clip:
                    clip.Tracks = new AssetBulkData(artifact);
                    if (skeleton.IsValid)
                    {
                        clip.Skeleton = new HardAssetId<SkeletonAsset>(skeleton); // 同ソースの骨格が真実
                    }
                    merged = clip;
                    break;
                default:
                    // 旧形式(product 直置きが source を兼ねていた時代)からの移行。AssetId は維持
                    // (レベル/メッシュの参照を壊さない)。編集プロパティは旧形式に無いので既定。
                    merged = NewAsset(kind, Path.GetFileNameWithoutExtension(existingRealPath), artifact, skeleton);
                    break;
            }
            File.WriteAllBytes(existingRealPath, _serializer.Write(merged, header.AssetId, editorMetadata));
            return true;
        }

        public bool MigrateLegacyInPlace(string existingRealPath)
        {
            if (!AssetFile.TryReadHeader(existingRealPath, out AssetFileHeader header) || !Owns(header.AssetTypeId)
                || AssetFile.PayloadLooksTagged(existingRealPath, header) // 既に source 形式
                || !NativeMeshCook.IsAvailable(out _))
            {
                return false;
            }
            SceneAnimationKind kind = header.AssetTypeId == SkeletonTypeId ? SceneAnimationKind.Skeleton : SceneAnimationKind.Clip;
            string artifactTemp = Path.Combine(Path.GetTempPath(), "zen-anim-migrate-" + Guid.NewGuid().ToString("N") + ".bin");
            try
            {
                // product → authoring artifact はネイティブ(抽出済みルートモーションを root トラックへ戻す)。
                if (NativeMeshCook.ZenConvertLegacyAnimationAsset(existingRealPath, artifactTemp) != 0)
                {
                    return false;
                }
                Asset migrated = NewAsset(kind, Path.GetFileNameWithoutExtension(existingRealPath), File.ReadAllBytes(artifactTemp), default);
                File.WriteAllBytes(existingRealPath, _serializer.Write(migrated, header.AssetId, header.EditorMetadata));
                return true;
            }
            finally
            {
                try { File.Delete(artifactTemp); } catch (IOException) { }
            }
        }

        private static Asset NewAsset(SceneAnimationKind kind, string name, byte[] artifact, AssetId skeleton) =>
            kind == SceneAnimationKind.Skeleton
                ? new SkeletonAsset { Name = name, Joints = new AssetBulkData(artifact) }
                : new AnimClipAsset
                {
                    Name = name,
                    Tracks = new AssetBulkData(artifact),
                    Skeleton = new HardAssetId<SkeletonAsset>(skeleton),
                };

        private Asset? SafeRead(string realPath)
        {
            try
            {
                return _serializer.Read(realPath);
            }
            catch (Exception e) when (e is IOException or InvalidDataException)
            {
                return null; // 壊れた source = 作り直す(identity 維持)
            }
        }
    }

    /// <summary>
    /// Skeleton の cook(MeshCookHost.ZenCookSkeleton): bulk Joints('ZSKA')→ SkeletonProduct。
    /// 旧形式(product 直置き・未移行)の source はファイルをそのまま通す(<see cref="LegacyProductPassthrough"/>)。
    /// </summary>
    public sealed class SkeletonCooker : IInProcessAssetCooker
    {
        public Type AssetType => typeof(SkeletonAsset);

        public string CacheStamp => EngineTools.ToolSourceStamp("Zen-MeshCookHost.dll");

        public object? CreateDefaultOptions() => null;

        public AssetCookResult Cook(AssetCookContext context)
        {
            if (LegacyProductPassthrough.TryCopy(context, out AssetCookResult? legacy))
            {
                return legacy!;
            }
            if (!NativeMeshCook.IsAvailable(out string? error))
            {
                return AssetCookResult.Fail(error!);
            }
            int code = NativeMeshCook.ZenCookSkeleton(context.AssetFilePath, context.OutputPath);
            return code == 0
                ? AssetCookResult.Ok()
                : AssetCookResult.Fail($"ZenCookSkeleton('{context.AssetFilePath}') failed ({Describe(code)}).");
        }

        private static string Describe(int code) => code switch
        {
            2 => "code 2: 読取失敗(bulk Joints 無し / ZSKA 破損 — 再インポートしてください)",
            3 => "code 3: joint 無し",
            4 => "code 4: 書込失敗",
            _ => $"code {code}",
        };
    }

    /// <summary>
    /// AnimClip の cook(MeshCookHost.ZenCookAnimClip): bulk Tracks('ZANA')→ AnimClipProduct。
    /// cook 設定(<see cref="AnimClipAsset.ExtractRootMotion"/>)はここで product へ反映される。
    /// 圧縮(ACL 等)を入れる段もここ(入力は一様サンプル float32 qvv = ACL の入力形そのもの)。
    /// </summary>
    public sealed class AnimClipCooker : IInProcessAssetCooker
    {
        private readonly AssetSerializer _serializer;

        public AnimClipCooker(IAssetTypeRegistry types) => _serializer = new AssetSerializer(types);

        public Type AssetType => typeof(AnimClipAsset);

        public string CacheStamp => EngineTools.ToolSourceStamp("Zen-MeshCookHost.dll");

        public object? CreateDefaultOptions() => null;

        public AssetCookResult Cook(AssetCookContext context)
        {
            if (LegacyProductPassthrough.TryCopy(context, out AssetCookResult? legacy))
            {
                return legacy!;
            }
            if (!NativeMeshCook.IsAvailable(out string? error))
            {
                return AssetCookResult.Fail(error!);
            }
            if (_serializer.Read(context.AssetFilePath) is not AnimClipAsset asset)
            {
                return AssetCookResult.Fail(
                    $"Cooker for AnimClipAsset could not load '{context.AssetFilePath}' as AnimClipAsset.");
            }
            if (asset.Tracks == null)
            {
                return AssetCookResult.Fail(
                    $"AnimClipAsset '{context.AssetFilePath}' にトラック(取り込み結果)がありません。再インポートしてください。");
            }
            int code = NativeMeshCook.ZenCookAnimClip(context.AssetFilePath, context.OutputPath,
                asset.ExtractRootMotion ? 1 : 0);
            return code == 0
                ? AssetCookResult.Ok()
                : AssetCookResult.Fail($"ZenCookAnimClip('{context.AssetFilePath}') failed ({Describe(code)}).");
        }

        private static string Describe(int code) => code switch
        {
            2 => "code 2: 読取失敗(bulk Tracks 無し / ZANA 破損 — 再インポートしてください)",
            3 => "code 3: トラック無し",
            4 => "code 4: 書込失敗",
            _ => $"code {code}",
        };
    }

    /// <summary>
    /// 旧形式(product 直置き=ツール出力が source を兼ねていた 2026-09-13 以前)の未移行 source を、そのまま cook 出力にする。
    /// 移行(<see cref="SceneAnimationComposer.MigrateLegacyInPlace"/>: 起動時 / <c>zen migrate-animation-sources</c>)前でも
    /// 実行を止めないための互換層。**全プロジェクトの移行が済んだら削除する**(期限の目安: 2026-12)。
    /// </summary>
    internal static class LegacyProductPassthrough
    {
        public static bool TryCopy(AssetCookContext context, out AssetCookResult? result)
        {
            result = null;
            if (!AssetFile.TryReadHeader(context.AssetFilePath, out AssetFileHeader header))
            {
                return false;
            }
            if (AssetFile.PayloadLooksTagged(context.AssetFilePath, header))
            {
                return false; // source 形式 = native cook へ
            }
            // サムネイルは写さない(product に要らない。ソース内容ハッシュはサムネイルを含まないので、写すと「同じ鍵 → 同じ product」が崩れる)。
            byte[] product = header.ThumbnailLength > 0
                ? AssetFile.RebuildWithHeader(context.AssetFilePath, StripThumbnail(header))
                : File.ReadAllBytes(context.AssetFilePath);
            AssetFile.PatchAssetId(product, header.AssetId);
            File.WriteAllBytes(context.OutputPath, product);
            result = AssetCookResult.Ok();
            return true;
        }

        /// <summary>空のサムネイルを明示する(null だと RebuildWithHeader が元のサムネイルを読んで運ぶ)。</summary>
        private static AssetFileHeader StripThumbnail(AssetFileHeader header)
        {
            header.Thumbnail = Array.Empty<byte>();
            return header;
        }
    }

    /// <summary>
    /// 起動時(コンテンツ索引の初回スキャン後)に旧形式の Skeleton/AnimClip を source 形式へ移行する。
    /// 冪等(source 形式は触らない)。CLI の <c>migrate-animation-sources</c> と同じ実体を呼ぶ。
    /// </summary>
    internal sealed class SkeletonAnimSourceMigration : IModuleContribution
    {
        private readonly IContentStore _content;
        private readonly IAssetRegistry _registry;
        private readonly IContentMount _mount;
        private readonly ISceneAnimationComposer _composer;
        private readonly ILogService _log;
        private bool _done;

        public SkeletonAnimSourceMigration(IContentStore content, IAssetRegistry registry, IContentMount mount,
            ISceneAnimationComposer composer, ILogService log)
        {
            _content = content;
            _registry = registry;
            _mount = mount;
            _composer = composer;
            _log = log;
        }

        public void Contribute()
        {
            _content.OnFileLoaded += folder =>
            {
                if (folder == null && !_done) // null = 初回スキャン(全体)
                {
                    _done = true;
                    Run();
                }
            };
        }

        private void Run()
        {
            (int migrated, IReadOnlyList<string> failed) = AnimationSourceMigration.Run(_registry, _mount, _composer);
            foreach (string path in failed)
            {
                _log.Log(LogLevel.Warning, $"Skeleton/AnimClip の source 化に失敗: {path}", category: "Import");
            }
            if (migrated > 0)
            {
                _log.Log(LogLevel.Info,
                    $"Skeleton/AnimClip {migrated} 件を source 形式(authoring artifact)へ移行しました(AssetId 維持)",
                    category: "Import");
            }
        }
    }

    /// <summary>旧形式の Skeleton/AnimClip を全走査で移行する(起動時と CLI の共通実体)。</summary>
    public static class AnimationSourceMigration
    {
        public static (int Migrated, IReadOnlyList<string> Failed) Run(
            IAssetRegistry registry, IContentMount mount, ISceneAnimationComposer composer)
        {
            int migrated = 0;
            var failed = new List<string>();
            foreach (AssetRecord record in registry.Enumerate())
            {
                if (!composer.Owns(record.TypeId)
                    || !mount.TryResolve(record.Path, out string real) || string.IsNullOrEmpty(real) || !File.Exists(real))
                {
                    continue;
                }
                try
                {
                    if (composer.MigrateLegacyInPlace(real))
                    {
                        migrated++;
                    }
                }
                catch (Exception e) when (e is IOException or InvalidDataException or UnauthorizedAccessException)
                {
                    failed.Add($"{record.Path} ({e.Message})");
                }
            }
            return (migrated, failed);
        }
    }
}
