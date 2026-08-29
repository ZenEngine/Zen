using System;
using System.Threading.Tasks;
using ZenEditor.Core.Assets;
using ZenEditor.Core.Services;
using ZenEditor.UI;
using ZenEditor.AssetTools;

namespace ZenEditor.App.AssetEditors
{
    /// <summary>
    /// Level 型はダブルクリックで<b>編集ウィンドウを開かず</b>、そのシーンを開く(<see cref="ISceneService.OpenSceneAsync"/>)。
    /// </summary>
    public sealed class LevelEditorProvider : IAssetEditorProvider
    {
        private readonly ISceneService _scene;

        public LevelEditorProvider(ISceneService scene) => _scene = scene;

        public Type AssetType => typeof(LevelAsset);

        // id でシーンを開く。await して例外を呼び出し境界で観測させる(fire-and-forget しない)。
        // id 未解決なら何もしない。OpenSceneAsync の成否(bool)はここでは使わない。
        public async Task OpenAsync(AssetEditorRequest request)
        {
            if (request.AssetId.IsValid)
            {
                await _scene.OpenSceneAsync(new AssetId<LevelAsset>(request.AssetId));
            }
        }
    }
}
