using ZenEditor.App.ViewModels;
using ZenEditor.App.Viewport;
using ZenEditor.Core.Modules;
using ZenEditor.Primitives;
using ZenEditor.UI;

namespace ZenEditor.App.Plugins.Contributions
{
    /// <summary>
    /// Terrain パネルのレイヤー一覧の操作(アウトライナーと同じ作法): 右クリックメニュー・F2(名前の変更)・Delete。
    /// 対象: 右クリック = その行(<c>ctx.Source</c> = 行 VM)/ キー = 編集中のレイヤー(<c>ctx.Source</c> = パネル VM)。
    /// 実際の変更(Undo 付き)は <see cref="TerrainToolState"/> の要求 → <c>TerrainEditContribution</c>。
    /// </summary>
    internal sealed class TerrainLayerCommandsContribution : IModuleContribution
    {
        /// <summary>レイヤー一覧の入力スコープ名(ui:InputScope.Name)。F2 / Delete はここにフォーカスがある間だけ効く。</summary>
        public const string InputScopeName = "TerrainLayers";
        public const string ContextMenuId = "TerrainLayer.ContextMenu";

        private readonly ICommandRegistry _commands;
        private readonly IKeymap _keymap;
        private readonly IMenuService _menus;
        private readonly TerrainToolState _state;
        private readonly ViewportService _viewport;

        public TerrainLayerCommandsContribution(ICommandRegistry commands, IKeymap keymap, IMenuService menus,
            TerrainToolState state, ViewportService viewport)
        {
            _commands = commands;
            _keymap = keymap;
            _menus = menus;
            _state = state;
            _viewport = viewport;
        }

        /// <summary>操作の対象の層: 右クリックした行 / それ以外は編集中のレイヤー。</summary>
        private AssetId LayerOf(CommandContext ctx) =>
            ctx.Source is TerrainLayerRowViewModel row ? row.Id : _viewport.TerrainBrush.LayerId;

        private bool HasLayer(CommandContext ctx) => LayerOf(ctx).IsValid;

        private void Op(CommandContext ctx, TerrainLayerOp op)
        {
            AssetId id = LayerOf(ctx);
            if (id.IsValid)
            {
                _state.RequestLayerOp(id, op);
            }
        }

        public void Contribute()
        {
            _commands.Register(new CommandDescriptor
            {
                Id = "TerrainLayer.Rename",
                Title = "Rename",
                Category = "Terrain",
                CanExecute = HasLayer,
                Execute = ctx =>
                {
                    switch (ctx.Source)
                    {
                        case TerrainLayerRowViewModel row:
                            row.BeginRename();
                            break;
                        case TerrainToolPanelViewModel panel:
                            panel.BeginRenameTarget();
                            break;
                    }
                },
            });
            _commands.Register(new CommandDescriptor
            {
                Id = "TerrainLayer.Delete",
                Title = "Delete",
                Category = "Terrain",
                CanExecute = HasLayer,
                Execute = ctx => Op(ctx, TerrainLayerOp.Delete),
            });
            _commands.Register(new CommandDescriptor
            {
                Id = "TerrainLayer.ToggleVisible",
                Title = "Show / Hide",
                Category = "Terrain",
                CanExecute = HasLayer,
                Execute = ctx => Op(ctx, TerrainLayerOp.ToggleVisible),
            });
            _commands.Register(new CommandDescriptor
            {
                Id = "TerrainLayer.ToggleLock",
                Title = "Lock / Unlock",
                Category = "Terrain",
                CanExecute = HasLayer,
                Execute = ctx => Op(ctx, TerrainLayerOp.ToggleLock),
            });
            _commands.Register(new CommandDescriptor
            {
                Id = "TerrainLayer.MoveUp",
                Title = "Move Up",
                Category = "Terrain",
                CanExecute = HasLayer,
                Execute = ctx => Op(ctx, TerrainLayerOp.MoveUp),
            });
            _commands.Register(new CommandDescriptor
            {
                Id = "TerrainLayer.MoveDown",
                Title = "Move Down",
                Category = "Terrain",
                CanExecute = HasLayer,
                Execute = ctx => Op(ctx, TerrainLayerOp.MoveDown),
            });

            _keymap.Add(new KeyBinding
            {
                Chord = new KeyChord(ModKeys.None, "F2"),
                CommandId = "TerrainLayer.Rename",
                When = ctx => ctx.Keys.GetString(InputScope.FocusedPanelKey) == InputScopeName,
            });
            _keymap.Add(new KeyBinding
            {
                Chord = new KeyChord(ModKeys.None, "Delete"),
                CommandId = "TerrainLayer.Delete",
                When = ctx => ctx.Keys.GetString(InputScope.FocusedPanelKey) == InputScopeName,
            });

            _menus.Menu(ContextMenuId).Section("Edit").Title("Edit")
                .Add("TerrainLayer.Rename")
                .Add("TerrainLayer.Delete");
            _menus.Menu(ContextMenuId).Section("Layer").Title("Layer")
                .Add("TerrainLayer.ToggleVisible")
                .Add("TerrainLayer.ToggleLock");
            _menus.Menu(ContextMenuId).Section("Order").Title("Order")
                .Add("TerrainLayer.MoveUp")
                .Add("TerrainLayer.MoveDown");
            _menus.Menu(ContextMenuId).Section("Add").Title("Add")
                .Add("Terrain.AddPaintLayer");
        }
    }
}
