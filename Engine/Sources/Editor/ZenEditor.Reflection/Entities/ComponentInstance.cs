using System.Collections.Generic;

namespace ZenEditor.Reflection.Entities
{
    /// <summary>
    /// コンポーネントの実体(動的型)。型は reflection スキーマの <see cref="ZnClass"/>、値は schema 駆動の
    /// 値バッグ(<see cref="StructValue"/>)。型ごとの C# クラスを書かず、スキーマから動的に表現する
    /// (UE の UObject イントロスペクションと同じ思想)。子コンポーネントを持ち階層を成す。
    ///
    /// エンティティ自体は Core の <c>ZenEditor.Core.Assets.Entity</c>(アウトライナー/シーンのモデル)を使う。
    /// </summary>
    public sealed class ComponentInstance
    {
        public ZnClass Type { get; }
        public StructValue Values { get; }

        /// <summary>コンポーネント階層パネルに出す表示名(既定は型名)。</summary>
        public string Name { get; set; }

        /// <summary>
        /// SpatialComponent(C++ の <c>SpatialComponent</c> 派生 = transform と親子階層を持つ)か。
        /// これが true のものだけがツリー状にネストできる(非 Spatial はエンティティ直下のフラット)。
        /// 判定は生成時(<see cref="EntityFactory"/>)に reflection スキーマの継承チェーンから決まる。
        /// </summary>
        public bool IsSpatial { get; }

        /// <summary>親 Spatial コンポーネント(ルート/非 Spatial は null)。階層の付け替えで更新する。</summary>
        public ComponentInstance? Parent { get; set; }

        /// <summary>子コンポーネント(アタッチ階層。Spatial のみ)。</summary>
        public List<ComponentInstance> Children { get; } = new();

        public ComponentInstance(ZnClass type, StructValue values, bool isSpatial = false)
        {
            Type = type;
            Values = values;
            Name = type.Name;
            IsSpatial = isSpatial;
        }

        /// <summary>Details パネル(選択ペイロード)へ渡す運搬役。</summary>
        public PropertyDocument ToDocument() => new(Type, Values);
    }
}
