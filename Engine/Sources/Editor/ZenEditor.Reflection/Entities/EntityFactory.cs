using System;
using System.Collections.Generic;

namespace ZenEditor.Reflection.Entities
{
    /// <summary>reflection スキーマ(<see cref="TypeRegistry"/>)からコンポーネント実体を生成する。</summary>
    public sealed class EntityFactory
    {
        private readonly TypeRegistry _registry;

        public EntityFactory(TypeRegistry registry) => _registry = registry;

        public TypeRegistry Registry => _registry;

        /// <summary>型名からコンポーネント実体を作る(既定値はスキーマ既定)。型が無ければ null。</summary>
        public ComponentInstance? CreateComponent(string typeName)
        {
            if (_registry.FindClass(typeName) is not { } cls)
            {
                return null;
            }
            return Build(cls);
        }

        /// <summary>
        /// クラスからコンポーネント実体を組む。既定値は <see cref="DefaultValues"/>(スキーマの per-field 既定=
        /// C++ 初期化子を反映)。TransformComponent の scale=1/rotation=identity や Light の color=白も、
        /// スキーマ既定として自然に入る(以前の型別の特別対応は不要)。
        /// </summary>
        private ComponentInstance Build(ZnClass cls) =>
            new(cls, DefaultValues.ForClass(_registry, cls), IsTransform(cls));

        /// <summary>
        /// cls が TransformComponent(C++ の <c>TransformComponent</c> 派生)かどうかを継承チェーンから判定する。
        /// transform なコンポーネントだけが階層(ツリー)にネストできる。
        /// </summary>
        public bool IsTransform(ZnClass cls) => DerivesFrom(cls, "TransformComponent");

        private bool DerivesFrom(ZnClass cls, string baseName)
        {
            for (ZnClass? current = cls; current != null;
                 current = current.BaseId is { } baseId ? _registry.FindClass(baseId) : null)
            {
                if (current.Name == baseName)
                {
                    return true;
                }
            }
            return false;
        }

        /// <summary>
        /// 新規エンティティの既定コンポーネントを作る。TransformComponent があればそれ、
        /// 無ければ(mock スキーマ等)レジストリ内の最初のクラスにフォールバックする。
        /// </summary>
        public ComponentInstance? CreateDefaultComponent() =>
            CreateComponent("TransformComponent") ?? CreateFirstClass();

        /// <summary>
        /// 追加候補のコンポーネント型を名前順で返す。基本は EntityComponent 派生(基底自身は除く)。
        /// 派生が 1 つも無いスキーマ(モック等、EntityComponent 階層を持たない)では全クラスにフォールバックして、
        /// どのスキーマでも Add/Create が使えるようにする。
        /// </summary>
        public IReadOnlyList<string> ComponentTypeNames()
        {
            var components = new List<string>();
            var allClasses = new List<string>();
            foreach (ZnType type in _registry.Types.Values)
            {
                if (type is not ZnClass cls)
                {
                    continue;
                }
                allClasses.Add(cls.Name);
                if (cls.Name != "EntityComponent" && IsComponent(cls))
                {
                    components.Add(cls.Name);
                }
            }
            List<string> result = components.Count > 0 ? components : allClasses;
            result.Sort(StringComparer.Ordinal);
            return result;
        }

        private bool IsComponent(ZnClass cls) => DerivesFrom(cls, "EntityComponent");

        private ComponentInstance? CreateFirstClass()
        {
            foreach (ZnType type in _registry.Types.Values)
            {
                if (type is ZnClass cls)
                {
                    return Build(cls);
                }
            }
            return null;
        }
    }
}
