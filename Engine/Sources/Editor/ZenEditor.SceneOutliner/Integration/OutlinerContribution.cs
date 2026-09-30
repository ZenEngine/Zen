using ZenEditor.Core.Modules;
using ZenEditor.UI;
using ZenEditor.SceneOutliner.ViewModels;

namespace ZenEditor.SceneOutliner.Integration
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

            // フォルダ(エディタ専用の整理。Docs/Design/OutlinerFolders.md)。Outliner.Delete はフォルダを中身ごと消す。
            // 中身を残してフォルダだけを外すのは Outliner.DissolveFolder。
            _commands.Register(new CommandDescriptor
            {
                Id = "Outliner.NewFolder",
                Title = "New Folder",
                Category = "Outliner",
                CanExecute = ctx => (ctx.Source as SceneOutlinerViewModel)?.CanCreateFolder ?? false,
                Execute = ctx => (ctx.Source as SceneOutlinerViewModel)?.CreateFolder(),
            });
            _commands.Register(new CommandDescriptor
            {
                Id = "Outliner.NewFolderInside",
                Title = "New Folder Inside",
                Category = "Outliner",
                CanExecute = ctx => (ctx.Source as SceneOutlinerViewModel)?.CanCreateFolderInside ?? false,
                Execute = ctx => (ctx.Source as SceneOutlinerViewModel)?.CreateFolderInside(),
            });
            _commands.Register(new CommandDescriptor
            {
                Id = "Outliner.DissolveFolder",
                Title = "Dissolve Folder",
                Category = "Outliner",
                CanExecute = ctx => (ctx.Source as SceneOutlinerViewModel)?.CanDissolveSelectedFolders ?? false,
                Execute = ctx => (ctx.Source as SceneOutlinerViewModel)?.DissolveSelectedFolders(),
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

            // 可視性(一時非表示=目アイコンと同じ状態。Docs/Design/EntityVisibility.md §5-2)。
            _commands.Register(new CommandDescriptor
            {
                Id = "Outliner.HideSelected",
                Title = "Hide Selected",
                Category = "Outliner",
                CanExecute = ctx => (ctx.Source as SceneOutlinerViewModel) is { CanChangeVisibility: true, SelectedItems.Count: > 0 },
                Execute = ctx => (ctx.Source as SceneOutlinerViewModel)?.HideSelected(),
            });
            _commands.Register(new CommandDescriptor
            {
                Id = "Outliner.ShowAll",
                Title = "Show All",
                Category = "Outliner",
                CanExecute = ctx => (ctx.Source as SceneOutlinerViewModel)?.CanChangeVisibility ?? false,
                Execute = ctx => (ctx.Source as SceneOutlinerViewModel)?.ShowAll(),
            });
            _commands.Register(new CommandDescriptor
            {
                Id = "Outliner.IsolateSelected",
                Title = "Isolate Selected",
                Category = "Outliner",
                CanExecute = ctx => (ctx.Source as SceneOutlinerViewModel) is { CanChangeVisibility: true, SelectedItems.Count: > 0 },
                Execute = ctx => (ctx.Source as SceneOutlinerViewModel)?.IsolateSelected(),
            });
            _keymap.Add(new KeyBinding
            {
                Chord = new KeyChord(ModKeys.None, "H"),
                CommandId = "Outliner.HideSelected",
                When = ctx => ctx.Keys.GetString("focusedPanel") == "Outliner",
            });
            _keymap.Add(new KeyBinding
            {
                Chord = new KeyChord(ModKeys.Ctrl, "H"),
                CommandId = "Outliner.ShowAll",
                When = ctx => ctx.Keys.GetString("focusedPanel") == "Outliner",
            });

            _menus.Menu(MenuIds.OutlinerContextMenu).Section("Edit").Title("Edit")
                .Add("Outliner.Rename")
                .Add("Outliner.Delete");
            _menus.Menu(MenuIds.OutlinerContextMenu).Section("Folder").Title("Folder")
                .Add("Outliner.NewFolder")
                .Add("Outliner.NewFolderInside")
                .Add("Outliner.DissolveFolder");
            _menus.Menu(MenuIds.OutlinerContextMenu).Section("Visibility").Title("Visibility")
                .Add("Outliner.HideSelected")
                .Add("Outliner.IsolateSelected")
                .Add("Outliner.ShowAll");
        }
    }
}
