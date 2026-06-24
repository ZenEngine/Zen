using System;
using System.Threading.Tasks;
using ZenEditor.Core.Assets;
using ZenEditor.Core.Services;
using ZenEditor.Extensibility;

namespace ZenEditor.App.AssetEditors
{
    /// <summary>
    /// World(シーン)型はダブルクリックで<b>編集ウィンドウを開かず</b>、そのシーンを開く(<see cref="ISceneService.OpenSceneAsync"/>)。
    /// </summary>
    public sealed class WorldSceneEditorProvider : IAssetEditorProvider
    {
        private readonly ISceneService _scene;

        public WorldSceneEditorProvider(ISceneService scene) => _scene = scene;

        public Type AssetType => typeof(WorldAsset);

        // OpenSceneAsync の Task をそのまま返す(fire-and-forget しない。例外は呼び出し境界で観測される)。
        public Task OpenAsync(AssetEditorRequest request) => _scene.OpenSceneAsync(request.VirtualPath);
    }
}
