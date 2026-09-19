using System;

namespace ZenEditor.Reflection
{
    /// <summary>プロパティの値カテゴリ。エンジン reflection の型分類を CLR 非依存のタグで表す。</summary>
    public enum TypeKind
    {
        Unknown = 0,
        Bool,
        Int,
        Float,
        Double,
        String,
        Name,
        Enum,
        Struct,
        Object,
        Array,
        Set,
        Map,
    }

    /// <summary>
    /// プロパティの「型」を表す再帰記述子。コンテナ(Array/Set/Map)は要素型を入れ子で持つ。
    /// Enum/Struct/Object は <see cref="TypeRegistry"/> 内の型定義を Id で参照する。
    /// </summary>
    public sealed class ZnTypeRef
    {
        public TypeKind Kind { get; init; }

        /// <summary><see cref="TypeKind.Enum"/> のとき、参照する <see cref="ZnEnum"/> の Id。</summary>
        public TypeId? EnumId { get; init; }

        /// <summary><see cref="TypeKind.Struct"/> のとき、参照する <see cref="ZnStruct"/> の Id。</summary>
        public TypeId? StructId { get; init; }

        /// <summary><see cref="TypeKind.Object"/> のとき、参照先クラス <see cref="ZnClass"/> の Id。</summary>
        public TypeId? ClassId { get; init; }

        /// <summary><see cref="TypeKind.Array"/> / <see cref="TypeKind.Set"/> の要素型。</summary>
        public ZnTypeRef? Element { get; init; }

        /// <summary><see cref="TypeKind.Map"/> のキー型。</summary>
        public ZnTypeRef? Key { get; init; }

        /// <summary><see cref="TypeKind.Map"/> の値型。</summary>
        public ZnTypeRef? Value { get; init; }

        /// <summary>
        /// アセット参照(C++ reflection の ResourceRef=<c>TResourcePtr&lt;T&gt;</c>)のとき、参照先アセットの
        /// wire 型 ID(Resource の kTypeId)。0 = アセット参照ではない。値表現は Guid 文字列(<see cref="Kind"/>=String)の
        /// まま、「どのアセット型を選べるか」という意味を**型自身が運ぶ**。配列の <see cref="Element"/> にも
        /// 同じ形で載るため、配列要素のアセットピッカー/参照収集も型だけ見れば済む(プロパティ側 Meta に依存しない)。
        /// </summary>
        public AssetTypeId ResourceTypeId { get; init; }

        /// <summary>アセット参照か(値は Guid 文字列、<see cref="ResourceTypeId"/> が参照先の型制約)。</summary>
        public bool IsResourceRef => ResourceTypeId.IsValid;

        public bool IsContainer => Kind is TypeKind.Array or TypeKind.Set or TypeKind.Map;

        // ---- 生成ヘルパ(MockSchema やテストで読みやすく組むため) ----

        public static readonly ZnTypeRef Bool = new() { Kind = TypeKind.Bool };
        public static readonly ZnTypeRef Int = new() { Kind = TypeKind.Int };
        public static readonly ZnTypeRef Float = new() { Kind = TypeKind.Float };
        public static readonly ZnTypeRef Double = new() { Kind = TypeKind.Double };
        public static readonly ZnTypeRef String = new() { Kind = TypeKind.String };
        public static readonly ZnTypeRef Name = new() { Kind = TypeKind.Name };

        public static ZnTypeRef Enum(string enumId) => new() { Kind = TypeKind.Enum, EnumId = enumId };
        public static ZnTypeRef Struct(string structId) => new() { Kind = TypeKind.Struct, StructId = structId };
        /// <summary>アセット参照(値=Guid 文字列)。resourceTypeId は参照先 Resource の kTypeId。</summary>
        public static ZnTypeRef ResourceRef(AssetTypeId resourceTypeId) =>
            new() { Kind = TypeKind.String, ResourceTypeId = resourceTypeId };
        public static ZnTypeRef Object(string classId) => new() { Kind = TypeKind.Object, ClassId = classId };
        public static ZnTypeRef Array(ZnTypeRef element) => new() { Kind = TypeKind.Array, Element = element };
        public static ZnTypeRef Set(ZnTypeRef element) => new() { Kind = TypeKind.Set, Element = element };
        public static ZnTypeRef Map(ZnTypeRef key, ZnTypeRef value) =>
            new() { Kind = TypeKind.Map, Key = key, Value = value };

        public override string ToString() => Kind switch
        {
            TypeKind.Enum => $"Enum({EnumId})",
            TypeKind.Struct => $"Struct({StructId})",
            TypeKind.Object => $"Object({ClassId})",
            TypeKind.Array => $"Array<{Element}>",
            TypeKind.Set => $"Set<{Element}>",
            TypeKind.Map => $"Map<{Key},{Value}>",
            _ => Kind.ToString(),
        };
    }
}
