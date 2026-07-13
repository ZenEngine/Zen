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
        /// <summary>世界内で安定なコンポーネント ID(採番は EntityDocument)。既定 None。参照等価の代わりに同定/同期に使う。
        /// set は EntityDocument が採番/adoption 時に使う(編集は document 経由が原則)。</summary>
        public ComponentId Id { get; set; }

        public ZnClass Type { get; }
        public StructValue Values { get; }

        /// <summary>コンポーネント階層パネルに出す表示名(既定は型名)。</summary>
        public string Name { get; set; }

        /// <summary>
        /// TransformComponent(C++ の <c>TransformComponent</c> 派生 = transform と親子階層を持つ)か。
        /// これが true のものだけがツリー状にネストできる(非 transform はエンティティ直下のフラット)。
        /// 判定は生成時(<see cref="EntityFactory"/>)に reflection スキーマの継承チェーンから決まる。
        /// </summary>
        public bool IsTransform { get; }

        /// <summary>
        /// このコンポーネントを生成した所有者のマーカ(非 null = **派生**。テンプレートから作られたもの)。
        /// 中身は所有モジュールのもので、ここでは解釈しない。派生は永続化されない(所有者が再構築する)。
        /// </summary>
        public object? DerivedFrom { get; set; }

        public ComponentInstance(ZnClass type, StructValue values, bool isTransform = false)
        {
            Type = type;
            Values = values;
            Name = type.Name;
            IsTransform = isTransform;
        }

        /// <summary>Details パネル(選択ペイロード)へ渡す運搬役。</summary>
        public PropertyDocument ToDocument() => new(Type, Values);
    }
}
