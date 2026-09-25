using System;
using ZenEditor.Core.Modules;
using ZenEditor.AssetTools;

namespace ZenEditor.UiLayoutEditor.Integration
{
    /// <summary>
    /// UI レイアウトエディタの配線(DI 構築後)。アセット型は UiLayout ドメインが既に登録しているので、
    /// ここは「開く経路」= <see cref="IAssetEditorProvider"/> の登録だけでよい。
    /// </summary>
    public sealed class UiLayoutEditorContribution : IModuleContribution
    {
        private readonly IAssetEditorService _editors;
        private readonly IServiceProvider _services;

        public UiLayoutEditorContribution(IAssetEditorService editors, IServiceProvider services)
        {
            _editors = editors;
            _services = services;
        }

        public void Contribute() =>
            _editors.RegisterProvider(new UiLayoutAssetEditorProvider(_services));
    }
}
