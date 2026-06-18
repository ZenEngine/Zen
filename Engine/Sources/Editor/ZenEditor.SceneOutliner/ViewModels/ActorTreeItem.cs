using ZenEditor.Core.Services;

namespace ZenEditor.SceneOutliner.ViewModels
{
    public class ActorTreeItem : AbstractSceneOutlinerTreeItem
    {
        public readonly OutlinerItem Item;

        public ActorTreeItem(OutlinerItem item)
        {
            Item = item;
        }

        public override string DisplayName
        {
            get => Item.Name;
            set
            {
                if (Item.Name != value)
                {
                    Item.Name = value;
                    OnPropertyChanged();
                }
            }
        }
    }
}
