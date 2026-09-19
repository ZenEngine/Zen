using ZenEditor.Core.Assets;
using ZenEditor.Core.Modules;
using ZenEditor.Core.Services;
using ZenEditor.UI;
using ZenEditor.WorldPartition.Model;
using ZenEditor.WorldPartition.Scene;
using ZenEditor.WorldPartition.Views;

namespace ZenEditor.WorldPartition
{
    /// <summary>
    /// Window > World Partition。現在のレベルの地図タブを開く(既に開いていれば前面化)。
    /// </summary>
    internal sealed class WorldPartitionContribution : IModuleContribution
    {
        public const string CommandId = "Window.WorldPartition";

        /// <summary>タブの二重オープン防止キー(レベルに依らず 1 つ。レベル切替はタブが追従する)。</summary>
        public static readonly object DedupeKey = new();

        private readonly ICommandRegistry _commands;
        private readonly IMenuService _menus;
        private readonly ISceneService _scene;
        private readonly ISelectionService _selection;
        private readonly WorldPartitionLevelExtension _settings;
        private readonly LoadedRegionStore _regions;
        private readonly IEntityFootprintProvider _footprints;
        private readonly IAssetRegistry? _registry;
        private readonly IPlacementMapSource? _placement;

        public WorldPartitionContribution(
            ICommandRegistry commands,
            IMenuService menus,
            ISceneService scene,
            ISelectionService selection,
            WorldPartitionLevelExtension settings,
            LoadedRegionStore regions,
            IEntityFootprintProvider footprints,
            IAssetRegistry? registry = null,
            IPlacementMapSource? placement = null)
        {
            _commands = commands;
            _menus = menus;
            _scene = scene;
            _selection = selection;
            _settings = settings;
            _regions = regions;
            _footprints = footprints;
            _registry = registry;
            _placement = placement;
        }

        public void Contribute()
        {
            _commands.Register(new CommandDescriptor
            {
                Id = CommandId,
                Title = "World Partition",
                Category = "Window",
                ExternallyInvocable = true, // 自動化(zen command invoke)から開けるようにする
                Execute = _ => Open(),
            });
            // Window メニューの本体(サブメニュー宣言)は CoreShellContribution。ここは項目を足すだけ。
            _menus.Menu("MainMenu/Window").Section("Tools").Add(CommandId);
        }

        private void Open()
        {
            if (EditorTabWindow.TryActivateExisting(DedupeKey))
            {
                return;
            }
            var vm = new WorldPartitionViewModel(_scene, _selection, _settings, _regions, _footprints, _registry, _placement);
            var view = new WorldPartitionView { DataContext = vm };
            EditorTabWindow.Open(view, vm, DedupeKey);
        }
    }
}
