using ZenEditor.Core.Assets;
using ZenEditor.Core.Services;

namespace ZenEditor.SceneOutliner.ViewModels
{
    /// <summary>
    /// シーン内の 1 エンティティ(オブジェクト)を表す ViewModel。Model 層の
    /// <see cref="Core.Assets.Entity"/> をラップし、表示名のリネームを EntityDocument(編集入口)へ流す。
    /// </summary>
    public sealed class EntityTreeItemViewModel : AbstractSceneOutlinerTreeItem
    {
        private readonly Entity _entity;
        private readonly IOutlinerDataSource? _dataSource;

        public EntityTreeItemViewModel(Entity entity, IOutlinerDataSource? dataSource = null)
        {
            _entity = entity;
            _dataSource = dataSource;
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
                    // 編集入口は EntityDocument 経由(Undo 可能)。データ源未接続(モック等)は直接書き戻し。
                    if (_dataSource != null)
                    {
                        _dataSource.Rename(_entity, value);
                    }
                    else
                    {
                        _entity.Name = value;
                    }
                    OnPropertyChanged();
                }
            }
        }

        /// <summary>モデル(Entity.Name)が外部から変わったとき(差分更新/Undo)に表示を更新する。</summary>
        public void RefreshName() => OnPropertyChanged(nameof(DisplayName));

        /// <summary>データ源が種別ラベル(クラス名等)を持っていればそれを、無ければ "Entity"。</summary>
        public override string TypeLabel =>
            string.IsNullOrEmpty(_entity.TypeLabel) ? "Entity" : _entity.TypeLabel;

        /// <summary>
        /// Prefab インスタンス由来の派生エンティティか(Unity 同様、名前を水色で出す)。
        /// 判定は Core の一般概念 DerivedFrom(非 null = 派生)— Outliner は Prefab を知らないまま。
        /// </summary>
        public override bool IsDerived => _entity.DerivedFrom != null;
    }
}
