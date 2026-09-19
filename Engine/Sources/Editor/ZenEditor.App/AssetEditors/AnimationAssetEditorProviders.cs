using System;
using System.Threading.Tasks;
using ZenEditor.RuntimePreview;
using ZenEditor.UI;
using ZenEditor.AssetTools;
using ZenEditor.Core.Assets;

namespace ZenEditor.App.AssetEditors
{
    /// <summary>
    /// Skeleton のダブルクリック → アニメプレビュータブ(bind pose のボーン表示+joint 階層)。
    /// 型 ID('SKEL')で合成ルートがアニメプレビューシェルへ、ランタイムがボーン表示経路へ振り分ける。
    /// </summary>
    public sealed class SkeletonAssetEditorProvider : IAssetEditorProvider
    {
        private static readonly AssetTypeId SkeletonAssetTypeId = AssetTypeId.Of(typeof(SkeletonAsset));

        private readonly AssetPreviewService _preview;

        public SkeletonAssetEditorProvider(AssetPreviewService preview)
        {
            _preview = preview;
        }

        public Type AssetType => typeof(SkeletonAsset);

        public Task OpenAsync(AssetEditorRequest request)
        {
            _preview.Open(request.AssetId, SkeletonAssetTypeId);
            return Task.CompletedTask;
        }
    }

    /// <summary>
    /// AnimClip のダブルクリック → アニメプレビュータブ(ボーン再生+タイムライン)。
    /// 表示骨格は VM が AnimClipAsset.Skeleton(取り込み時に確定)で解決して
    /// SetAnimPreviewContext で送る — product は skeleton 参照を持たない(pathHash 疎結合)。
    /// </summary>
    public sealed class AnimClipAssetEditorProvider : IAssetEditorProvider
    {
        private static readonly AssetTypeId AnimClipAssetTypeId = AssetTypeId.Of(typeof(AnimClipAsset));

        private readonly AssetPreviewService _preview;

        public AnimClipAssetEditorProvider(AssetPreviewService preview)
        {
            _preview = preview;
        }

        public Type AssetType => typeof(AnimClipAsset);

        public Task OpenAsync(AssetEditorRequest request)
        {
            _preview.Open(request.AssetId, AnimClipAssetTypeId);
            return Task.CompletedTask;
        }
    }
}
