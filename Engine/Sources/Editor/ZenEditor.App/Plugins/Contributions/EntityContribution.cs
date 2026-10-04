using System.Linq;
using ZenEditor.Core.Assets;
using ZenEditor.Core.Modules;
using ZenEditor.Core.Services;
using ZenEditor.DetailPanel.ViewModels;
using ZenEditor.UI;
using ZenEditor.Reflection;
using ZenEditor.Reflection.Entities;

namespace ZenEditor.App.Plugins.Contributions
{
    /// <summary>
    /// MainMenu に "Entity" を追加し、エンティティ作成コマンドを登録する。
    /// 「空(TransformComponent)」に加え、reflection スキーマ(SchemaDump 由来)に居る各コンポーネント型からも作成できる。
    /// 生成したエンティティをアクティブシーン(無ければ新規作成)へ追加し、選択 → コンポーネント階層 + Details に反映する。
    /// </summary>
    internal sealed class EntityContribution : IModuleContribution
    {
        private readonly ICommandRegistry _commands;
        private readonly IMenuService _menus;
        private readonly ISelectionService _selection;
        private readonly ISceneService _scene;
        private readonly EntityFactory _factory;
        private int _counter;

        public EntityContribution(
            ICommandRegistry commands,
            IMenuService menus,
            ISelectionService selection,
            ISceneService scene,
            EntityFactory factory)
        {
            _commands = commands;
            _menus = menus;
            _selection = selection;
            _scene = scene;
            _factory = factory;
        }

        public void Contribute()
        {
            _commands.Register(new CommandDescriptor
            {
                Id = "Entity.CreateEmpty",
                Title = "Create Empty Entity",
                Category = "Entity",
                Execute = _ => CreateEntity(null),
            });

            _menus.Menu(MenuIds.MainMenu).Section("Core")
                .AddSubMenu("Entity", "MainMenu/Entity", "Entity");

            _menus.Menu("MainMenu/Entity").Label("Entity")
                .Section()
                    .Add("Entity.CreateEmpty")
                .Section("Create")
                    // AddComponentMenu のパス("Rendering/Light/Point Light")をそのまま階層メニューにする。
                    // 開いた時に列挙するので、C# スクリプトの追加(schema 再出力)にも追従する。
                    .AddSubMenu("Entity.CreateWith", MenuIds.EntityCreateWithComponentMenu, "Create with Component");
            _menus.RegisterDynamicMenuTree(MenuIds.EntityCreateWithComponentMenu, _ =>
                _factory.ComponentTypeNames().Select(typeName => new MenuTreeItem
                {
                    Path = _factory.ComponentMenuPath(typeName),
                    Execute = _ => CreateEntity(typeName),
                }));

            // 詳細パネルの「+ コンポーネントを追加」も同じ階層。候補(DisallowMultiple の除外)は選択中の VM が持つ。
            _menus.RegisterDynamicMenuTree(MenuIds.DetailPanelAddComponentMenu, ctx =>
                ctx.Source is not DetailPanelViewModel vm
                    ? Enumerable.Empty<MenuTreeItem>()
                    : vm.AddComponentCandidates().Select(candidate => new MenuTreeItem
                    {
                        Path = candidate.MenuPath,
                        Execute = _ => vm.AddComponentCommand.Execute(candidate.TypeName),
                    }));
        }

        /// <summary>typeName=null なら既定(TransformComponent/先頭クラス)。指定があればその型を root コンポーネントにする。</summary>
        private void CreateEntity(string? typeName)
        {
            if (_scene.ActiveDocument is null)
            {
                _scene.NewEmptyScene("Untitled");
            }
            EntityDocument doc = _scene.ActiveDocument!;

            // 組み立て(requires 解決・id 採番)は EntityEdits、適用は EntityDocument 一本(索引維持・Undo・Changed 通知が一括)。
            // 外からの操作(level.entity.create)も同じ計画を使う。
            EntityEdits.CreatePlan plan = EntityEdits.PlanCreate(doc, _factory, $"Entity {++_counter}",
                typeName is null ? System.Array.Empty<string>() : new[] { typeName }, EntityId.None);
            if (plan.Entity is not { } entity)
            {
                return; // 型不明(メニューは schema 由来なので通常起きない)
            }
            doc.ApplyLocalChanges(plan.Changes, "Create Entity");
            _selection.SetSelection(new object[] { entity }, source: this);
        }
    }
}
