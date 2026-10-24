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

        /// <summary>
        /// cls の必須コンポーネント(schema "requires"=C++ ZNCLASS(RequireComponent)。基底チェーン集約+
        /// 推移閉包)を、依存が先に来る順で返す。グラフの非循環は HeaderTool が生成時に保証済み。
        /// 呼び出し側は既存コンポーネントで満たされているもの(多相一致)を除いて追加する。
        /// </summary>
        public IReadOnlyList<ZnClass> RequiredComponentClasses(ZnClass cls)
        {
            var result = new List<ZnClass>();
            var visited = new HashSet<string>(StringComparer.Ordinal);
            Visit(cls);
            return result;

            void Visit(ZnClass type)
            {
                for (ZnClass? current = type; current != null;
                     current = current.BaseId is { } baseId ? _registry.FindClass(baseId) : null)
                {
                    foreach (string requiredName in current.Requires)
                    {
                        if (!visited.Add(requiredName) || _registry.FindClass(requiredName) is not { } required)
                        {
                            continue;
                        }
                        Visit(required); // 孫依存を先に
                        result.Add(required);
                    }
                }
            }
        }

        /// <summary>cls が baseName(またはその派生)か。requires の充足判定(多相一致)にも使う。</summary>
        public bool DerivesFrom(ZnClass cls, string baseName)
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
        /// 追加候補のコンポーネント型(型名 = id)を返す。**AddComponentMenu を持つ(opt-in)構築可能な EntityComponent 派生**だけ
        /// (C++ ZNCLASS(AddComponentMenu = "…") / C# [AddComponentMenu("…")]。基底・内部用は付けないのでメニューに出ない)。
        /// 並びはメニューパス順。AddComponentMenu を 1 つも持たないスキーマ(モック等)では従来どおり全 EntityComponent 派生、
        /// EntityComponent 階層すら無ければ全クラスにフォールバックして、どのスキーマでも Add/Create が使えるようにする。
        /// </summary>
        public IReadOnlyList<string> ComponentTypeNames()
        {
            var addable = new List<ZnClass>();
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
                    if (cls.IsAddable)
                    {
                        addable.Add(cls);
                    }
                }
            }
            if (addable.Count > 0)
            {
                addable.Sort((a, b) => string.CompareOrdinal(a.AddComponentMenu, b.AddComponentMenu));
                return addable.ConvertAll(c => c.Name);
            }
            List<string> result = components.Count > 0 ? components : allClasses;
            result.Sort(StringComparer.Ordinal);
            return result;
        }

        /// <summary>追加メニューのパス("カテゴリ/…/表示名")。無ければ型名(フォールバック列挙のとき)。</summary>
        public string ComponentMenuPath(string typeName) =>
            _registry.FindClass(typeName)?.AddComponentMenu ?? typeName;

        private bool IsComponent(ZnClass cls) => DerivesFrom(cls, "EntityComponent");

        /// <summary>
        /// エンティティに付けられるコンポーネント型か = 構築可能(抽象でない)で EntityComponent の派生(基底そのものは除く)。
        /// 追加候補(<see cref="ComponentTypeNames"/>)と同じく、EntityComponent 階層の無いスキーマ(モック)では構築可能なクラス全部。
        /// 型名を直接受ける入口(外からの操作)が、候補一覧に出ない型(基底・非コンポーネント)を文書へ入れないための判定。
        /// </summary>
        public bool IsCreatableComponent(string typeName)
        {
            if (_registry.FindClass(typeName) is not { Constructible: true } cls)
            {
                return false;
            }
            return _registry.FindClass("EntityComponent") == null || (cls.Name != "EntityComponent" && IsComponent(cls));
        }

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
