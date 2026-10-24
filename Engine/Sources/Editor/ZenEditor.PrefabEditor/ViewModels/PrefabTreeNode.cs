using System.Collections.ObjectModel;
using CommunityToolkit.Mvvm.ComponentModel;
using ZenEditor.Core.Assets;
using ZenEditor.Reflection.Entities;

namespace ZenEditor.PrefabEditor.ViewModels
{
    /// <summary>
    /// Prefab ツリーの 1 行。エンティティ(子エンティティとコンポーネントを持つ)か、コンポーネント。
    /// モデル(<see cref="Entity"/> / <see cref="ComponentInstance"/>)への参照だけを持ち、値は複製しない。
    /// </summary>
    public sealed partial class PrefabTreeNode : ObservableObject
    {
        private PrefabTreeNode(string label, string typeLabel)
        {
            Label = label;
            TypeLabel = typeLabel;
        }

        /// <summary>
        /// エンティティ行。ラベルはモデルの <see cref="Entity.TypeLabel"/>(マージがインスタンスのルートに "Prefab" を付ける)。
        /// <paramref name="isInstanceRoot"/> = 配置そのもの(Unity のネスト Prefab の青いキューブ相当)。
        /// </summary>
        public static PrefabTreeNode ForEntity(Entity entity, bool isInstanceRoot = false) =>
            new(entity.Name, string.IsNullOrEmpty(entity.TypeLabel) ? "Entity" : entity.TypeLabel)
            {
                Entity = entity,
                IsInstanceRoot = isInstanceRoot,
                // ネストの中身は既定で畳む(Unity と同じ。開けば中の個体を選んで上書きできる)。
                IsExpanded = !isInstanceRoot,
            };

        public static PrefabTreeNode ForComponent(Entity owner, ComponentInstance component) =>
            new(component.Name, component.Type.Name) { Entity = owner, Component = component };

        /// <summary>この行が属するエンティティ(コンポーネント行なら所有者)。</summary>
        public Entity? Entity { get; private init; }

        /// <summary>コンポーネント行なら非 null。エンティティ行なら null。</summary>
        public ComponentInstance? Component { get; private init; }

        public bool IsComponent => Component != null;

        /// <summary>テンプレート由来(ネスト Prefab の中身)。アウトライナーと同じ水色で描く。</summary>
        public bool IsDerived => (Component?.DerivedFrom ?? Entity?.DerivedFrom) != null;

        /// <summary>ネスト Prefab の配置そのもの(この行を消す = 配置を取り除く)。</summary>
        public bool IsInstanceRoot { get; private init; }

        [ObservableProperty]
        public partial string Label { get; set; }

        public string TypeLabel { get; }

        [ObservableProperty]
        public partial bool IsExpanded { get; set; } = true;

        public ObservableCollection<PrefabTreeNode> Children { get; } = new();
    }
}
