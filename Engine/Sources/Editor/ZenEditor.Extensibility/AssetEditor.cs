namespace ZenEditor.Extensibility
{
    /// <summary>アセットを開く要求。型(拡張子)で開くエディタを振り分ける。</summary>
    public sealed class AssetEditorRequest
    {
        /// <summary>仮想アセットパス（例: "/Assets/Foo.png"）。</summary>
        public required string VirtualPath { get; init; }

        /// <summary>実ファイルパス（解決できた場合）。</summary>
        public string? RealPath { get; init; }

        /// <summary>小文字・ドット付きの拡張子（例: ".png"）。フォーマット未確定なので拡張子で判別する。</summary>
        public string Extension { get; init; } = string.Empty;
    }

    /// <summary>
    /// 特定種類のアセットに対する編集ウィンドウを提供する。
    /// プラグインや本体が型ごとに登録する（CanHandle で対象を判定）。
    /// ウィンドウ生成方法(別ウィンドウ/ドックドキュメント等)は実装側の自由。
    /// </summary>
    public interface IAssetEditorProvider
    {
        bool CanHandle(AssetEditorRequest request);

        void Open(AssetEditorRequest request);
    }

    /// <summary>
    /// アセットダブルクリック時に、登録済みプロバイダへ振り分けてエディタを開くサービス。
    /// </summary>
    public interface IAssetEditorService
    {
        /// <summary>エディタプロバイダを登録する。後から登録したものが優先される。</summary>
        void RegisterProvider(IAssetEditorProvider provider);

        bool CanOpen(AssetEditorRequest request);

        /// <summary>対応プロバイダがあれば開く。無ければ何もしない。</summary>
        void OpenAsset(AssetEditorRequest request);
    }

    public sealed class AssetEditorService : IAssetEditorService
    {
        private readonly List<IAssetEditorProvider> _providers = new();

        public void RegisterProvider(IAssetEditorProvider provider) => _providers.Add(provider);

        public bool CanOpen(AssetEditorRequest request) => Resolve(request) != null;

        public void OpenAsset(AssetEditorRequest request) => Resolve(request)?.Open(request);

        // 後勝ち: 型別の具体プロバイダを後から登録すれば既定フォールバックを上書きできる。
        private IAssetEditorProvider? Resolve(AssetEditorRequest request)
        {
            for (int i = _providers.Count - 1; i >= 0; --i)
            {
                if (_providers[i].CanHandle(request))
                {
                    return _providers[i];
                }
            }
            return null;
        }
    }
}
