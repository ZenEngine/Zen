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

        public static PrefabTreeNode ForEntity(Entity entity) =>
            new(entity.Name, "Entity") { Entity = entity };

        public static PrefabTreeNode ForComponent(Entity owner, ComponentInstance component) =>
            new(component.Name, component.Type.Name) { Entity = owner, Component = component };

        /// <summary>この行が属するエンティティ(コンポーネント行なら所有者)。</summary>
        public Entity? Entity { get; private init; }

        /// <summary>コンポーネント行なら非 null。エンティティ行なら null。</summary>
        public ComponentInstance? Component { get; private init; }

        public bool IsComponent => Component != null;

        [ObservableProperty]
        public partial string Label { get; set; }

        public string TypeLabel { get; }

        [ObservableProperty]
        public partial bool IsExpanded { get; set; } = true;

        public ObservableCollection<PrefabTreeNode> Children { get; } = new();
    }
}
