using System;
using System.Threading.Tasks;
using ZenEditor.App.Viewport;
using ZenEditor.Extensibility;
using ZenEditor.Core.Assets;

namespace ZenEditor.App.AssetEditors
{
    /// <summary>
    /// StaticMesh のダブルクリック → 3D ビューアタブ(ランタイムの第 2 窓を埋め込み)。
    /// 実体は <see cref="MeshPreviewService"/>(タブ表示・cook 登録・型付き Open 送信)。
    /// </summary>
    public sealed class StaticMeshAssetEditorProvider : IAssetEditorProvider
    {
        private readonly MeshPreviewService _preview;

        public StaticMeshAssetEditorProvider(MeshPreviewService preview)
        {
            _preview = preview;
        }

        public Type AssetType => typeof(StaticMeshAsset);

        public Task OpenAsync(AssetEditorRequest request)
        {
            _preview.Open(request.AssetId);
            return Task.CompletedTask;
        }
    }
}
