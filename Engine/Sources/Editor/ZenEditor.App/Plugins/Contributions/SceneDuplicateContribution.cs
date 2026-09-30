using System.Collections.Generic;
using System.Linq;
using ZenEditor.Core.Assets;
using ZenEditor.Core.Modules;
using ZenEditor.Core.Services;
using ZenEditor.Reflection;
using ZenEditor.UI;

namespace ZenEditor.App.Plugins.Contributions
{
    /// <summary>
    /// シーン選択(<see cref="ISelectionService"/> = 単一の真実)の複製(Ctrl+D)。条件は
    /// <see cref="SceneDeleteContribution"/> と同じ(ビューポートに居るとき、またはどのパネルにも属さないとき)に加え、
    /// Outliner にフォーカスがあるとき(Outliner の行選択はモデル選択へ同期されるので同じ経路で良い)。
    /// Outliner の右クリックメニューにも載せる。
    ///
    /// モデルの操作は <see cref="EntityDuplication"/>(新しい id・オブジェクト参照の付け替え)。Prefab の配置は
    /// 配置ごと(新しいインスタンスとして)複製される。インスタンスの中の個体は単独では複製できないので、その数をログに出す。
    /// 複製後は複製側を選択する(続けて動かせるように)。**複製と選択の変更は 1 つの Undo**(選択の変更だけが
    /// 別エントリに積まれると、Ctrl+Z 1 回で選択だけが戻って複製が残る)。
    /// </summary>
    internal sealed class SceneDuplicateContribution : IModuleContribution
    {
        private readonly ICommandRegistry _commands;
        private readonly IKeymap _keymap;
        private readonly ISelectionService _selection;
        private readonly ISceneService _scene;
        private readonly TypeRegistry _registry;
        private readonly ILogService _log;
        private readonly IMenuService _menus;

        public SceneDuplicateContribution(
            ICommandRegistry commands, IKeymap keymap, IMenuService menus, ISelectionService selection, ISceneService scene,
            TypeRegistry registry, ILogService log)
        {
            _commands = commands;
            _keymap = keymap;
            _menus = menus;
            _selection = selection;
            _scene = scene;
            _registry = registry;
            _log = log;
        }

        public void Contribute()
        {
            _commands.Register(new CommandDescriptor
            {
                Id = "Scene.Duplicate",
                Title = "Duplicate",
                Category = "Scene",
                CanExecute = _ => _scene.ActiveDocument != null && SelectedEntities().Count > 0,
                Execute = _ => Duplicate(),
            });
            _keymap.Add(new KeyBinding
            {
                Chord = new KeyChord(ModKeys.Ctrl, "D"),
                CommandId = "Scene.Duplicate",
                When = ctx => ctx.Keys.GetString("focusedPanel") is not { Length: > 0 } panel
                    || panel == ZenEditor.App.Views.ViewportView.ViewportScopeName
                    || panel == "Outliner",
            });
            _menus.Menu(MenuIds.OutlinerContextMenu).Section("Edit").Add("Scene.Duplicate");
        }

        private List<Entity> SelectedEntities() => _selection.Selection.OfType<Entity>().ToList();

        private void Duplicate()
        {
            if (_scene.ActiveDocument is not { } document)
            {
                return;
            }
            List<Entity> selected = SelectedEntities();
            EntityDuplication.Result result;
            using (document.Undo.BeginScope(selected.Count > 1 ? $"Duplicate {selected.Count} Entities" : "Duplicate Entity"))
            {
                result = EntityDuplication.Duplicate(document, selected, _registry);
                if (result.Duplicates.Count > 0)
                {
                    _selection.SetSelection(result.Duplicates, this);
                }
            }
            if (result.SkippedDerived > 0)
            {
                _log.Log(LogLevel.Warning,
                    $"Prefab インスタンスの中のエンティティ {result.SkippedDerived} 個は複製しませんでした" +
                    "(インスタンスの一部だけは複製できません。配置のルートを選ぶと配置ごと複製します)。",
                    category: "Scene");
            }
        }
    }
}
