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
    /// モデルの操作は <see cref="EntityDuplication"/>(新しい id・オブジェクト参照の付け替え・1 操作 = 1 Undo)。
    /// 複製後は複製側を選択する(続けて動かせるように)。Prefab の中身(派生個体)は複製されないので、その数をログに出す。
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
                Id = "Scene.DuplicateSelection",
                Title = "Duplicate Selection",
                Category = "Scene",
                CanExecute = _ => _scene.ActiveDocument != null && SelectedEntities().Count > 0,
                Execute = _ => Duplicate(),
            });
            _keymap.Add(new KeyBinding
            {
                Chord = new KeyChord(ModKeys.Ctrl, "D"),
                CommandId = "Scene.DuplicateSelection",
                When = ctx => ctx.Keys.GetString("focusedPanel") is not { Length: > 0 } panel
                    || panel == ZenEditor.App.Views.ViewportView.ViewportScopeName
                    || panel == "Outliner",
            });
            _menus.Menu(MenuIds.OutlinerContextMenu).Section("Edit").Add("Scene.DuplicateSelection");
        }

        private List<Entity> SelectedEntities() => _selection.Selection.OfType<Entity>().ToList();

        private void Duplicate()
        {
            if (_scene.ActiveDocument is not { } document)
            {
                return;
            }
            EntityDuplication.Result result = EntityDuplication.Duplicate(document, SelectedEntities(), _registry);
            if (result.SkippedDerived > 0)
            {
                _log.Log(LogLevel.Warning,
                    $"Prefab の中身(派生エンティティ){result.SkippedDerived} 個は複製しませんでした(インスタンスの複製は未対応)。",
                    category: "Scene");
            }
            if (result.Duplicates.Count > 0)
            {
                _selection.SetSelection(result.Duplicates, this);
            }
        }
    }
}
