using System;
using System.IO;
using ZenEditor.Core.Assets;

namespace ZenEditor.Mesh
{
    /// <summary>
    /// アニメ表示(プレビュー窓 / AnimClip サムネイル)の骨格と見た目メッシュの解決。
    /// 出どころはアセット自身の EditorOnly 参照だけ(<see cref="AnimClipAsset.Skeleton"/> /
    /// <see cref="SkeletonAsset.PreviewMesh"/>)。取り込みが確定し、ユーザーが差し替えられる。
    /// 未設定は「無し」として返す(推測で結ばない)。
    /// </summary>
    public sealed class AnimationPreviewResolver
    {
        private readonly IAssetRegistry _registry;
        private readonly IContentMount _mount;
        private readonly AssetSerializer _serializer;

        public AnimationPreviewResolver(IAssetRegistry registry, IContentMount mount, AssetSerializer serializer)
        {
            _registry = registry;
            _mount = mount;
            _serializer = serializer;
        }

        /// <summary>クリップの骨格。未設定/欠落は無効 id。</summary>
        public AssetId ResolveSkeleton(AssetId clip) =>
            Read(clip) is AnimClipAsset clipAsset && Exists(clipAsset.Skeleton.Value) ? clipAsset.Skeleton.Value : default;

        /// <summary>骨格の見た目メッシュ(<see cref="SkeletonAsset.PreviewMesh"/>)。未設定/欠落は無効 id = ボーン表示のみ。</summary>
        public AssetId ResolvePreviewMesh(AssetId skeleton) =>
            skeleton.IsValid && Read(skeleton) is SkeletonAsset skeletonAsset && Exists(skeletonAsset.PreviewMesh.Value)
                ? skeletonAsset.PreviewMesh.Value : default;

        // 存在確認は registry(削除済みアセットを送らない)。
        private bool Exists(AssetId id) => id.IsValid && _registry.TryGetAsset(id, out _);

        private Asset? Read(AssetId id)
        {
            if (!_registry.TryGetAsset(id, out AssetRecord record)
                || !_mount.TryResolve(record.Path, out string realPath) || string.IsNullOrEmpty(realPath))
            {
                return null;
            }
            try
            {
                return _serializer.Read(realPath);
            }
            catch (Exception e) when (e is IOException or InvalidDataException or InvalidOperationException)
            {
                return null; // 旧形式(未移行)等 = 未設定扱い
            }
        }
    }
}
