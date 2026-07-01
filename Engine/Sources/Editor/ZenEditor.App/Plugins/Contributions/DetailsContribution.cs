using ZenEditor.DetailPanel.ViewModels;
using ZenEditor.Core.Modules;
using ZenEditor.Extensibility;

namespace ZenEditor.App.Plugins.Contributions
{
    /// <summary>
    /// 詳細パネルの値コピー/ペースト。対象は「フォーカス中の Details VM」(<c>ctx.Source</c>)の選択行。
    /// テキスト編集中は TextBox が Ctrl+C/V を先に処理する(Handled)ため、行選択時のみ発火する。
    /// </summary>
    internal sealed class DetailsContribution : IModuleContribution
    {
        private readonly ICommandRegistry _commands;
        private readonly IKeymap _keymap;

        public DetailsContribution(ICommandRegistry commands, IKeymap keymap)
        {
            _commands = commands;
            _keymap = keymap;
        }

        public void Contribute()
        {
            _commands.Register(new CommandDescriptor
            {
                Id = "Details.CopyValue",
                Title = "Copy",
                Category = "Details",
                CanExecute = ctx => (ctx.Source as DetailPanelViewModel)?.CanCopySelected ?? false,
                Execute = ctx => { if (ctx.Source is DetailPanelViewModel vm) vm.CopyValueCommand.Execute(vm.SelectedRow); },
            });
            _commands.Register(new CommandDescriptor
            {
                Id = "Details.PasteValue",
                Title = "Paste",
                Category = "Details",
                CanExecute = ctx => (ctx.Source as DetailPanelViewModel)?.SelectedRow?.Handle is { ReadOnly: false },
                Execute = ctx => { if (ctx.Source is DetailPanelViewModel vm) vm.PasteValueCommand.Execute(vm.SelectedRow); },
            });

            _keymap.Add(new KeyBinding
            {
                Chord = new KeyChord(ModKeys.Ctrl, "C"),
                CommandId = "Details.CopyValue",
                When = ctx => ctx.Keys.GetString("focusedPanel") == "Details",
            });
            _keymap.Add(new KeyBinding
            {
                Chord = new KeyChord(ModKeys.Ctrl, "V"),
                CommandId = "Details.PasteValue",
                When = ctx => ctx.Keys.GetString("focusedPanel") == "Details",
            });
        }
    }
}
