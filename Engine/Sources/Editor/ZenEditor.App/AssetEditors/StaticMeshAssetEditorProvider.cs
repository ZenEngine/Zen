using System;
using System.Threading.Tasks;
using ZenEditor.RuntimePreview;
using ZenEditor.UI;
using ZenEditor.AssetTools;
using ZenEditor.Core.Assets;

namespace ZenEditor.App.AssetEditors
{
    /// <summary>
    /// StaticMesh のダブルクリック → 3D ビューアタブ(ランタイムの第 2 窓を埋め込み)。
    /// 実体は <see cref="AssetPreviewService"/>(窓生成・cook 登録・型付き Open 送信)。
    /// </summary>
    public sealed class StaticMeshAssetEditorProvider : IAssetEditorProvider
    {
        private readonly AssetPreviewService _preview;

        public StaticMeshAssetEditorProvider(AssetPreviewService preview)
        {
            _preview = preview;
        }

        public Type AssetType => typeof(StaticMeshAsset);

        public Task OpenAsync(AssetEditorRequest request)
        {
            _preview.Open(request.AssetId); // assetType 0 = StaticMesh 既定(wire の fourCC)
            return Task.CompletedTask;
        }
    }
}
