using System;
using System.Reflection;
using System.Threading.Tasks;
using ZenEditor.AssetTools;
using ZenEditor.Core.Assets;
using ZenEditor.Core.Services;
using ZenEditor.UI;
using ZenEditor.UndoRedo;

namespace ZenEditor.App.AssetEditors
{
    /// <summary>
    /// 型別エディタが無い型のフォールバック(<see cref="IAssetEditorService.RegisterFallback"/>)。
    /// アセットの CLR 型(.znasset のヘッダから逆引き済み)が分かって読めるなら、データ資産の共通編集画面
    /// (<see cref="DetailsAssetEditor"/> = 反射の詳細パネル)で開く。専用の編集画面を作るまでの既定がこれ。
    /// 型が分からない(登録の無い型 ID・拡張子だけの生ファイル)か読めないときだけ仮窓(<see cref="PlaceholderAssetEditorProvider"/>)。
    /// </summary>
    internal sealed class DetailsFallbackAssetEditorProvider : IAssetEditorProvider
    {
        private readonly IAssetManager _assets;
        private readonly IAssetTypeRegistry _types;
        private readonly IUndoRedo? _undo;
        private readonly IClipboardService? _clipboard;
        private readonly ZenEditor.DetailPanel.IPropertyEditorRegistry _editors;
        private readonly PlaceholderAssetEditorProvider _placeholder = new();

        public DetailsFallbackAssetEditorProvider(IAssetManager assets, IAssetTypeRegistry types, IUndoRedo? undo,
            IClipboardService? clipboard, ZenEditor.DetailPanel.IPropertyEditorRegistry editors)
        {
            _assets = assets;
            _types = types;
            _undo = undo;
            _clipboard = clipboard;
            _editors = editors;
        }

        public Type AssetType => typeof(object); // フォールバック登録なので型キーは使われない

        public async Task OpenAsync(AssetEditorRequest request)
        {
            Type? type = request.AssetType;
            if (type == null || !typeof(Asset).IsAssignableFrom(type) || type.IsAbstract || !request.AssetId.IsValid)
            {
                await _placeholder.OpenAsync(request);
                return;
            }
            // LoadAssetAsync<T> は型付きなので、ヘッダの型で閉じた汎用メソッドを呼ぶ。
            MethodInfo open = typeof(DetailsFallbackAssetEditorProvider)
                .GetMethod(nameof(OpenTypedAsync), BindingFlags.Instance | BindingFlags.NonPublic)!
                .MakeGenericMethod(type);
            bool opened = await (Task<bool>)open.Invoke(this, [request])!;
            if (!opened)
            {
                await _placeholder.OpenAsync(request);
            }
        }

        private async Task<bool> OpenTypedAsync<TAsset>(AssetEditorRequest request) where TAsset : Asset
        {
            AssetHandle<TAsset> handle = await _assets.LoadAssetAsync<TAsset>(request.AssetId);
            if (!_assets.TryGet(handle, out TAsset asset))
            {
                return false;
            }
            string title = _types.TryGetType(typeof(TAsset), out AssetTypeDescriptor descriptor) ? descriptor.DisplayName : typeof(TAsset).Name;
            DetailsAssetEditor.Open(asset, title, request.VirtualPath, _undo, _clipboard, _assets, _editors);
            return true;
        }
    }
}
