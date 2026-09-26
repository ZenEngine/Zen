using System;
using System.Windows.Input;
using ZenEditor.Core.Modules;
using ZenEditor.AssetTools;
using ZenEditor.UI;
using ZenEditor.UiLayoutEditor.ViewModels;

namespace ZenEditor.UiLayoutEditor.Integration
{
    /// <summary>UI レイアウトエディタのメニュー拡張ポイント。</summary>
    public static class UiLayoutEditorMenuIds
    {
        /// <summary>ウィジェットの右クリックメニュー(階層の行・プレビュー上の部品で共通。文脈 Source = エディタの VM、対象 = 選択)。</summary>
        public const string WidgetContextMenu = "UiLayoutEditor.Widget.ContextMenu";
    }

    /// <summary>
    /// UI レイアウトエディタの配線(DI 構築後)。アセット型は UiLayout ドメインが既に登録しているので、
    /// 開く経路(<see cref="IAssetEditorProvider"/>)と、ウィジェットの右クリックメニューを登録する。
    /// </summary>
    public sealed class UiLayoutEditorContribution : IModuleContribution
    {
        private readonly IAssetEditorService _editors;
        private readonly IServiceProvider _services;
        private readonly ICommandRegistry _commands;
        private readonly IKeymap _keymap;
        private readonly IMenuService _menus;

        public UiLayoutEditorContribution(IAssetEditorService editors, IServiceProvider services,
            ICommandRegistry commands, IKeymap keymap, IMenuService menus)
        {
            _editors = editors;
            _services = services;
            _commands = commands;
            _keymap = keymap;
            _menus = menus;
        }

        public void Contribute()
        {
            _editors.RegisterProvider(new UiLayoutAssetEditorProvider(_services));
            RegisterWidgetCommands(_commands, _keymap, _menus);
        }

        /// <summary>ウィジェット操作(対象 = 開いているエディタの選択)。実体は VM のコマンド = 可否・Undo は VM の真実のまま。</summary>
        public static void RegisterWidgetCommands(ICommandRegistry commands, IKeymap keymap, IMenuService menus)
        {
            Register(commands, "UiLayout.Duplicate", "Duplicate", vm => vm.DuplicateSelectedCommand);
            Register(commands, "UiLayout.Delete", "Delete", vm => vm.DeleteSelectedCommand);
            Register(commands, "UiLayout.MoveUp", "Move Up", vm => vm.MoveUpCommand);
            Register(commands, "UiLayout.MoveDown", "Move Down", vm => vm.MoveDownCommand);

            // 割り当ては階層の TreeDataGrid.KeyBindings が実際に受ける(タブを別窓へ出しても効く)。
            // keymap にも同じ割り当てを置くのは、メニューにショートカットを表示するため(処理済みのキーは keymap へ来ない)。
            Bind(keymap, ModKeys.Ctrl, "D", "UiLayout.Duplicate");
            Bind(keymap, ModKeys.None, "Delete", "UiLayout.Delete");
            Bind(keymap, ModKeys.Alt, "Up", "UiLayout.MoveUp");
            Bind(keymap, ModKeys.Alt, "Down", "UiLayout.MoveDown");

            menus.Menu(UiLayoutEditorMenuIds.WidgetContextMenu).Section("Edit").Title("Edit")
                .Add("UiLayout.Duplicate")
                .Add("UiLayout.Delete");
            menus.Menu(UiLayoutEditorMenuIds.WidgetContextMenu).Section("Order").Title("Order")
                .Add("UiLayout.MoveUp")
                .Add("UiLayout.MoveDown");
        }

        private static void Register(ICommandRegistry commands, string id, string title,
            Func<UiLayoutEditorViewModel, ICommand> command) =>
            commands.Register(new CommandDescriptor
            {
                Id = id,
                Title = title,
                Category = "UI Layout",
                CanExecute = ctx => ctx.Source is UiLayoutEditorViewModel vm && command(vm).CanExecute(null),
                Execute = ctx =>
                {
                    if (ctx.Source is UiLayoutEditorViewModel vm && command(vm).CanExecute(null))
                    {
                        command(vm).Execute(null);
                    }
                },
            });

        private static void Bind(IKeymap keymap, ModKeys mods, string key, string commandId) =>
            keymap.Add(new KeyBinding
            {
                Chord = new KeyChord(mods, key),
                CommandId = commandId,
                When = ctx => ctx.Keys.GetString("focusedPanel") == "UiLayout.Hierarchy",
            });
    }
}
