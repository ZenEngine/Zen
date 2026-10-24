using ZenEditor.App.Viewport;
using ZenEditor.Core.Assets;
using ZenEditor.Operations.Headless;

namespace ZenEditor.App.Operations
{
    /// <summary>
    /// op(terrain.paint / layers / field-rows / import-heightmap と、その Undo / Redo)が地形アセットを書き換えたときの追従:
    /// Terrain パネルとランタイムの表示(ライブ cook / セクタ差分)・中身に従う派生物へ <see cref="TerrainToolState"/> で流す
    /// (GUI の編集と同じ通知)。
    /// </summary>
    internal sealed class TerrainAssetEditObserver(TerrainToolState toolState) : IAssetEditObserver
    {
        public void OnAssetEdited(Asset asset)
        {
            if (asset is TerrainAsset terrain)
            {
                toolState.NotifyTerrainAssetChanged(terrain);
            }
        }
    }
}
