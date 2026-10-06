using System.Linq;
using ZenEditor.Core.Assets;
using ZenEditor.Core.Modules;
using ZenEditor.Core.Services;
using ZenEditor.DetailPanel.ViewModels;
using ZenEditor.Reflection.Entities;

namespace ZenEditor.DetailPanel.Integration
{
    /// <summary>
    /// document の編集を詳細パネルへ反映する(document → detail panel)。詳細パネル自身の値編集も document の編集入口で
    /// 確定するので、その Undo / Redo もここを通って表示へ戻る(Docs/Design/SceneEditModel.md §3.4)。
    ///
    /// 詳細パネルは選択時に値スロットを直接表示するだけで <see cref="EntityDocument.Changed"/> を購読しない。
    /// 「変更した側が Refresh を呼ぶ」規約は抜け漏れが構造的に起きる(ギズモ Undo で 3D は戻るのに
    /// パネルが古いまま、が実例)ため、編集の単一の真実(<see cref="ISceneService.Edited"/> =
    /// ApplyLocal/Remote/Derived と Undo/Redo の全経路が通る)をここが一元 watch する。
    /// 選択中エンティティに触れたバッチだけ作り直す(無関係な編集で入力フォーカスを壊さない)。
    /// </summary>
    internal sealed class DetailPanelRefreshContribution : IModuleContribution
    {
        private readonly ISceneService _scene;
        private readonly ISelectionService _selection;
        private readonly DetailPanelViewModel _detail;

        public DetailPanelRefreshContribution(
            ISceneService scene, ISelectionService selection, DetailPanelViewModel detail)
        {
            _scene = scene;
            _selection = selection;
            _detail = detail;
        }

        public void Contribute() => _scene.Edited += OnEdited;

        private void OnEdited(SceneChangeBatch batch)
        {
            // 値だけの変更(SetComponentValuesChange = ギズモドラッグの Live/Commit 等)は既存行の
            // 再読込で済ませる(全再構築はフォーカス/サムネイル/フライアウトを壊す)。構造が変わる
            // 変更(コンポーネント増減・削除・改名等)が1つでも混じっていれば従来どおり作り直す。
            bool touchesSelection = false;
            bool structural = false;
            foreach (ISceneChange change in batch.Changes)
            {
                if (_selection.Selection.OfType<Entity>().Any(e => e.Id == change.Entity))
                {
                    touchesSelection = true;
                    structural |= change is not SetComponentValuesChange;
                }
            }
            if (!touchesSelection)
            {
                return;
            }
            if (structural)
            {
                _detail.Refresh();
            }
            else
            {
                _detail.RefreshValues();
            }
        }
    }
}
