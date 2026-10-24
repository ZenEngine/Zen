using System;
using System.Collections.Generic;
using System.IO;
using System.Linq;
using ZenEditor.Core.Assets;
using ZenEditor.Core.Modules;
using ZenEditor.Core.Services;

namespace ZenEditor.Mesh
{
    /// <summary>
    /// 起動時(コンテンツ索引の初回スキャン後・source 化移行の後)に、アニメ表示に要る 2 つの参照を補完する:
    /// (1) 骨格参照(<see cref="AnimClipAsset.Skeleton"/>)が無い AnimClip へ骨格、
    /// (2) 見た目メッシュ(<see cref="SkeletonAsset.PreviewMesh"/>)が無い Skeleton へ、その骨格を使う SkinnedMesh。
    /// 根拠は封筒の取り込み記録(同じソース FBX から作られたもの)で、それが無い旧アセットは同じフォルダ。
    /// **候補がちょうど 1 つのときだけ**結ぶ(取り込み時の無対話規則と同じ。推測で複数から選ばない)。
    /// 冪等(設定済みは触らない)。AssetId/封筒は維持。結べなかったものはビューアの詳細で指定するか再インポート。
    /// 再インポートでは既に source 形式の骨格/メッシュは書き換えられない(SkippedMigrated)ため、この補完が無いと
    /// 旧骨格の PreviewMesh は永久に空のまま = ビューアがボーン表示のみになる。
    /// </summary>
    public sealed class AnimClipSkeletonBackfill : IModuleContribution
    {
        /// <summary>直近の実行結果(未実行なら null)。ヘッドレス(CLI の migrate-animation-sources)では同じ契機で
        /// この貢献が先に走るため、ハンドラは二重に走らせずこれを報告に使う。</summary>
        public AnimClipSkeletonBackfillRunner.Result? LastResult { get; private set; }

        private readonly IContentStore _content;
        private readonly IAssetRegistry _registry;
        private readonly IContentMount _mount;
        private readonly AssetSerializer _serializer;
        private readonly ILogService _log;
        private bool _done;

        public AnimClipSkeletonBackfill(IContentStore content, IAssetRegistry registry, IContentMount mount,
            AssetSerializer serializer, ILogService log)
        {
            _content = content;
            _registry = registry;
            _mount = mount;
            _serializer = serializer;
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
            AnimClipSkeletonBackfillRunner.Result r = AnimClipSkeletonBackfillRunner.Run(_registry, _mount, _serializer);
            LastResult = r;
            if (r.ClipsBound > 0)
            {
                _log.Log(LogLevel.Info, $"AnimClip {r.ClipsBound} 件に骨格参照を補完しました(同一ソース/同一フォルダの骨格が 1 つ)", category: "Import");
            }
            if (r.PreviewMeshesBound > 0)
            {
                _log.Log(LogLevel.Info, $"Skeleton {r.PreviewMeshesBound} 件に見た目メッシュ(PreviewMesh)を補完しました", category: "Import");
            }
            if (r.Unresolved > 0)
            {
                _log.Log(LogLevel.Info,
                    $"Skeleton/AnimClip {r.Unresolved} 件は参照先を特定できません(候補 0 または複数)。ビューアの詳細で指定するか、由来 FBX を再インポートしてください",
                    category: "Import");
            }
        }
    }

    /// <summary>補完の実体(起動時契機と単体テストで共有)。候補選択は純関数 <see cref="ChooseSkeleton"/>。</summary>
    public static class AnimClipSkeletonBackfillRunner
    {
        private static readonly AssetTypeId SkeletonTypeId = AssetTypeId.Hash("Zen.Skeleton"); // 'SKEL'
        private static readonly AssetTypeId AnimClipTypeId = AssetTypeId.Hash("Zen.AnimClip"); // 'ANIM'
        private static readonly AssetTypeId SkinnedMeshTypeId = AssetTypeId.Hash("Zen.SkinnedMesh"); // 'SKMN'

        public readonly record struct SkeletonCandidate(string Path, AssetId Id, string? Source);

        /// <summary>SkinnedMesh 候補: 索引の記録 + 読んで分かる「どの骨格を使うか」(未読/読めない = 無効 id)。</summary>
        public readonly record struct MeshCandidate(string Path, AssetId Id, string? Source, AssetId Skeleton);

        public readonly record struct Result(int ClipsBound, int PreviewMeshesBound, int Unresolved);

        public static Result Run(IAssetRegistry registry, IContentMount mount, AssetSerializer serializer)
        {
            Dictionary<string, string> sourceByPath = registry.EnumerateImported()
                .ToDictionary(r => r.Path, r => r.Source, StringComparer.Ordinal);
            List<SkeletonCandidate> skeletons = registry.Enumerate()
                .Where(r => r.TypeId == SkeletonTypeId)
                .Select(r => new SkeletonCandidate(r.Path, r.AssetId, sourceByPath.GetValueOrDefault(r.Path)))
                .ToList();
            if (skeletons.Count == 0)
            {
                return new Result(0, 0, 0);
            }

            int bound = 0, unresolved = 0;
            foreach (AssetRecord clip in registry.Enumerate().Where(r => r.TypeId == AnimClipTypeId))
            {
                if (!mount.TryResolve(clip.Path, out string real) || string.IsNullOrEmpty(real) || !File.Exists(real)
                    || !AssetFile.TryReadHeader(real, out AssetFileHeader header)
                    || !AssetFile.PayloadLooksTagged(real, header)) // 旧形式(product 直置き)は移行側の仕事
                {
                    continue;
                }
                AnimClipAsset? asset;
                try
                {
                    asset = serializer.Read(real) as AnimClipAsset;
                }
                catch (Exception e) when (e is IOException or InvalidDataException or InvalidOperationException)
                {
                    continue;
                }
                if (asset == null || (asset.Skeleton.Value.IsValid && registry.TryGetAsset(asset.Skeleton.Value, out _)))
                {
                    continue; // 設定済み(かつ存在)
                }
                AssetId chosen = ChooseSkeleton(clip.Path, sourceByPath.GetValueOrDefault(clip.Path), skeletons);
                if (!chosen.IsValid)
                {
                    unresolved++;
                    continue;
                }
                asset.Skeleton = new HardAssetId<SkeletonAsset>(chosen);
                try
                {
                    File.WriteAllBytes(real, serializer.Write(asset, header.AssetId, header.EditorMetadata)); // 封筒(取り込み記録)維持
                    bound++;
                }
                catch (Exception e) when (e is IOException or UnauthorizedAccessException)
                {
                    unresolved++;
                }
            }

            // (2) 骨格 → 見た目メッシュ。候補は同一ソース/同一フォルダの SkinnedMesh に絞ってから読む(ジオメトリ bulk を全件読まない)。
            int previews = 0;
            List<AssetRecord> skinned = registry.Enumerate().Where(r => r.TypeId == SkinnedMeshTypeId).ToList();
            var meshSkeletonCache = new Dictionary<string, AssetId>(StringComparer.Ordinal);
            foreach (SkeletonCandidate skeleton in skeletons)
            {
                if (!mount.TryResolve(skeleton.Path, out string real) || string.IsNullOrEmpty(real) || !File.Exists(real)
                    || !AssetFile.TryReadHeader(real, out AssetFileHeader header)
                    || !AssetFile.PayloadLooksTagged(real, header))
                {
                    continue;
                }
                SkeletonAsset? asset;
                try
                {
                    asset = serializer.Read(real) as SkeletonAsset;
                }
                catch (Exception e) when (e is IOException or InvalidDataException or InvalidOperationException)
                {
                    continue;
                }
                if (asset == null || (asset.PreviewMesh.Value.IsValid && registry.TryGetAsset(asset.PreviewMesh.Value, out _)))
                {
                    continue;
                }
                string folder = ParentOf(skeleton.Path);
                var candidates = new List<MeshCandidate>();
                foreach (AssetRecord mesh in skinned)
                {
                    string? meshSource = sourceByPath.GetValueOrDefault(mesh.Path);
                    bool related = (!string.IsNullOrEmpty(skeleton.Source) && string.Equals(meshSource, skeleton.Source, StringComparison.OrdinalIgnoreCase))
                        || string.Equals(ParentOf(mesh.Path), folder, StringComparison.Ordinal);
                    if (!related)
                    {
                        continue;
                    }
                    if (!meshSkeletonCache.TryGetValue(mesh.Path, out AssetId usesSkeleton))
                    {
                        usesSkeleton = ReadMeshSkeleton(mesh.Path, mount, serializer);
                        meshSkeletonCache[mesh.Path] = usesSkeleton;
                    }
                    candidates.Add(new MeshCandidate(mesh.Path, mesh.AssetId, meshSource, usesSkeleton));
                }
                AssetId chosen = ChoosePreviewMesh(skeleton, candidates);
                if (!chosen.IsValid)
                {
                    unresolved++;
                    continue;
                }
                asset.PreviewMesh = new HardAssetId<SkinnedMeshAsset>(chosen);
                try
                {
                    File.WriteAllBytes(real, serializer.Write(asset, header.AssetId, header.EditorMetadata)); // 封筒維持
                    previews++;
                }
                catch (Exception e) when (e is IOException or UnauthorizedAccessException)
                {
                    unresolved++;
                }
            }
            return new Result(bound, previews, unresolved);
        }

        private static AssetId ReadMeshSkeleton(string virtualPath, IContentMount mount, AssetSerializer serializer)
        {
            if (!mount.TryResolve(virtualPath, out string real) || string.IsNullOrEmpty(real) || !File.Exists(real)
                || !AssetFile.TryReadHeader(real, out AssetFileHeader header) || !AssetFile.PayloadLooksTagged(real, header))
            {
                return default;
            }
            try
            {
                return serializer.Read(real) is SkinnedMeshAsset mesh ? mesh.Skeleton.Value : default;
            }
            catch (Exception e) when (e is IOException or InvalidDataException or InvalidOperationException)
            {
                return default;
            }
        }

        /// <summary>
        /// 骨格の見た目メッシュ: その骨格を使う SkinnedMesh のうち、(1) 同一ソースがちょうど 1 つならそれ、
        /// (2) 同一ソースに無ければ同一フォルダにちょうど 1 つならそれ。複数/0 は結ばない。
        /// (取り込み時は「同ソースの先頭」を採るが、後付けでは順序に根拠が無いので 1 つに限る。)
        /// </summary>
        public static AssetId ChoosePreviewMesh(SkeletonCandidate skeleton, IReadOnlyList<MeshCandidate> candidates)
        {
            List<MeshCandidate> usingThis = candidates.Where(m => m.Skeleton == skeleton.Id).ToList();
            if (!string.IsNullOrEmpty(skeleton.Source))
            {
                List<MeshCandidate> sameSource = usingThis
                    .Where(m => string.Equals(m.Source, skeleton.Source, StringComparison.OrdinalIgnoreCase)).ToList();
                if (sameSource.Count == 1)
                {
                    return sameSource[0].Id;
                }
                if (sameSource.Count > 1)
                {
                    return default;
                }
            }
            string folder = ParentOf(skeleton.Path);
            List<MeshCandidate> sameFolder = usingThis
                .Where(m => string.Equals(ParentOf(m.Path), folder, StringComparison.Ordinal)).ToList();
            return sameFolder.Count == 1 ? sameFolder[0].Id : default;
        }

        /// <summary>
        /// (1) クリップと同じソース(封筒の取り込み記録)から作られた骨格がちょうど 1 つならそれ。
        /// (2) 記録が無い/一致が無いときは、同じフォルダの骨格がちょうど 1 つならそれ。それ以外は無効 id(結ばない)。
        /// </summary>
        public static AssetId ChooseSkeleton(string clipPath, string? clipSource, IReadOnlyList<SkeletonCandidate> skeletons)
        {
            if (!string.IsNullOrEmpty(clipSource))
            {
                List<SkeletonCandidate> sameSource = skeletons
                    .Where(s => string.Equals(s.Source, clipSource, StringComparison.OrdinalIgnoreCase))
                    .ToList();
                if (sameSource.Count == 1)
                {
                    return sameSource[0].Id;
                }
                if (sameSource.Count > 1)
                {
                    return default; // 同一 FBX に骨格が複数 = 取り込み時に明示されるべき
                }
            }
            string folder = ParentOf(clipPath);
            List<SkeletonCandidate> sameFolder = skeletons
                .Where(s => string.Equals(ParentOf(s.Path), folder, StringComparison.Ordinal))
                .ToList();
            return sameFolder.Count == 1 ? sameFolder[0].Id : default;
        }

        private static string ParentOf(string virtualPath)
        {
            int slash = virtualPath.LastIndexOf('/');
            return slash > 0 ? virtualPath[..slash] : string.Empty;
        }
    }
}
