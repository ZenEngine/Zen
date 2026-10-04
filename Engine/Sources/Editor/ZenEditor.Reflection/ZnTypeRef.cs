using System;
using System.Linq;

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
    /// 整数の幅と符号(C++ reflection の Int8〜UInt64。schema の kind)。値は幅に依らず long で持ち、wire は符号付き varint。
    /// ランタイムは long の下位バイトをフィールドの幅ぶん写すだけなので、範囲外の値は黙って化ける(UInt8 に 300 = 44)。
    /// エディタは書く前にこの幅で範囲を見る。<see cref="Unspecified"/> = 幅の情報なし(long 全域)。
    /// </summary>
    public enum IntegerType
    {
        Unspecified = 0,
        Int8,
        UInt8,
        Int16,
        UInt16,
        Int32,
        UInt32,
        Int64,
        UInt64,
    }

    /// <summary>
    /// オブジェクト参照(C++ の <c>EntityHandle</c> / <c>ComponentHandle</c> / <c>TComponentHandle&lt;T&gt;</c>)の種類。
    /// </summary>
    public enum ObjectRefKind
    {
        None = 0,
        /// <summary>Entity への参照(C++ reflection の EntityRef)。</summary>
        Entity,
        /// <summary>コンポーネントへの参照(C++ reflection の ComponentRef)。</summary>
        Component,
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

        /// <summary>
        /// オブジェクト参照(Entity / コンポーネント)のとき、その種類。値表現は <see cref="SceneObjectRef"/> の
        /// 文字列(<see cref="Kind"/>=String)のまま、意味を**型自身が運ぶ**(<see cref="ResourceTypeId"/> と同じ流儀。
        /// 配列の <see cref="Element"/> にも同じ形で載る)。エディタの正本はこの identity の値で、ランタイムは
        /// ハンドルで持つ(<c>Docs/Design/EntityReference.md</c> §2)。
        /// </summary>
        public ObjectRefKind ObjectRef { get; init; }

        /// <summary>
        /// <see cref="ObjectRefKind.Component"/> の型制約(C++ <c>TComponentHandle&lt;T&gt;</c> の T の型名)。
        /// null/空 = 型を問わない(<c>ComponentHandle</c>)。
        /// </summary>
        public string? ComponentTypeName { get; init; }

        /// <summary>オブジェクト参照か(値は <see cref="SceneObjectRef"/> の文字列)。</summary>
        public bool IsObjectRef => ObjectRef != ObjectRefKind.None;

        /// <summary>
        /// 型参照(C# <c>SubclassOf&lt;T&gt;</c> / C++ <c>TSubclassOf&lt;T&gt;</c>。schema の kind "TypeRef")のとき、T の型名
        /// (候補 = この型の派生で作れるもの)。値は型の正典名の文字列(<see cref="Kind"/>=String)。
        /// <c>Docs/Design/ScriptData.md</c> §2。
        /// </summary>
        public string? SubclassBaseName { get; init; }

        /// <summary>型参照か(値は型名の文字列、<see cref="SubclassBaseName"/> が型制約)。</summary>
        public bool IsTypeReference => SubclassBaseName != null;

        /// <summary><see cref="TypeKind.Int"/> のときの幅と符号(<see cref="IntegerType.Unspecified"/> = 不明)。配列の要素型にも載る。</summary>
        public IntegerType IntegerType { get; init; }

        /// <summary>
        /// 整数の幅で表せる範囲。幅が分からない・long 全域なら false。
        /// Int64 と UInt64 は long 全域: UInt64 は long のビットパターンで持つ(上位ビットが立つと負数に見えるが正常。
        /// 例: 衝突応答のマスク = Docs/Design/CollisionChannels.md)。
        /// </summary>
        public bool TryGetIntegerRange(out long min, out long max)
        {
            (min, max) = IntegerType switch
            {
                IntegerType.Int8 => (sbyte.MinValue, sbyte.MaxValue),
                IntegerType.UInt8 => (byte.MinValue, byte.MaxValue),
                IntegerType.Int16 => (short.MinValue, short.MaxValue),
                IntegerType.UInt16 => (ushort.MinValue, ushort.MaxValue),
                IntegerType.Int32 => (int.MinValue, int.MaxValue),
                IntegerType.UInt32 => (uint.MinValue, uint.MaxValue),
                _ => (long.MinValue, long.MaxValue),
            };
            return Kind == TypeKind.Int && IntegerType is not (IntegerType.Unspecified or IntegerType.Int64 or IntegerType.UInt64);
        }

        public bool IsContainer => Kind is TypeKind.Array or TypeKind.Set or TypeKind.Map;

        // ---- 生成ヘルパ(MockSchema やテストで読みやすく組むため) ----

        public static readonly ZnTypeRef Bool = new() { Kind = TypeKind.Bool };
        public static readonly ZnTypeRef Int = new() { Kind = TypeKind.Int };
        private static readonly ZnTypeRef[] Integers = System.Enum.GetValues<IntegerType>()
            .Select(t => t == IntegerType.Unspecified ? Int : new ZnTypeRef { Kind = TypeKind.Int, IntegerType = t }).ToArray();
        public static readonly ZnTypeRef Float = new() { Kind = TypeKind.Float };
        public static readonly ZnTypeRef Double = new() { Kind = TypeKind.Double };
        public static readonly ZnTypeRef String = new() { Kind = TypeKind.String };
        public static readonly ZnTypeRef Name = new() { Kind = TypeKind.Name };

        /// <summary>幅付きの整数(共有インスタンス)。</summary>
        public static ZnTypeRef Integer(IntegerType type) => Integers[(int)type];
        public static ZnTypeRef Enum(string enumId) => new() { Kind = TypeKind.Enum, EnumId = enumId };
        public static ZnTypeRef Struct(string structId) => new() { Kind = TypeKind.Struct, StructId = structId };
        /// <summary>アセット参照(値=Guid 文字列)。resourceTypeId は参照先 Resource の kTypeId。</summary>
        public static ZnTypeRef ResourceRef(AssetTypeId resourceTypeId) =>
            new() { Kind = TypeKind.String, ResourceTypeId = resourceTypeId };
        /// <summary>Entity への参照(値 = <see cref="SceneObjectRef"/> の文字列)。</summary>
        public static readonly ZnTypeRef EntityRef = new() { Kind = TypeKind.String, ObjectRef = ObjectRefKind.Entity };
        /// <summary>コンポーネントへの参照。componentTypeName = 型制約(null = 型を問わない)。</summary>
        public static ZnTypeRef ComponentRef(string? componentTypeName) =>
            new() { Kind = TypeKind.String, ObjectRef = ObjectRefKind.Component, ComponentTypeName = componentTypeName };
        /// <summary>型参照(値 = 型の正典名の文字列)。baseName = 型制約(この型の派生だけを選べる)。</summary>
        public static ZnTypeRef TypeReference(string baseName) =>
            new() { Kind = TypeKind.String, SubclassBaseName = baseName };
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
            TypeKind.Int when IntegerType != IntegerType.Unspecified => IntegerType.ToString(),
            _ => Kind.ToString(),
        };
    }
}
