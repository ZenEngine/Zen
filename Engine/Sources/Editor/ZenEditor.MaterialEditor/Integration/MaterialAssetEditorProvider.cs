using System;
using Avalonia;
using Avalonia.Controls;
using Avalonia.Controls.ApplicationLifetimes;
using ZenEditor.Extensibility;

namespace ZenEditor.MaterialEditor.Integration
{
    /// <summary>
    /// ".material" を開くと(コンテンツブラウザのダブルクリック → IAssetEditorService 経由で)
    /// マテリアルエディタ ウィンドウを開く。後勝ち登録なので本体既定のプレースホルダを上書きする。
    /// </summary>
    public sealed class MaterialAssetEditorProvider : IAssetEditorProvider
    {
        public bool CanHandle(AssetEditorRequest request) =>
            string.Equals(request.Extension, ".material", StringComparison.OrdinalIgnoreCase);

        public void Open(AssetEditorRequest request)
        {
            Window? owner = (Application.Current?.ApplicationLifetime as IClassicDesktopStyleApplicationLifetime)?.MainWindow;
            MaterialEditorLauncher.OpenNew(owner);
        }
    }
}
