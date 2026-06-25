using System;
using System.Collections.Generic;
using System.Threading.Tasks;
using ZenEditor.Core.Assets;

namespace ZenEditor.Extensibility
{
    /// <summary>アセットを開く要求。アセット型(<see cref="AssetType"/> = CLR 型)で開くエディタを振り分ける。</summary>
    public sealed class AssetEditorRequest
    {
        /// <summary>仮想アセットパス（例: "/Assets/Foo.znasset"）。</summary>
        public required string VirtualPath { get; init; }

        /// <summary>アセットの安定 id(.znasset ヘッダ由来)。未解決は <see cref="AssetId.Empty"/>。
        /// 開く側はこの id で <c>AssetManager.LoadAssetAsync</c> からロードする(実パスは扱わない)。</summary>
        public AssetId AssetId { get; init; }

        /// <summary>小文字・ドット付きの拡張子（例: ".znasset"）。</summary>
        public string Extension { get; init; } = string.Empty;

        /// <summary>アセットの CLR 型(.znasset ヘッダ uint から逆引き済み)。振り分けキー。解決できなければ null。</summary>
        public Type? AssetType { get; init; }
    }

    /// <summary>
    /// 特定の<b>アセット型</b>に対する編集ウィジェットを提供する。型ごとに1つ登録し、
    /// <see cref="AssetType"/>(CLR 型)で振り分ける(拡張子・後勝ちではない)。
    /// ウィンドウ生成方法(別ウィンドウ/ドックドキュメント等)は実装側の自由。
    /// </summary>
    public interface IAssetEditorProvider
    {
        /// <summary>このプロバイダが開くアセットの CLR 型。</summary>
        Type AssetType { get; }

        /// <summary>アセットを開く。ウィンドウ生成のみで同期完結する実装は <see cref="Task.CompletedTask"/> を返す。</summary>
        Task OpenAsync(AssetEditorRequest request);
    }

    /// <summary>
    /// アセットダブルクリック時に、<b>アセット型</b>で対応プロバイダへ振り分けてエディタを開くサービス。
    /// </summary>
    public interface IAssetEditorService
    {
        /// <summary>型別エディタを登録する(同一型は後の登録で置き換え)。</summary>
        void RegisterProvider(IAssetEditorProvider provider);

        /// <summary>型別エディタが無い型のための既定(フォールバック)。</summary>
        void RegisterFallback(IAssetEditorProvider provider);

        bool CanOpen(AssetEditorRequest request);

        /// <summary>型に対応するエディタ(無ければフォールバック)で開く。</summary>
        Task OpenAssetAsync(AssetEditorRequest request);
    }

    public sealed class AssetEditorService : IAssetEditorService
    {
        private readonly Dictionary<Type, IAssetEditorProvider> _byType = new();
        private IAssetEditorProvider? _fallback;

        public void RegisterProvider(IAssetEditorProvider provider) =>
            _byType[provider.AssetType] = provider;

        public void RegisterFallback(IAssetEditorProvider provider) => _fallback = provider;

        public bool CanOpen(AssetEditorRequest request) => Resolve(request) != null;

        public Task OpenAssetAsync(AssetEditorRequest request) =>
            Resolve(request)?.OpenAsync(request) ?? Task.CompletedTask;

        private IAssetEditorProvider? Resolve(AssetEditorRequest request) =>
            request.AssetType != null && _byType.TryGetValue(request.AssetType, out IAssetEditorProvider? provider)
                ? provider : _fallback;
    }
}
