using System;
using System.Collections.Generic;
using System.Threading.Tasks;
using ZenEditor.Core.Assets;
using ZenEditor.UI;

namespace ZenEditor.AssetTools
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
    /// 特定の<b>アセット型</b>(または拡張子)に対する編集ウィジェットを提供する。
    /// .znasset は <see cref="AssetType"/>(CLR 型)で振り分ける(拡張子・後勝ちではない)。
    /// ヘッダ型を持たない生ファイル(C# スクリプト等)は <see cref="Extension"/> で振り分ける。
    /// ウィンドウ生成方法(別ウィンドウ/ドックドキュメント/外部 IDE 等)は実装側の自由。
    /// </summary>
    public interface IAssetEditorProvider
    {
        /// <summary>このプロバイダが開くアセットの CLR 型。拡張子振り分けのプロバイダは null。</summary>
        Type? AssetType { get; }

        /// <summary>このプロバイダが開く拡張子(小文字・ドット付き。例 ".cs")。型振り分けのプロバイダは null。</summary>
        string? Extension => null;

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

        /// <summary>
        /// 「同じアセットのエディタが既に開いていれば前面化する」フック(App 合成が
        /// EditorTabWindow.TryActivateExisting を結線)。true = 既存を前面化した。
        /// <see cref="OpenAssetAsync"/> が provider へ振り分ける**前に**必ず通す —
        /// アセットエディタは既定で「1 アセット = 1 エディタ」になる(provider 個別実装に依存しない)。
        /// </summary>
        Func<AssetId, bool>? ActivateExisting { get; set; }
    }

    public sealed class AssetEditorService : IAssetEditorService
    {
        private readonly Dictionary<Type, IAssetEditorProvider> _byType = new();
        private readonly Dictionary<string, IAssetEditorProvider> _byExtension = new(StringComparer.OrdinalIgnoreCase);
        private IAssetEditorProvider? _fallback;

        public void RegisterProvider(IAssetEditorProvider provider)
        {
            if (provider.AssetType is { } type)
            {
                _byType[type] = provider;
            }
            if (provider.Extension is { } extension)
            {
                _byExtension[extension] = provider;
            }
        }

        public void RegisterFallback(IAssetEditorProvider provider) => _fallback = provider;

        public bool CanOpen(AssetEditorRequest request) => Resolve(request) != null;

        public Func<AssetId, bool>? ActivateExisting { get; set; }

        public Task OpenAssetAsync(AssetEditorRequest request)
        {
            // 集中重複ガード: 既に開いているエディタタブがあれば新規オープンせず前面化(+点滅で誘導)。
            if (request.AssetId.IsValid && ActivateExisting?.Invoke(request.AssetId) == true)
            {
                return Task.CompletedTask;
            }
            return Resolve(request)?.OpenAsync(request) ?? Task.CompletedTask;
        }

        // 解決順: CLR 型(.znasset のヘッダ型) → 拡張子(型を持たない生ファイル) → フォールバック。
        private IAssetEditorProvider? Resolve(AssetEditorRequest request)
        {
            if (request.AssetType != null && _byType.TryGetValue(request.AssetType, out IAssetEditorProvider? byType))
            {
                return byType;
            }
            if (!string.IsNullOrEmpty(request.Extension) && _byExtension.TryGetValue(request.Extension, out IAssetEditorProvider? byExtension))
            {
                return byExtension;
            }
            return _fallback;
        }
    }
}
