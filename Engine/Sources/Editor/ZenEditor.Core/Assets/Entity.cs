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
        /// <summary>世界内で安定なエンティティ ID(採番は WorldDocument)。既定 None。参照等価の代わりに同定/同期に使う。
        /// set は WorldDocument が採番/adoption 時に使う(編集は document 経由が原則)。</summary>
        public EntityId Id { get; set; }

        /// <summary>このエンティティの変更世代(編集/同期の版管理用。変更ごとに更新)。</summary>
        public uint Revision { get; set; }

        public string Name { get; set; } = string.Empty;

        /// <summary>「Type」列に出す種別ラベル(例: コンポーネント/クラス名)。空なら既定推定。</summary>
        public string TypeLabel { get; set; } = string.Empty;

        /// <summary>選択時に Details などへ渡す任意ペイロード(レガシ/モック用。例: PropertyDocument)。</summary>
        public object? Payload { get; set; }

        /// <summary>このエンティティが所有するコンポーネント(動的型)。<b>フラット</b>(Unity 同様、コンポーネント間に
        /// 階層は持たない)。transform の親子は <see cref="Children"/>(エンティティ階層)で表す。C++ Entity._components 相当。</summary>
        public List<ComponentInstance> Components { get; } = new();

        /// <summary>コンポーネント一覧パネルで現在選択中=Details に出すコンポーネント。</summary>
        public ComponentInstance? ActiveComponent { get; set; }

        /// <summary>コンポーネントを末尾へ追加する(フラット)。</summary>
        public void AddComponent(ComponentInstance component) => Components.Add(component);

        /// <summary>コンポーネントを取り除く(フラット)。AddComponent の逆。</summary>
        public bool RemoveComponent(ComponentInstance component)
        {
            if (!Components.Remove(component))
            {
                return false;
            }
            if (ReferenceEquals(ActiveComponent, component))
            {
                ActiveComponent = null;
            }
            return true;
        }

        /// <summary>子エンティティ(transform 親子 = エンティティ階層。Unity の GameObject 親子相当)。</summary>
        public List<Entity> Children { get; } = new();

        public Entity() { }

        public Entity(string name, params Entity[] children)
        {
            Name = name;
            Children.AddRange(children);
        }
    }
}
