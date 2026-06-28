using System;
using System.Collections.Generic;
using ZenEditor.Reflection.Entities;

namespace ZenEditor.Core.Assets
{
    /// <summary>
    /// シーン(<see cref="WorldAsset"/>)内の 1 オブジェクトを表すモデル層の要素。
    /// アウトライナーはこれを直接ラップして表示する(旧 Outliner 用 DTO は廃止)。
    /// 将来エンジン(C++)連携が入ったら、ここに実体への参照や ID を持たせる。
    /// </summary>
    public sealed class Entity
    {
        public string Name { get; set; } = string.Empty;

        /// <summary>「Type」列に出す種別ラベル(例: コンポーネント/クラス名)。空なら既定推定。</summary>
        public string TypeLabel { get; set; } = string.Empty;

        /// <summary>選択時に Details などへ渡す任意ペイロード(レガシ/モック用。例: PropertyDocument)。</summary>
        public object? Payload { get; set; }

        /// <summary>このエンティティが所有するコンポーネント(動的型。フラットな所有リスト。C++ Entity._components 相当)。</summary>
        public List<ComponentInstance> Components { get; } = new();

        /// <summary>
        /// ルート Spatial コンポーネント(transform 階層の根。C++ Entity._rootSpatialComponent 相当)。
        /// 最初に追加された Spatial がルートになり、以降の Spatial はこの配下にぶら下がる。
        /// </summary>
        public ComponentInstance? RootSpatial { get; private set; }

        /// <summary>コンポーネント階層パネルで現在選択中=Details に出すコンポーネント。</summary>
        public ComponentInstance? ActiveComponent { get; set; }

        /// <summary>
        /// コンポーネントを追加する。所有リストへ載せ、Spatial なら階層へアタッチする
        /// (C++ <c>Entity::AddComponent</c> と同じ規則: 最初の Spatial=ルート、以降は parentSpatial か
        /// ルート配下)。非 Spatial はフラットなまま。
        /// </summary>
        public void AddComponent(ComponentInstance component, ComponentInstance? parentSpatial = null)
        {
            Components.Add(component);

            if (!component.IsSpatial)
            {
                return; // 非 Spatial は階層を作らない(エンティティ直下のフラット)。
            }
            if (RootSpatial == null)
            {
                RootSpatial = component; // 最初の Spatial がルート。
                return;
            }
            ComponentInstance parent = parentSpatial is { IsSpatial: true } ? parentSpatial : RootSpatial;
            component.Parent = parent;
            parent.Children.Add(component);
        }

        /// <summary>comp を newParent 配下へ index 位置に付け替えてよいか(Spatial 同士・循環なし・ルート不可)。</summary>
        public bool CanReparentComponent(ComponentInstance comp, ComponentInstance? newParent)
        {
            if (!comp.IsSpatial || ReferenceEquals(comp, RootSpatial))
            {
                return false; // 非 Spatial・ルートは付け替え対象外。
            }
            if (newParent is not { IsSpatial: true } || ReferenceEquals(newParent, comp))
            {
                return false; // 落とし先は Spatial、かつ自分自身でない。
            }
            return !IsDescendant(newParent, comp); // 自分の子孫へは落とせない(循環防止)。
        }

        /// <summary>comp を newParent.Children の index 位置へ付け替える(検証は CanReparentComponent 済み前提)。</summary>
        public void ReparentComponent(ComponentInstance comp, ComponentInstance newParent, int index)
        {
            comp.Parent?.Children.Remove(comp);
            comp.Parent = newParent;
            index = Math.Clamp(index, 0, newParent.Children.Count);
            newParent.Children.Insert(index, comp);
        }

        private static bool IsDescendant(ComponentInstance node, ComponentInstance ancestor)
        {
            for (ComponentInstance? n = node; n != null; n = n.Parent)
            {
                if (ReferenceEquals(n, ancestor))
                {
                    return true;
                }
            }
            return false;
        }

        /// <summary>子エンティティ(アタッチ階層)。</summary>
        public List<Entity> Children { get; } = new();

        public Entity() { }

        public Entity(string name, params Entity[] children)
        {
            Name = name;
            Children.AddRange(children);
        }
    }
}
