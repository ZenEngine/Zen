using System;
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
        private readonly IEntityVisibilityService? _visibility;

        public EntityTreeItemViewModel(Entity entity, IOutlinerDataSource? dataSource = null,
            IEntityVisibilityService? visibility = null)
        {
            _entity = entity;
            _dataSource = dataSource;
            _visibility = visibility;
        }

        /// <summary>ラップしている Model 層のエンティティ(この型固有。基底/契約には出さない)。</summary>
        public Entity Entity => _entity;

        public override Avalonia.Media.IImage Icon
        {
            get
            {
                if (_entity.TypeLabel == "Prefab")
                    return UI.ComponentIcons.Resolve("Prefab");
                // 保存時のラベルより現在の構成を優先する。Transform は代表候補の最後。
                foreach (var component in _entity.Components)
                    if (component.Type.Name != "TransformComponent" && UI.ComponentIcons.HasIcon(component.Type.Name))
                        return UI.ComponentIcons.Resolve(component.Type.Name);
                return _entity.Components.Count > 0
                    ? UI.ComponentIcons.Resolve(_entity.Components[0].Type.Name)
                    : UI.ComponentIcons.Generic;
            }
        }

        public void RefreshIcon() => OnPropertyChanged(nameof(Icon));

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
        /// Prefab インスタンス由来の派生エンティティか(名前を水色で出す)。
        /// 判定は Core の一般概念 DerivedFrom(非 null = 派生)— Outliner は Prefab を知らないまま。
        /// </summary>
        public override bool IsDerived => _entity.DerivedFrom != null;

        // ----- 可視性(真実は IEntityVisibilityService の導出。サービス未接続=モックは永続フラグのみ) -----

        public override bool CanToggleVisibility => true;

        /// <summary>自分の一時非表示(目アイコンの入力ビット)。</summary>
        public bool IsEditorHidden => _visibility?.IsEditorHidden(_entity.Id) ?? false;

        public override bool IsHiddenInHierarchy =>
            _visibility != null ? !_visibility.IsVisibleInHierarchy(_entity) : !_entity.Visible;

        public override bool IsHiddenByAncestor => IsHiddenInHierarchy && !IsEditorHidden && _entity.Visible;

        public override bool IsPersistentlyHidden => !_entity.Visible;

        /// <summary>
        /// 目アイコンの横取り(Outliner VM が設定)。true を返したら処理済み(自行だけの反転はしない)。
        /// 「クリックした行が選択に含まれていれば選択全体へ適用」を VM 側で行うための seam。
        /// 行 VM 自身は選択を知らないので、ここで判断しない。
        /// </summary>
        internal Func<EntityTreeItemViewModel, bool>? ToggleVisibilityInterceptor { get; set; }

        /// <summary>目アイコン: 自分の一時非表示だけを反転する(祖先の状態は触らない)。</summary>
        protected override void OnToggleVisibility()
        {
            if (ToggleVisibilityInterceptor?.Invoke(this) == true)
            {
                return;
            }
            if (_visibility != null)
            {
                _visibility.SetEditorHidden(_entity.Id, !IsEditorHidden);
            }
            else
            {
                _entity.Visible = !_entity.Visible; // データ源未接続(モック)は永続フラグを直接反転
                RefreshVisibility();
            }
        }
    }
}
