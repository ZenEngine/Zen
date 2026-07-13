using ZenEditor.Core.Assets;
using ZenEditor.Core.Modules;
using ZenEditor.Core.Services;
using ZenEditor.Core.Sync;
using ZenEditor.DetailPanel.ViewModels;
using ZenEditor.Extensibility;

namespace ZenEditor.App.Plugins.Contributions
{
    /// <summary>
    /// detail panel でのプロパティ編集を (1) シーンの未保存(dirty) と (2) ランタイムへの即時反映 に橋渡しする。
    /// プロパティ編集は <see cref="ZenEditor.DetailPanel.PropertyHandle"/> が slot へ書き + memento undo を持ち、
    /// EntityDocument の変更コマンド(ApplyLocalChange)を経由しない。そのため差分同期(SceneSyncService.OnLocalChanged)にも
    /// 乗らず、そのままではライト色などの編集がランタイムに送られない。編集通知(<see cref="DetailPanelViewModel.ValueChanged"/>)を
    /// 拾い、選択中エンティティがアクティブシーンに属していれば document を dirty にし、その全コンポーネントを再送する。
    /// アセットエディタ窓は別の DetailPanelViewModel/SelectionService なので、ここ(主 detail panel + 全体選択)には影響しない。
    /// </summary>
    internal sealed class ScenePropertyDirtyContribution : IModuleContribution
    {
        private readonly DetailPanelViewModel _detail;
        private readonly ISceneService _scene;
        private readonly ISelectionService _selection;
        private readonly SceneSyncService _sync;

        public ScenePropertyDirtyContribution(
            DetailPanelViewModel detail, ISceneService scene, ISelectionService selection, SceneSyncService sync)
        {
            _detail = detail;
            _scene = scene;
            _selection = selection;
            _sync = sync;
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
                    _sync.ResyncEntityComponents(entity.Id); // 編集後の値をランタイム replica へ即時反映
                }
            }
        }
    }
}
