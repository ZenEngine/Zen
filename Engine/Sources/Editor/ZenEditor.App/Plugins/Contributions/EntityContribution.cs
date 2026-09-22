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

            ComponentInstance? component = typeName is null
                ? _factory.CreateDefaultComponent()
                : _factory.CreateComponent(typeName);

            var entity = new Entity
            {
                Id = doc.AllocateEntityId(),
                Name = $"Entity {++_counter}",
                TypeLabel = component?.Type.Name ?? string.Empty,
            };
            if (component != null)
            {
                // schema の requires(C++ ZNCLASS(RequireComponent))を文書側でも解決する
                // (エディタの真実は EntityDocument——ランタイム World の自動追加だけでは文書に残らない)。
                // 依存を先に追加=文書の並びも 要求 → 依存 になる。
                foreach (ZnClass required in _factory.RequiredComponentClasses(component.Type))
                {
                    if (_factory.DerivesFrom(component.Type, required.Name)
                        || _factory.CreateComponent(required.Name) is not { } dependency)
                    {
                        continue; // 主コンポーネント自身が満たす(多相一致)/未知型
                    }
                    dependency.Id = doc.AllocateComponentId();
                    entity.AddComponent(dependency);
                }
                component.Id = doc.AllocateComponentId();
                entity.AddComponent(component);
                entity.ActiveComponent = component;
            }

            // 編集入口は EntityDocument 一本(索引維持・Undo・Changed 通知が一括)。
            doc.ApplyLocalChange(new CreateEntity(entity, EntityId.None, doc.Asset.Entities.Count));
            _selection.SetSelection(new object[] { entity }, source: this);
        }
    }
}
