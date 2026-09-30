using ZenEditor.Core.Assets;

namespace ZenEditor.SceneOutliner.ViewModels
{
    /// <summary>
    /// アウトライナーのフォルダ行(Docs/Design/OutlinerFolders.md)。モデルは <see cref="Entity.FolderPath"/> と
    /// <see cref="EntityAsset.Folders"/> のパスで、この行はそれを表示するだけ。
    /// <para>
    /// **フォルダは状態を持たない**: 目アイコンは「中身のルートエンティティの一時非表示をまとめて切り替える」操作で、
    /// 表示は中身から集計する。隠れている理由は必ずエンティティの行に出る(フォルダ由来の見えない継承を作らない)。
    /// </para>
    /// </summary>
    public sealed class FolderTreeItem : AbstractSceneOutlinerTreeItem
    {
        private readonly SceneOutlinerViewModel _owner;
        private string _path;

        internal FolderTreeItem(SceneOutlinerViewModel owner, EntityId folderOwner, string path)
        {
            _owner = owner;
            FolderOwner = folderOwner;
            _path = path;
        }

        /// <summary>フォルダの持ち主(None = レベルのルート / それ以外 = そのエンティティの子を整理するフォルダ)。</summary>
        public EntityId FolderOwner { get; }

        /// <summary>持ち主 + パス(モデルのフォルダの識別)。</summary>
        public FolderRef Ref => new(FolderOwner, _path);

        /// <summary>フォルダのパス(<c>/</c> 区切り)。改名/移動のとき VM が付け替える(ノードを据え置いて展開状態を保つ)。</summary>
        public string Path
        {
            get => _path;
            internal set
            {
                if (_path != value)
                {
                    _path = value;
                    OnPropertyChanged();
                    OnPropertyChanged(nameof(DisplayName));
                }
            }
        }

        public override string DisplayName
        {
            get => EntityFolderPath.Leaf(_path);
            set => _owner.RenameFolder(this, value);
        }

        public override string TypeLabel => "Folder";

        public override bool IsFolder => true;

        public override bool CanToggleVisibility => _owner.CanChangeVisibility;

        /// <summary>中身のルートエンティティが 1 つ以上あり、全部隠れている(集計。フォルダ自身の状態ではない)。</summary>
        public override bool IsHiddenInHierarchy => _owner.IsFolderHidden(this);

        protected override void OnToggleVisibility() => _owner.ToggleFolderVisibility(this);
    }
}
