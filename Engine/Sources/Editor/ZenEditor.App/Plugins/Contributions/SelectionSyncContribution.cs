using System.Collections.Generic;
using System.Linq;
using Avalonia.Threading;
using ZenEditor.Core.Assets;
using ZenEditor.Core.Modules;
using ZenEditor.Core.Services;
using ZenEditor.Extensibility;
using ZenEditor.Ipc;

namespace ZenEditor.App.Plugins.Contributions
{
    /// <summary>
    /// エディタ⇔ランタイムの選択同期。
    ///  - 受信: ランタイムのビューポートクリック(PickResult)→ EntityId をアクティブレベルの Entity へ解決し、
    ///    <see cref="ISelectionService"/> を更新する(source=this。Ctrl はトグル選択)。
    ///  - 送信: エディタの選択変更(全ソース。ピック由来も含む)→ 選択中エンティティの Id 群を SetSelection で
    ///    ランタイムへ送る(選択アウトラインの表示対象)。ランタイムは SetSelection に応答を返さないのでループしない。
    /// </summary>
    internal sealed class SelectionSyncContribution : IModuleContribution
    {
        private readonly ISelectionService _selection;
        private readonly ISceneService _scene;
        private readonly RuntimeChannel _runtime;

        public SelectionSyncContribution(ISelectionService selection, ISceneService scene, RuntimeChannel runtime)
        {
            _selection = selection;
            _scene = scene;
            _runtime = runtime;
        }

        public void Contribute()
        {
            _runtime.On<ZenEditor.Generated.Cpp.PickResultMsgReader>(OnPickResult);
            _selection.Changed += OnSelectionChanged;
            // 再接続時に現在の選択を送り直す(ランタイム再起動でアウトラインが消えたままにならないように)。
            _runtime.RuntimeConnected += OnRuntimeConnected;
        }

        // ソケット読みスレッドから届くため UI スレッドへマーシャリングしてから選択/レベルを触る。
        private void OnPickResult(ZenEditor.Generated.Cpp.PickResultMsgReader pick) => Dispatcher.UIThread.Post(() =>
        {
            bool toggle = (pick.Modifiers & 0x1) != 0; // bit0 = Ctrl(トグル選択)

            if (pick.EntityId == 0)
            {
                if (!toggle)
                {
                    _selection.Clear(source: this); // 何もない場所のクリック = 選択解除(Ctrl 中は維持)
                }
                return;
            }

            if (_scene.ActiveDocument is not { } doc
                || !doc.Index.TryGetEntity(new EntityId(pick.EntityId), out Entity entity))
            {
                return; // レベル未オープン / 未知 ID(ランタイム生成等)は無視
            }

            if (toggle)
            {
                // Ctrl+クリック: 既存選択に対してトグル(入っていれば外す、いなければ足す)。
                var next = _selection.Selection.ToList();
                if (!next.Remove(entity))
                {
                    next.Add(entity);
                }
                _selection.SetSelection(next, source: this);
            }
            else
            {
                _selection.SetSelection(new object[] { entity }, source: this);
            }
        });

        // 全ソースの選択変更を送る(ピック由来 source=this も含む。アウトラインは常に選択の真実へ追従)。
        private void OnSelectionChanged(object? source)
        {
            SendSelection();
        }

        private void OnRuntimeConnected()
        {
            Dispatcher.UIThread.Post(SendSelection);
        }

        private void SendSelection()
        {
            // 選択ペイロードのうちシーンエンティティだけを対象にする(アセット等の非エンティティ選択は無視)。
            List<ulong> ids = _selection.Selection.OfType<Entity>().Select(e => e.Id.Value).ToList();
            _ = _runtime.SendSetSelectionAsync(ids);
        }
    }
}
