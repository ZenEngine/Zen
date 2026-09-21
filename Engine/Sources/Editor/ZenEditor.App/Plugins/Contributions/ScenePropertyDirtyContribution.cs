using System;
using System.Collections.Generic;
using ZenEditor.Core.Assets;
using ZenEditor.Core.Modules;
using ZenEditor.Core.Services;
using ZenEditor.Core.Sync;
using ZenEditor.DetailPanel.ViewModels;

namespace ZenEditor.App.Plugins.Contributions
{
    /// <summary>
    /// detail panel でのプロパティ編集を (1) シーンの未保存(dirty) と (2) ランタイムへの即時反映 に橋渡しする。
    /// プロパティ編集は <see cref="ZenEditor.DetailPanel.PropertyHandle"/> が slot へ書き + memento undo を持ち、
    /// EntityDocument の変更コマンド(ApplyLocalChange)を経由しない。そのため差分同期(SceneSyncService.OnLocalChanged)にも
    /// 乗らず、そのままではライト色などの編集がランタイムに送られない。編集通知(<see cref="DetailPanelViewModel.EntityValuesChanged"/>)を
    /// 拾い、編集時に捕捉した document とエンティティを dirty 更新・コンポーネント再送に使う。
    /// Undo/Redo 時の選択を参照しないので、別の対象を選択した後も元の対象が復元される。
    /// アセットエディタ窓は別の DetailPanelViewModel/SelectionService なので、ここ(主 detail panel + 全体選択)には影響しない。
    /// </summary>
    internal sealed class ScenePropertyDirtyContribution : IModuleContribution
    {
        private readonly DetailPanelViewModel _detail;
        private readonly ISceneService _scene;
        private readonly SceneSyncService _sync;

        public ScenePropertyDirtyContribution(
            DetailPanelViewModel detail, ISceneService scene, SceneSyncService sync)
        {
            _detail = detail;
            _scene = scene;
            _sync = sync;
        }

        public void Contribute()
        {
            _detail.EntityValuesChanged += OnPropertyEdited;
        }

        private void OnPropertyEdited(EntityDocument document, IReadOnlyList<EntityId> entities)
        {
            List<Exception>? failures = null;
            try { document.MarkDirty(); }
            catch (Exception error) { (failures ??= new()).Add(error); }
            try { document.NotifyValuesEdited(entities); } // 値編集を個体単位で追う拡張(Prefab の上書きの記録)へ
            catch (Exception error) { (failures ??= new()).Add(error); }
            if (ReferenceEquals(_scene.ActiveDocument, document))
            {
                foreach (EntityId entity in entities)
                {
                    if (document.Index.TryGetEntity(entity, out _))
                    {
                        try { _sync.ResyncEntityComponents(entity); }
                        catch (Exception error) { (failures ??= new()).Add(error); }
                    }
                }
            }
            if (failures != null)
            {
                throw new AggregateException("Scene property observers failed.", failures);
            }
        }
    }
}
