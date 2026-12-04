using CommunityToolkit.Mvvm.ComponentModel;
using CommunityToolkit.Mvvm.Input;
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

        /// <summary>
        /// 現在の表示名をバッファに入れて編集状態に入る。既に編集中なら入力中の文字は捨てず、編集欄を出し直す
        /// (false → true = 編集欄がフォーカスを取り直す。編集欄が行の再利用などでフォーカスを失っていても F2 で戻れる)。
        /// </summary>
        public void BeginRename()
        {
            if (IsEditing)
            {
                IsEditing = false;
                IsEditing = true;
                return;
            }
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
        public virtual string TypeLabel => "Entity";

        /// <summary>
        /// テンプレート由来の派生行か(Prefab インスタンスの中身等)。名前セルの色分けに使う
        /// 既定 false(レベル行/フォルダ行)。
        /// </summary>
        public virtual bool IsDerived => false;

        /// <summary>フォルダ行か(名前セルにフォルダアイコンを出す)。</summary>
        public virtual bool IsFolder => false;

        public virtual Avalonia.Media.IImage? Icon => null;

        // ----- 可視性(目アイコン列。Docs/Design/EntityVisibility.md)。レベル行は対象外(既定値) -----

        /// <summary>目アイコンを出す行か(エンティティ行のみ)。</summary>
        public virtual bool CanToggleVisibility => false;

        /// <summary>階層合成で隠れているか(自分の一時非表示 / 永続非表示 / 祖先の非表示のいずれか)。閉じた目で表示。</summary>
        public virtual bool IsHiddenInHierarchy => false;

        /// <summary>自分は隠していないが祖先が隠れている(薄色表示。クリックは自分の一時非表示を反転する)。</summary>
        public virtual bool IsHiddenByAncestor => false;

        /// <summary>永続フラグ(Entity.Visible=false)で隠れている(一時非表示と区別する表現=名前を斜体)。</summary>
        public virtual bool IsPersistentlyHidden => false;

        /// <summary>目アイコンのクリック(自分の一時非表示を反転)。レベル行は no-op。</summary>
        protected virtual void OnToggleVisibility() { }

        [RelayCommand]
        private void ToggleVisibility() => OnToggleVisibility();

        /// <summary>可視性の表示プロパティを再通知する(サービス側の状態変化/Undo で呼ばれる)。</summary>
        public void RefreshVisibility()
        {
            OnPropertyChanged(nameof(IsHiddenInHierarchy));
            OnPropertyChanged(nameof(IsHiddenByAncestor));
            OnPropertyChanged(nameof(IsPersistentlyHidden));
        }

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
