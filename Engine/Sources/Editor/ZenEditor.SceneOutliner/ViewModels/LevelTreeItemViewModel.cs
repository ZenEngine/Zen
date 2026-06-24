using ZenEditor.Core.Assets;

namespace ZenEditor.SceneOutliner.ViewModels
{
    /// <summary>
    /// シーン(レベル / ワールド)のルートを表す ViewModel。Model 層の <see cref="WorldAsset"/>
    /// をラップし、配下にエンティティ(<see cref="EntityTreeItemViewModel"/>)をぶら下げる。
    /// アウトライナーの最上位 1 行 = 開いているレベルに対応する。
    /// </summary>
    public sealed class LevelTreeItemViewModel : AbstractSceneOutlinerTreeItem
    {
        private readonly WorldAsset _world;

        public LevelTreeItemViewModel(WorldAsset world)
        {
            _world = world;
        }

        public override string DisplayName
        {
            get => string.IsNullOrEmpty(_world.Name) ? "Level" : _world.Name;
            set
            {
                if (_world.Name != value)
                {
                    _world.Name = value;
                    OnPropertyChanged();
                }
            }
        }

        public override string TypeLabel => "Level";
    }
}
