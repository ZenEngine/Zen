using Avalonia;
using Avalonia.Controls;
using Avalonia.Controls.ApplicationLifetimes;
using ZenEditor.Core.Modules;
using ZenEditor.Core.Services;
using ZenEditor.Extensibility;

namespace ZenEditor.MaterialEditor.Integration
{
    /// <summary>
    /// マテリアルエディタの本体エディタへの統合(自己登録)。アセット型別エディタ(provider)、
    /// "Material Editor" を開くコマンド + Window メニュー配置、ノードエディタの MenuBar を登録する。
    /// 1モジュール=1コントリビュート。
    /// </summary>
    public sealed class MaterialEditorContribution : IModuleContribution
    {
        private readonly IAssetEditorService _editors;
        private readonly ICommandRegistry _commands;
        private readonly IMenuService _menus;
        private readonly IUndoService _undo;

        public MaterialEditorContribution(
            IAssetEditorService editors,
            ICommandRegistry commands,
            IMenuService menus,
            IUndoService undo)
        {
            _editors = editors;
            _commands = commands;
            _menus = menus;
            _undo = undo;
        }

        private static Window? Owner =>
            (Application.Current?.ApplicationLifetime as IClassicDesktopStyleApplicationLifetime)?.MainWindow;

        public void Contribute()
        {
            // "Material" 型はマテリアルエディタ ウィンドウで開く(アセット型で振り分け)。
            _editors.RegisterProvider(new MaterialAssetEditorProvider());

            // メニュー/コマンドからも空のマテリアルエディタを開ける(従来 CoreShell にあった項目を移設)。
            _commands.Register(new CommandDescriptor
            {
                Id = "Window.MaterialEditor", Title = "Material Editor (sample)", Category = "Window",
                Execute = _ => MaterialEditorLauncher.OpenNew(Owner, _undo),
            });
            _menus.Menu("MainMenu/Window").Section("Dev")
                .Add("Window.MaterialEditor");

            // マテリアルエディタの MenuBar(File / Edit / Add)。各ウィンドウがこの menuId を描画する。
            MaterialEditorMenu.Register(_commands, _menus);
        }
    }
}
