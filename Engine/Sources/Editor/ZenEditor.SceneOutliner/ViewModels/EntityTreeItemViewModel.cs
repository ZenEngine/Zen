using ZenEditor.Core.Assets;

namespace ZenEditor.SceneOutliner.ViewModels
{
    /// <summary>
    /// シーン内の 1 エンティティ(オブジェクト)を表す ViewModel。Model 層の
    /// <see cref="Core.Assets.Entity"/> をラップし、表示名のリネームを Model へ書き戻す。
    /// </summary>
    public sealed class EntityTreeItemViewModel : AbstractSceneOutlinerTreeItem
    {
        private readonly Entity _entity;

        public EntityTreeItemViewModel(Entity entity)
        {
            _entity = entity;
        }

        /// <summary>ラップしている Model 層のエンティティ(この型固有。基底/契約には出さない)。</summary>
        public Entity Entity => _entity;

        public override string DisplayName
        {
            get => _entity.Name;
            set
            {
                if (_entity.Name != value)
                {
                    _entity.Name = value;
                    OnPropertyChanged();
                }
            }
        }

        /// <summary>データ源が種別ラベル(クラス名等)を持っていればそれを、無ければ "Entity"。</summary>
        public override string TypeLabel =>
            string.IsNullOrEmpty(_entity.TypeLabel) ? "Entity" : _entity.TypeLabel;
    }
}
