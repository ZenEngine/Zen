using System;
using System.Collections.Generic;

namespace ZenEditor.Reflection
{
    /// <summary>
    /// 型定義(ZnEnum/ZnStruct/ZnClass)の集合。エンジン reflection から取得して Id 引きでキャッシュする。
    /// <see cref="Version"/> が変わったら無効化して取り直す想定。
    /// </summary>
    public sealed class TypeRegistry
    {
        private readonly Dictionary<TypeId, ZnType> _types;

        public TypeRegistry(string version, IEnumerable<ZnType> types)
        {
            Version = version;
            _types = new Dictionary<TypeId, ZnType>();
            foreach (ZnType t in types)
            {
                _types[t.Id] = t;
            }
        }

        public string Version { get; }

        public IReadOnlyDictionary<TypeId, ZnType> Types => _types;

        public ZnType? Find(TypeId id) => _types.TryGetValue(id, out ZnType? t) ? t : null;

        public ZnEnum? FindEnum(TypeId id) => Find(id) as ZnEnum;
        public ZnStruct? FindStruct(TypeId id) => Find(id) as ZnStruct;
        public ZnClass? FindClass(TypeId id) => Find(id) as ZnClass;

        /// <summary>ZnTypeRef を解決して対応する型定義を返す(Enum/Struct/Object のみ。プリミティブは null)。</summary>
        public ZnType? Resolve(ZnTypeRef type) => type.Kind switch
        {
            TypeKind.Enum when type.EnumId is { } id => Find(id),
            TypeKind.Struct when type.StructId is { } id => Find(id),
            TypeKind.Object when type.ClassId is { } id => Find(id),
            _ => null,
        };

        /// <summary>
        /// クラスの全フィールドを継承順(基底→派生)で列挙する。
        /// BaseId を辿って親のフィールドを先に並べる(UE の Details と同じ並び)。
        /// </summary>
        public IReadOnlyList<Property> GetAllFields(ZnClass cls)
        {
            var result = new List<Property>();
            CollectFields(cls, result, new HashSet<TypeId>());
            return result;
        }

        private void CollectFields(ZnClass cls, List<Property> into, HashSet<TypeId> visited)
        {
            if (!visited.Add(cls.Id))
            {
                return; // 循環防止
            }
            if (cls.BaseId is { } baseId && FindClass(baseId) is { } baseCls)
            {
                CollectFields(baseCls, into, visited);
            }
            into.AddRange(cls.Fields);
        }
    }
}
