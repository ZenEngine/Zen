using System;
using System.Threading.Tasks;
using ZenEditor.RuntimePreview;
using ZenEditor.UI;
using ZenEditor.AssetTools;
using ZenEditor.Core.Assets;

namespace ZenEditor.App.AssetEditors
{
    /// <summary>
    /// SkinnedMesh のダブルクリック → 3D ビューアタブ(StaticMesh と同じ埋め込みビューア。
    /// バインドポーズ表示)。型 ID('MSKN')でランタイム側が SkinnedMeshComponent 経路へ振り分ける。
    /// </summary>
    public sealed class SkinnedMeshAssetEditorProvider : IAssetEditorProvider
    {
        private static readonly AssetTypeId SkinnedMeshAssetTypeId = AssetTypeId.Of(typeof(SkinnedMeshAsset));

        private readonly AssetPreviewService _preview;

        public SkinnedMeshAssetEditorProvider(AssetPreviewService preview)
        {
            _preview = preview;
        }

        public Type AssetType => typeof(SkinnedMeshAsset);

        public Task OpenAsync(AssetEditorRequest request)
        {
            _preview.Open(request.AssetId, SkinnedMeshAssetTypeId);
            return Task.CompletedTask;
        }
    }
}
