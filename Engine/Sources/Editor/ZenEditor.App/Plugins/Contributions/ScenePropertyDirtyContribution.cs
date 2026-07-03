using ZenEditor.Core.Assets;
using ZenEditor.Core.Modules;
using ZenEditor.Core.Services;
using ZenEditor.DetailPanel.ViewModels;
using ZenEditor.Extensibility;

namespace ZenEditor.App.Plugins.Contributions
{
    /// <summary>
    /// detail panel でのプロパティ編集をシーンの未保存(dirty)へ橋渡しする。
    /// プロパティ編集は <see cref="ZenEditor.DetailPanel.PropertyHandle"/> が slot へ書き + memento undo を持ち、
    /// LevelDocument の変更コマンドを経由しない。そのため編集通知(<see cref="DetailPanelViewModel.ValueChanged"/>)を
    /// 拾い、選択中エンティティがアクティブシーンに属していれば document を dirty にする。
    /// アセットエディタ窓は別の DetailPanelViewModel/SelectionService なので、ここ(主 detail panel + 全体選択)には影響しない。
    /// </summary>
    internal sealed class ScenePropertyDirtyContribution : IModuleContribution
    {
        private readonly DetailPanelViewModel _detail;
        private readonly ISceneService _scene;
        private readonly ISelectionService _selection;

        public ScenePropertyDirtyContribution(
            DetailPanelViewModel detail, ISceneService scene, ISelectionService selection)
        {
            _detail = detail;
            _scene = scene;
            _selection = selection;
        }

        public void Contribute()
        {
            _detail.ValueChanged += OnPropertyEdited;
        }

        private void OnPropertyEdited()
        {
            if (_scene.ActiveDocument is not { } doc)
            {
                return;
            }
            foreach (object payload in _selection.Selection)
            {
                if (payload is Entity entity && doc.Index.TryGetEntity(entity.Id, out _))
                {
                    doc.MarkDirty(); // 選択中エンティティがこのシーンに属する=シーンのプロパティ編集
                    return;
                }
            }
        }
    }
}
