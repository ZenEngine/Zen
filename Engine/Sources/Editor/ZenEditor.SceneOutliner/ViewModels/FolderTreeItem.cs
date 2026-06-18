namespace ZenEditor.SceneOutliner.ViewModels
{
    public class FolderTreeItem : AbstractSceneOutlinerTreeItem
    {
        private string _displayName;

        public FolderTreeItem(string displayName)
        {
            _displayName = displayName;
        }

        public override string DisplayName
        {
            get => _displayName;
            set => SetProperty(ref _displayName, value);
        }
    }
}
