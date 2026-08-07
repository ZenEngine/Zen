using CommunityToolkit.Mvvm.ComponentModel;
using System;
using System.Collections.ObjectModel;

namespace ZenEditor.SceneOutliner.ViewModels
{
    /// <summary>
    /// アウトライナー行 ViewModel の共通実装(展開・インラインリネーム・子/親)。
    /// 具象は Model 層をラップする <see cref="LevelTreeItemViewModel"/> /
    /// <see cref="EntityTreeItemViewModel"/>。
    /// </summary>
    public abstract partial class AbstractSceneOutlinerTreeItem : ObservableObject, ISceneOutlinerTreeItemViewModel
    {
        [ObservableProperty]
        public partial bool IsExpanded { get; set; } = false;

        /// <summary>インライン リネーム中かどうか(F2 / 右クリック「Rename」で開始)。</summary>
        [ObservableProperty]
        public partial bool IsEditing { get; set; }

        /// <summary>編集用バッファ。確定するまで DisplayName には反映しない。</summary>
        [ObservableProperty]
        public partial string EditingName { get; set; } = string.Empty;

        public abstract string DisplayName { get; set; }

        /// <summary>現在の表示名をバッファに入れて編集状態に入る。</summary>
        public void BeginRename()
        {
            EditingName = DisplayName;
            IsEditing = true;
        }

        /// <summary>編集中テキストを確定する(空なら変更しない)。</summary>
        public void CommitRename()
        {
            if (!IsEditing)
            {
                return; // 二重発火(Enter とフォーカスアウト等)を無視する。
            }
            IsEditing = false;
            string name = (EditingName ?? string.Empty).Trim();
            if (name.Length > 0)
            {
                DisplayName = name;
            }
        }

        /// <summary>編集を取り消す(表示名は変えない)。</summary>
        public void CancelRename() => IsEditing = false;

        /// <summary>TreeListView の「Type」列に出す種別ラベル。</summary>
        public virtual string TypeLabel => Children.Count > 0 ? "Folder" : "Entity";

        /// <summary>
        /// テンプレート由来の派生行か(Prefab インスタンスの中身等)。名前セルの色分けに使う
        /// (Unity の Prefab 水色相当)。既定 false(レベル行/フォルダ行)。
        /// </summary>
        public virtual bool IsDerived => false;

        protected AbstractSceneOutlinerTreeItem? _parent = null;

        /// <summary>
        /// 子要素。TreeDataGrid の AutoDragDropRows が直接ミューテートするため可変コレクションにしている。
        /// </summary>
        public ObservableCollection<AbstractSceneOutlinerTreeItem> Children { get; } = new();

        public AbstractSceneOutlinerTreeItem? Parent => _parent;

        public void AddChild(AbstractSceneOutlinerTreeItem child)
        {
            if (Children.Contains(child))
            {
                throw new InvalidOperationException();
            }
            child._parent = this;
            Children.Add(child);
        }

        public void RemoveChild(AbstractSceneOutlinerTreeItem child)
        {
            if (Children.Remove(child))
            {
                child._parent = null;
            }
        }

        /// <summary>据え置きツリーの増分同期(可視フィルタ)用に親リンクだけ更新する。コレクション操作は呼び出し側が行う。</summary>
        internal void SetParent(AbstractSceneOutlinerTreeItem? parent) => _parent = parent;
    }
}
