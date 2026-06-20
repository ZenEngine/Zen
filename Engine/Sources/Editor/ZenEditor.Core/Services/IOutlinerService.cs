using System.Collections.Generic;

namespace ZenEditor.Core.Services
{
    /// <summary>
    /// アウトライナーに表示する 1 要素を表すエディタ側の軽量モデル。
    /// 将来エンジン(C++)連携が入ったら、ここに実体への参照や ID を持たせる。
    /// </summary>
    public sealed class OutlinerItem
    {
        public string Name { get; set; } = string.Empty;
        public object? Payload { get; set; }

        /// <summary>「Type」列に出す種別ラベル(例: クラス名 / "Folder")。空なら既定推定。</summary>
        public string TypeLabel { get; set; } = string.Empty;

        /// <summary>子要素（フォルダ階層など）。</summary>
        public List<OutlinerItem> Children { get; } = new();

        public OutlinerItem() { }

        public OutlinerItem(string name, params OutlinerItem[] children)
        {
            Name = name;
            Children.AddRange(children);
        }
    }

    /// <summary>
    /// アウトライナーへ要素を供給する seam。
    /// 現状は <see cref="EmptyOutlinerDataSource"/> が既定で、空ツリーを返す。
    /// エンジン連携が入ったら本インターフェースの実装を差し替える。
    /// </summary>
    public interface IOutlinerDataSource
    {
        IEnumerable<OutlinerItem> EnumerateItems();

        void SetSelectedItems(IEnumerable<OutlinerItem> itemsToSelect);

        /// <summary>
        /// item を newParent(null=ルート) 配下へ移動してよいか、Model 層が判断する。
        /// 実エンジン連携時はここでアタッチ可否(型制約・ロック等)を検証する。
        /// </summary>
        bool CanReparent(OutlinerItem item, OutlinerItem? newParent);

        /// <summary>
        /// item を newParent(null=ルート) の index 位置へ移動し、Model/ランタイム側を更新する。
        /// 検証は呼び出し前に <see cref="CanReparent"/> で済んでいる前提。
        /// </summary>
        void Reparent(OutlinerItem item, OutlinerItem? newParent, int index);
    }

    /// <summary>データ供給元が未接続のときの既定実装。常に空・DnD 不可。</summary>
    public sealed class EmptyOutlinerDataSource : IOutlinerDataSource
    {
        public IEnumerable<OutlinerItem> EnumerateItems() => System.Array.Empty<OutlinerItem>();

        public void SetSelectedItems(IEnumerable<OutlinerItem> itemsToSelect) { }

        public bool CanReparent(OutlinerItem item, OutlinerItem? newParent) => false;

        public void Reparent(OutlinerItem item, OutlinerItem? newParent, int index) { }
    }

    /// <summary>
    /// エンジン連携が入るまでの動作確認用ダミー。固定のシーンツリーを保持し、
    /// DnD による親子変更を Model 側(OutlinerItem ツリー)で実際に反映する。
    /// </summary>
    public sealed class DummyOutlinerDataSource : IOutlinerDataSource
    {
        private readonly List<OutlinerItem> _roots = new()
        {
            new OutlinerItem("Level",
                new OutlinerItem("Lighting",
                    new OutlinerItem("Directional Light"),
                    new OutlinerItem("Sky Light"),
                    new OutlinerItem("Post Process Volume")),
                new OutlinerItem("Player Start"),
                new OutlinerItem("Floor (StaticMesh)"),
                new OutlinerItem("Characters",
                    new OutlinerItem("Hero"),
                    new OutlinerItem("Enemy_01"),
                    new OutlinerItem("Enemy_02")),
                new OutlinerItem("Cameras",
                    new OutlinerItem("Main Camera"),
                    new OutlinerItem("Cutscene Camera"))),
        };

        public IEnumerable<OutlinerItem> EnumerateItems() => _roots;

        public void SetSelectedItems(IEnumerable<OutlinerItem> itemsToSelect) { }

        // ダミーでは全て許可。実エンジン連携時にドメイン規則を実装する。
        public bool CanReparent(OutlinerItem item, OutlinerItem? newParent) => true;

        public void Reparent(OutlinerItem item, OutlinerItem? newParent, int index)
        {
            RemoveFromModel(item);
            List<OutlinerItem> list = newParent?.Children ?? _roots;
            index = System.Math.Clamp(index, 0, list.Count);
            list.Insert(index, item);
            // 実エンジン連携時: ここでランタイムへアタッチ変更を通知する。
        }

        private void RemoveFromModel(OutlinerItem item)
        {
            if (_roots.Remove(item))
            {
                return;
            }
            foreach (OutlinerItem root in _roots)
            {
                if (RemoveRecursive(root, item))
                {
                    return;
                }
            }
        }

        private static bool RemoveRecursive(OutlinerItem node, OutlinerItem item)
        {
            if (node.Children.Remove(item))
            {
                return true;
            }
            foreach (OutlinerItem child in node.Children)
            {
                if (RemoveRecursive(child, item))
                {
                    return true;
                }
            }
            return false;
        }
    }
}
