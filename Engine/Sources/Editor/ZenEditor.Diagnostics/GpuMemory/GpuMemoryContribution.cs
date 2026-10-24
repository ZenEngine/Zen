using ZenEditor.Core.Modules;
using ZenEditor.Core.Services;
using ZenEditor.Diagnostics.GpuMemory.Views;
using ZenEditor.Mvvm;
using ZenEditor.UI;

namespace ZenEditor.Diagnostics.GpuMemory
{
    /// <summary>Tools &gt; GPU Memory。VRAM ビューのタブを開く(既に開いていれば前面化)。Docs/Design/GpuMemoryView.md §5。</summary>
    internal sealed class GpuMemoryContribution : IModuleContribution
    {
        public const string CommandId = "Tools.GpuMemory";

        /// <summary>タブの二重オープン防止キー。</summary>
        private static readonly object DedupeKey = new();

        private readonly ICommandRegistry _commands;
        private readonly IMenuService _menus;
        private readonly IGpuMemoryDumpSource _source;
        private readonly IFileDialogService? _dialogs;

        public GpuMemoryContribution(ICommandRegistry commands, IMenuService menus, IGpuMemoryDumpSource source,
            IFileDialogService? dialogs = null)
        {
            _commands = commands;
            _menus = menus;
            _source = source;
            _dialogs = dialogs;
        }

        public void Contribute()
        {
            _commands.Register(new CommandDescriptor
            {
                Id = CommandId,
                Title = "GPU Memory",
                Category = "Tools",
                ExternallyInvocable = true, // 自動化(zen command invoke)から開けるようにする
                Execute = _ => Open(),
            });
            _menus.Menu(MenuIds.MainMenu).Section("Tools")
                .AddSubMenu("Tools", "MainMenu/Tools", "Tools", order: 500);
            _menus.Menu("MainMenu/Tools").Label("Tools").Section()
                .Add(CommandId);
        }

        private void Open()
        {
            if (EditorTabWindow.TryActivateExisting(DedupeKey))
            {
                return;
            }
            var vm = new GpuMemoryViewModel(_source, _dialogs);
            var view = new GpuMemoryView { DataContext = vm };
            EditorTabWindow.Open(view, vm, DedupeKey);
        }
    }
}
