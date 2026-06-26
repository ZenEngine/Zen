using System;
using Avalonia;
using Avalonia.Controls;
using Avalonia.Controls.ApplicationLifetimes;
using ZenEditor.Extensibility;

using ZenEditor.Material;
namespace ZenEditor.MaterialEditor.Integration
{
    /// <summary>
    /// <see cref="MaterialAsset"/> 型を開くとマテリアルエディタ ウィンドウを開く。アセット型で振り分ける。
    /// </summary>
    public sealed class MaterialAssetEditorProvider : IAssetEditorProvider
    {
        public Type AssetType => typeof(MaterialAsset);

        public System.Threading.Tasks.Task OpenAsync(AssetEditorRequest request)
        {
            Window? owner = (Application.Current?.ApplicationLifetime as IClassicDesktopStyleApplicationLifetime)?.MainWindow;
            MaterialEditorLauncher.OpenNew(owner);
            return System.Threading.Tasks.Task.CompletedTask;
        }
    }
}
