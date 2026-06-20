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

        /// <summary>データ源が種別ラベル(クラス名等)を持っていればそれを、無ければ既定推定を出す。</summary>
        public override string TypeLabel =>
            string.IsNullOrEmpty(Item.TypeLabel) ? base.TypeLabel : Item.TypeLabel;
    }
}
