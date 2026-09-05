using System.Collections.Generic;
using ZenEditor.Core.Services;

namespace ZenEditor.ContentBrowser.Services
{
    /// <summary>台帳が扱う Content Browser ペインの最小契約(実体は IContentBrowserPane)。</summary>
    public interface IContentBrowserPane : IContentBrowserNavigator
    {
        /// <summary>このペインが表示中のフォルダ仮想パス。</summary>
        string CurrentFolder { get; }
    }

    /// <summary>
    /// 開いている Content Browser ペインの台帳(singleton)。「外部からの reveal」や「フォーカス元が特定できない
    /// コマンド」の飛び先 = <see cref="Active"/>(最後にフォーカスされたペイン。無ければ最初に開いたペイン)。
    /// 登録/解除は VM の ctor / Dispose、フォーカス通知は View の GotFocus から VM 経由で届く。
    /// </summary>
    public sealed class ContentBrowserPaneRegistry
    {
        private readonly List<IContentBrowserPane> _panes = new();
        private IContentBrowserPane? _lastFocused;

        public IReadOnlyList<IContentBrowserPane> Panes => _panes;

        public IContentBrowserPane? Active => _lastFocused ?? (_panes.Count > 0 ? _panes[0] : null);

        public void Register(IContentBrowserPane pane)
        {
            if (!_panes.Contains(pane))
            {
                _panes.Add(pane);
            }
        }

        public void Unregister(IContentBrowserPane pane)
        {
            _panes.Remove(pane);
            if (ReferenceEquals(_lastFocused, pane))
            {
                _lastFocused = null;
            }
        }

        public void NotifyFocused(IContentBrowserPane pane)
        {
            if (_panes.Contains(pane))
            {
                _lastFocused = pane;
            }
        }
    }

    /// <summary>
    /// 「アセットを表示」の受け口。Details / ReferenceViewer / MaterialInstance 等の外部呼び出しを
    /// アクティブなペインへ中継する(呼び出し元は複数ペイン化を知らなくてよい)。
    /// </summary>
    public sealed class ContentBrowserNavigatorBroker : IContentBrowserNavigator
    {
        private readonly ContentBrowserPaneRegistry _registry;

        public ContentBrowserNavigatorBroker(ContentBrowserPaneRegistry registry)
        {
            _registry = registry;
        }

        public void RevealAsset(string assetVirtualPath) => _registry.Active?.RevealAsset(assetVirtualPath);
    }
}
