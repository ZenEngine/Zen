using ZenEditor.Core.Modules;
using ZenEditor.Extensibility;
using ZenEditor.SceneOutliner.ViewModels;

namespace ZenEditor.App.Plugins.Contributions
{
    /// <summary>
    /// アウトライナーの Rename/Delete。対象は「フォーカス中の Outliner VM」(<c>ctx.Source</c>)。
    /// 右クリックは MenuExtensions が、F2/Delete は InputManager が、その VM を Source に載せる。
    /// </summary>
    internal sealed class OutlinerContribution : IModuleContribution
    {
        private readonly ICommandRegistry _commands;
        private readonly IKeymap _keymap;
        private readonly IMenuService _menus;

        public OutlinerContribution(ICommandRegistry commands, IKeymap keymap, IMenuService menus)
        {
            _commands = commands;
            _keymap = keymap;
            _menus = menus;
        }

        public void Contribute()
        {
            _commands.Register(new CommandDescriptor
            {
                Id = "Outliner.Rename",
                Title = "Rename",
                Category = "Outliner",
                CanExecute = ctx => (ctx.Source as SceneOutlinerViewModel)?.CanRenameSelected ?? false,
                Execute = ctx => (ctx.Source as SceneOutlinerViewModel)?.BeginRenameSelected(),
            });
            _commands.Register(new CommandDescriptor
            {
                Id = "Outliner.Delete",
                Title = "Delete",
                Category = "Outliner",
                CanExecute = ctx => (ctx.Source as SceneOutlinerViewModel)?.SelectedItems.Count > 0,
                Execute = ctx => (ctx.Source as SceneOutlinerViewModel)?.DeleteSelected(),
            });
            _commands.Register(new CommandDescriptor
            {
                Id = "Outliner.SelectAll",
                Title = "Select All",
                Category = "Outliner",
                CanExecute = ctx => ctx.Source is SceneOutlinerViewModel,
                Execute = ctx => (ctx.Source as SceneOutlinerViewModel)?.SelectAll(),
            });

            _keymap.Add(new KeyBinding
            {
                Chord = new KeyChord(ModKeys.None, "F2"),
                CommandId = "Outliner.Rename",
                When = ctx => ctx.Keys.GetString("focusedPanel") == "Outliner",
            });
            _keymap.Add(new KeyBinding
            {
                Chord = new KeyChord(ModKeys.None, "Delete"),
                CommandId = "Outliner.Delete",
                When = ctx => ctx.Keys.GetString("focusedPanel") == "Outliner",
            });
            _keymap.Add(new KeyBinding
            {
                Chord = new KeyChord(ModKeys.Ctrl, "A"),
                CommandId = "Outliner.SelectAll",
                When = ctx => ctx.Keys.GetString("focusedPanel") == "Outliner",
            });

            _menus.Menu(MenuIds.OutlinerContextMenu).Section("Edit")
                .Add("Outliner.Rename")
                .Add("Outliner.Delete");
        }
    }
}
