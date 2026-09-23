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
        // 旧名 → 正典名(ZnClass.FormerNames)。名前引きの最後に試す。
        private readonly Dictionary<string, TypeId> _formerNames = new(StringComparer.Ordinal);

        public TypeRegistry(string version, IEnumerable<ZnType> types)
        {
            Version = version;
            _types = new Dictionary<TypeId, ZnType>();
            foreach (ZnType t in types)
            {
                _types[t.Id] = t;
                IndexFormerNames(t);
            }
        }

        public string Version { get; }

        public IReadOnlyDictionary<TypeId, ZnType> Types => _types;

        /// <summary>
        /// 型のオーバーレイを上書き適用する(Id 一致は置換・新規は追加)。C# スクリプト型の**ライブ更新**用
        /// (ビルド→ランタイム reload→scripts.schema.json 再出力→エディタが watch して呼ぶ)。
        /// 読み手(Add Component 一覧・詳細パネル)は参照都度 Find/GetAllFields するため、次のクエリから
        /// 新しい型が見える。**UI スレッドから呼ぶこと**(読み手と同スレッド=ロック不要)。
        /// </summary>
        public void ApplyOverlay(IEnumerable<ZnType> types)
        {
            foreach (ZnType t in types)
            {
                _types[t.Id] = t;
                IndexFormerNames(t);
            }
            OverlayApplied?.Invoke();
        }

        /// <summary>
        /// ライブ更新(C# ホットリロードの schema 再出力等)が適用されたとき。
        /// 表示中のパネルはこれを購読して再構築する — 配置済み ComponentInstance は生成時の
        /// ZnClass を保持し続けるため、購読なしでは選択し直しても古い定義のまま。
        /// </summary>
        public event Action? OverlayApplied;

        /// <summary>Id(型名)で引く。無ければ旧名([FormerName] / ZNCLASS(FormerName))として正典の型を引く。</summary>
        public ZnType? Find(TypeId id)
        {
            if (_types.TryGetValue(id, out ZnType? t))
            {
                return t;
            }
            return id.Value != null && _formerNames.TryGetValue(id.Value, out TypeId canonical)
                && _types.TryGetValue(canonical, out ZnType? renamed) ? renamed : null;
        }

        /// <summary>name が旧名なら true と正典名を返す(正典名そのもの・未知の名前は false)。</summary>
        public bool TryGetRenamed(string name, out string canonicalName)
        {
            if (!_types.ContainsKey(name) && _formerNames.TryGetValue(name, out TypeId canonical))
            {
                canonicalName = canonical.Value;
                return true;
            }
            canonicalName = name;
            return false;
        }

        private void IndexFormerNames(ZnType type)
        {
            if (type is ZnClass cls)
            {
                foreach (string former in cls.FormerNames)
                {
                    _formerNames[former] = cls.Id;
                }
            }
        }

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
