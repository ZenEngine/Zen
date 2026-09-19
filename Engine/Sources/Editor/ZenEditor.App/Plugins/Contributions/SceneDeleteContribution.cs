using System.Collections.Generic;
using System.Linq;
using ZenEditor.Core.Assets;
using ZenEditor.Core.Modules;
using ZenEditor.Core.Services;
using ZenEditor.UI;

namespace ZenEditor.App.Plugins.Contributions
{
    /// <summary>
    /// シーン選択(<see cref="ISelectionService"/> = 単一の真実)に対するグローバルな Delete。
    ///
    /// Outliner の Delete は「Outliner にフォーカスがある時 + Outliner 自身の行選択」に閉じているため、
    /// ビューポートへの D&amp;D 直後やピッキング選択直後(フォーカスが Outliner に無い)に Delete キーが
    /// 効かない。ここでは**フォーカスがどのパネルにも属さない時**に、モデル選択のエンティティを削除する。
    /// パネル固有の Delete(Outliner/ContentBrowser)はそれぞれの focusedPanel 条件が先に成立するので
    /// 衝突しない。
    /// </summary>
    internal sealed class SceneDeleteContribution : IModuleContribution
    {
        private readonly ICommandRegistry _commands;
        private readonly IKeymap _keymap;
        private readonly ISelectionService _selection;
        private readonly IOutlinerDataSource _entities;

        public SceneDeleteContribution(
            ICommandRegistry commands, IKeymap keymap, ISelectionService selection, IOutlinerDataSource entities)
        {
            _commands = commands;
            _keymap = keymap;
            _selection = selection;
            _entities = entities;
        }

        public void Contribute()
        {
            _commands.Register(new CommandDescriptor
            {
                Id = "Scene.DeleteSelection",
                Title = "Delete Selection",
                Category = "Scene",
                CanExecute = _ => SelectedEntities().Count > 0,
                Execute = _ => Delete(),
            });
            _keymap.Add(new KeyBinding
            {
                Chord = new KeyChord(ModKeys.None, "Delete"),
                CommandId = "Scene.DeleteSelection",
                // ビューポートに居るとき、またはどのパネルにも属さないとき。
                // 「不在」だけを条件にしていると、フォーカスが直前のパネルに残ったまま
                // ビューポートをクリックした場合(埋め込みネイティブ窓は Avalonia の
                // フォーカスを動かさない)に、そのパネル向けの Delete が勝って握りつぶされる。
                // ビューポートは自分のスコープ名を名乗るので、ここで明示的に受ける。
                // テキスト入力中は InputManager が handled 済みキーを拾わないのでここまで届かない。
                When = ctx => ctx.Keys.GetString("focusedPanel") is not { Length: > 0 } panel
                    || panel == ZenEditor.App.Views.ViewportView.ViewportScopeName,
            });
        }

        private List<Entity> SelectedEntities() => _selection.Selection.OfType<Entity>().ToList();

        private void Delete()
        {
            List<Entity> entities = SelectedEntities();
            if (entities.Count > 0)
            {
                _entities.DeleteEntities(entities); // Outliner の DeleteSelected と同じモデル経路(Undo 可)
            }
        }
    }
}
