using ZenEditor.Core.Assets;
using ZenEditor.Core.Modules;
using ZenEditor.UI;
using ZenEditor.AssetTools;
using ZenEditor.Reflection;

namespace ZenEditor.UiLayoutEditor.Integration
{
    /// <summary>
    /// UI レイアウトエディタの配線(DI 構築後)。アセット型は Core が既に登録しているので、
    /// ここは「開く経路」= <see cref="IAssetEditorProvider"/> の登録だけでよい。
    /// </summary>
    public sealed class UiLayoutEditorContribution : IModuleContribution
    {
        private readonly IAssetEditorService _editors;
        private readonly IAssetManager _assets;
        private readonly TypeRegistry _registry;

        public UiLayoutEditorContribution(IAssetEditorService editors, IAssetManager assets, TypeRegistry registry)
        {
            _editors = editors;
            _assets = assets;
            _registry = registry;
        }

        public void Contribute() =>
            _editors.RegisterProvider(new UiLayoutAssetEditorProvider(_assets, _registry));
    }
}
