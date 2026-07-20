using System;
using System.Collections;
using System.Collections.Concurrent;
using System.Collections.Generic;
using System.IO;
using System.Linq;
using System.Reflection;
using System.Runtime.CompilerServices;
using System.Text;
using ZenEditor.Core.Assets;

namespace ZenEditor.Core.Serialization
{
    public sealed class FieldTaggedSerializerOptions
    {
        /// <summary>既定(baseline)と等しいフィールドを書かない(UE の CDO 差分相当)。</summary>
        public bool OmitDefaultValues { get; init; } = true;
    }

    /// <summary>
    /// ZTFS v2: 名前キー・タグ付きバイナリ直列化(AssetSystemV2 Source Payload codec)。
    ///
    /// 宣言だけで完結する(UAsset の UCLASS/UPROPERTY と同じ簡潔さ):
    /// - 直列化対象 = <see cref="ZnPropertyAttribute"/> を付けた public get/set プロパティのみ(オプトイン)
    /// - 多相 = 宣言型が abstract のメンバ/要素。実行時型は <see cref="ZnClassAttribute"/> が必須で、
    ///   判別子は予約フィールド "$type"(schema name 文字列)として record 先頭に載る。登録コードは無い
    ///   (基底型ごとにロード済みアセンブリを走査してキャッシュ)
    /// - 参照(<see cref="AssetId"/> / <see cref="AssetId{T}"/>)は専用 wire 種別 AssetRef —
    ///   不透明ブロブ(Bytes)と型で区別されるため、スキャナはヒューリスティクス無しで依存を収集できる
    ///
    /// wire 形式:
    ///   stream := magic(u32 'ZTFS') version(u16 = 2) record
    ///   record := field*(フィールド名の ordinal 昇順 = 決定性。"$type" は '$' が英字より小さく自然に先頭)
    ///   field  := [nameLen: varint][name: UTF-8][wireType: u8][length: varint][value bytes]
    /// 全フィールドが長さ前置なので、未知フィールドは wireType を解釈せずに保持/skip できる。
    /// リネームは wire 破壊(読み互換なし・fail-loud)。読みは厳格: 長さ不整合・不正 UTF-8 名・
    /// 同名重複・未知 "$type" はすべて <see cref="InvalidDataException"/>。
    /// </summary>
    public sealed class FieldTaggedSerializer
    {
        private const uint Magic = 0x5346545Au; // 'ZTFS'
        private const ushort Version = 2;
        private const string TypeFieldName = "$type"; // 多相判別子(C# 識別子は '$' で始められない=衝突しない)

        /// <summary>ZTFS v2 の document ヘッダを書く(StructValueTaggedCodec 等の別入力モデルと共有)。</summary>
        internal static void WriteDocumentHeader(BinaryWriter writer)
        {
            writer.Write(Magic);
            writer.Write(Version);
        }

        /// <summary>ZTFS v2 の document ヘッダを検証して読む(magic/version 不一致は InvalidDataException)。</summary>
        internal static void ReadDocumentHeader(BinaryReader reader)
        {
            if (reader.BaseStream.Length < 6 || reader.ReadUInt32() != Magic)
            {
                throw new InvalidDataException("Invalid field-tagged stream.");
            }
            ushort version = reader.ReadUInt16();
            if (version != Version)
            {
                throw new InvalidDataException($"Unsupported field-tagged version: {version}(v{Version} のみ)");
            }
        }

        public byte[] Serialize<T>(T value, T? baseline = default, FieldTaggedSerializerOptions? options = null)
            where T : notnull =>
            SerializeCore(value, typeof(T), baseline, options);

        /// <summary>実行時型(<c>value.GetType()</c>)で直列化する(Asset 等を実型のまま書きたい時)。</summary>
        public byte[] SerializeRuntime(object value, FieldTaggedSerializerOptions? options = null) =>
            SerializeCore(value, value.GetType(), baseline: null, options);

        public T Deserialize<T>(ReadOnlySpan<byte> bytes, T? target = default)
            where T : notnull =>
            (T)DeserializeCore(bytes, typeof(T), target);

        /// <summary>型を実行時に指定して復元する(ヘッダの型 ID から逆引きした Type で読みたい時)。</summary>
        public object DeserializeRuntime(ReadOnlySpan<byte> bytes, Type type, object? target = null) =>
            DeserializeCore(bytes, type, target);

        // ===== wire type =====

        internal enum Wire : byte
        {
            Null = 0,
            Bool = 1,
            VarIntSigned = 2,   // zigzag(符号付き整数・enum)
            VarIntUnsigned = 3,
            Fixed32 = 4,        // float
            Fixed64 = 5,        // double
            String = 6,         // UTF-8(長さは field length が兼ねる)
            Struct = 7,         // ネスト record(多相なら先頭に "$type")
            Array = 8,          // [count: varint] { [wireType u8][length varint][bytes] }*
            Bytes = 9,          // 真に不透明なバイト列(byte[] / adapter 符号化の外部型)。参照はここに置かない
            AssetRef = 10,      // アセット参照(16B = Low u64 + High u64 LE)。AssetId / AssetId<T>
        }

        // ===== 外部型 adapter(不透明ブロブ専用) =====

        /// <summary>
        /// [ZnProperty] を付けられない外部型(数学型・SDK 型等)の wire 符号化(Wire.Bytes)。
        /// **参照(AssetId 系)には使わない** — 参照は Wire.AssetRef が一級で担う。
        /// Encode は決定的であること(同値 → 同一バイト列)。登録は起動時(スレッド安全)。
        /// </summary>
        public interface IFieldWireAdapter
        {
            Type Type { get; }
            byte[] Encode(object value);
            object Decode(byte[] bytes);
        }

        private static readonly ConcurrentDictionary<Type, IFieldWireAdapter> Adapters = new();

        public static void RegisterAdapter(IFieldWireAdapter adapter) => Adapters[adapter.Type] = adapter;

        // ===== 参照型(Wire.AssetRef)ヘルパ =====

        private static bool IsAssetRef(Type type) =>
            type == typeof(AssetId)
            || (type.IsGenericType && type.GetGenericTypeDefinition() == typeof(AssetId<>));

        private static AssetId ExtractAssetId(object value, Type type) =>
            type == typeof(AssetId)
                ? (AssetId)value
                : (AssetId)(type.GetProperty(nameof(AssetId<Asset>.Value))!.GetValue(value) ?? AssetId.Empty);

        private static object MakeAssetRef(Type type, AssetId id) =>
            type == typeof(AssetId) ? id : Activator.CreateInstance(type, id)!;

        // ===== 多相(宣言型 abstract + [ZnClass]。登録コードなし・走査キャッシュ) =====

        private sealed class PolymorphicSet
        {
            public readonly Dictionary<string, Type> ByName = new(StringComparer.Ordinal);
            public readonly Dictionary<Type, string> ByType = new();
        }

        private static readonly ConcurrentDictionary<Type, PolymorphicSet> PolymorphicCache = new();

        static FieldTaggedSerializer()
        {
            // プラグイン等の遅延ロードで実装型が増えたらキャッシュを引き直す。
            AppDomain.CurrentDomain.AssemblyLoad += (_, _) => PolymorphicCache.Clear();
        }

        /// <summary>宣言型として現れたとき多相扱いになるか。AssetDependencyVisitor が走査面の判定に共有する。</summary>
        internal static bool IsPolymorphicBase(Type type) => type.IsClass && type.IsAbstract;

        private static PolymorphicSet GetPolymorphicSet(Type baseType) =>
            PolymorphicCache.GetOrAdd(baseType, static baseT =>
            {
                var set = new PolymorphicSet();
                foreach (Assembly assembly in AppDomain.CurrentDomain.GetAssemblies())
                {
                    Type[] types;
                    try { types = assembly.GetTypes(); }
                    catch (ReflectionTypeLoadException e) { types = e.Types.Where(t => t != null).ToArray()!; }
                    foreach (Type type in types)
                    {
                        if (type.IsAbstract || !baseT.IsAssignableFrom(type))
                        {
                            continue;
                        }
                        var attribute = type.GetCustomAttribute<ZnClassAttribute>();
                        if (attribute == null)
                        {
                            continue;
                        }
                        string name = attribute.SchemaName ?? type.Name;
                        if (set.ByName.TryGetValue(name, out Type? existing) && existing != type)
                        {
                            throw new InvalidOperationException(
                                $"{baseT.FullName} の schema name '{name}' が重複しています: " +
                                $"{existing.FullName} / {type.FullName}");
                        }
                        set.ByName[name] = type;
                        set.ByType[type] = name;
                    }
                }
                return set;
            });

        private static string SchemaNameOf(Type baseType, Type runtimeType)
        {
            PolymorphicSet set = GetPolymorphicSet(baseType);
            if (!set.ByType.TryGetValue(runtimeType, out string? name))
            {
                throw new InvalidOperationException(
                    $"{runtimeType.FullName} に [ZnClass] がありません(多相基底 {baseType.FullName} の実体として直列化するには必須)。");
            }
            return name;
        }

        private static Type ResolveSchemaType(Type baseType, string schemaName)
        {
            PolymorphicSet set = GetPolymorphicSet(baseType);
            return set.ByName.TryGetValue(schemaName, out Type? type)
                ? type
                : throw new InvalidDataException(
                    $"{baseType.FullName}: 未知の schema type name '{schemaName}'(該当する [ZnClass] 型がロードされていません)。");
        }

        // ===== 未知フィールドの保持(型を汚さないサイドテーブル) =====

        private sealed class UnknownFieldBag
        {
            public readonly List<(string Name, byte Wire, byte[] Bytes)> Fields = new();
        }

        private static readonly ConditionalWeakTable<object, UnknownFieldBag> UnknownFields = new();

        /// <summary>保持中の未知フィールド数(テスト/診断用)。</summary>
        public static int UnknownFieldCount(object instance) =>
            UnknownFields.TryGetValue(instance, out UnknownFieldBag? bag) ? bag.Fields.Count : 0;

        // ===== スキーマ(型 → 名前順のメンバ表。[ZnProperty] オプトイン) =====
        // internal: AssetDependencyVisitor が同じメンバ規約(=wire に載る面)で参照を列挙するために共有する。

        internal sealed record Member(string Name, Type Type,
            Func<object, object?> Get, Action<object, object?> Set);

        private static readonly ConcurrentDictionary<Type, Member[]> MemberCache = new();

        internal static Member[] GetMembers(Type type) => MemberCache.GetOrAdd(type, static t =>
        {
            var members = new List<Member>();
            foreach (PropertyInfo property in t.GetProperties(BindingFlags.Public | BindingFlags.Instance))
            {
                if (!property.CanRead || !property.CanWrite || IsBulk(property)
                    || property.GetCustomAttribute<ZnPropertyAttribute>() == null)
                {
                    continue; // オプトイン: [ZnProperty] の無いプロパティは wire に載らない
                }
                members.Add(new Member(property.Name, property.PropertyType,
                    property.GetValue, (obj, v) => property.SetValue(obj, v)));
            }

            var duplicate = members.GroupBy(m => m.Name, StringComparer.Ordinal).FirstOrDefault(g => g.Count() > 1);
            if (duplicate != null)
            {
                throw new InvalidOperationException(
                    $"{t.FullName} でプロパティ名 '{duplicate.Key}' が重複しています(new 隠蔽等)。wire キーは名前なので一意が必須です。");
            }
            return members.OrderBy(m => m.Name, StringComparer.Ordinal).ToArray(); // 決定性: 常に名前 ordinal 昇順
        });

        // bulk(AssetBulkData)は常に別経路で保存するので payload からは外す(従来規約)。
        private static bool IsBulk(PropertyInfo member) =>
            typeof(AssetBulkData).IsAssignableFrom(member.PropertyType);

        // ===== serialize =====

        private byte[] SerializeCore(
            object value, Type declaredType, object? baseline, FieldTaggedSerializerOptions? options)
        {
            options ??= new FieldTaggedSerializerOptions();

            using var stream = new MemoryStream();
            using var writer = new BinaryWriter(stream, Encoding.UTF8);
            writer.Write(Magic);
            writer.Write(Version);

            // トップレベル多相: root record も同じ規約("$type" を先頭に書き、実行時型で record)。
            if (IsPolymorphicBase(declaredType))
            {
                Type runtime = value.GetType();
                WriteField(writer, TypeFieldName, Wire.String,
                    Encoding.UTF8.GetBytes(SchemaNameOf(declaredType, runtime)));
                WriteRecord(writer, value, baseline?.GetType() == runtime ? baseline : CreateDefault(runtime),
                    runtime, options);
            }
            else
            {
                baseline ??= CreateDefault(declaredType);
                WriteRecord(writer, value, baseline, declaredType, options);
            }
            writer.Flush();
            return stream.ToArray();
        }

        internal static void WriteField(BinaryWriter writer, string name, Wire wire, byte[] bytes)
        {
            byte[] nameBytes = Encoding.UTF8.GetBytes(name);
            writer.Write7BitEncodedInt(nameBytes.Length);
            writer.Write(nameBytes);
            writer.Write((byte)wire);
            writer.Write7BitEncodedInt(bytes.Length);
            writer.Write(bytes);
        }

        private static void WriteRecord(
            BinaryWriter writer, object value, object? baseline, Type declaredType,
            FieldTaggedSerializerOptions options)
        {
            // 既知フィールド + 保持中の未知フィールドを名前でマージして書く(衝突は既知が勝つ)。
            var known = new List<(string Name, byte Wire, byte[] Bytes)>();
            foreach (Member member in GetMembers(declaredType))
            {
                object? current = member.Get(value);
                object? baseValue = baseline != null ? member.Get(baseline) : CreateDefault(member.Type);
                if (options.OmitDefaultValues && DeepEquals(current, baseValue, member.Type))
                {
                    continue;
                }
                (Wire wire, byte[] bytes) = EncodeValue(current, member.Type, options);
                known.Add((member.Name, (byte)wire, bytes));
            }

            IEnumerable<(string Name, byte Wire, byte[] Bytes)> merged = known;
            if (UnknownFields.TryGetValue(value, out UnknownFieldBag? bag) && bag.Fields.Count > 0)
            {
                var knownNames = known.Select(f => f.Name).ToHashSet(StringComparer.Ordinal);
                merged = known.Concat(bag.Fields.Where(f => !knownNames.Contains(f.Name)));
            }

            foreach ((string name, byte wire, byte[] bytes) in merged.OrderBy(f => f.Name, StringComparer.Ordinal))
            {
                WriteField(writer, name, (Wire)wire, bytes);
            }
        }

        private static (Wire Wire, byte[] Bytes) EncodeValue(
            object? value, Type declaredType, FieldTaggedSerializerOptions options)
        {
            using var ms = new MemoryStream();
            using var w = new BinaryWriter(ms, Encoding.UTF8, leaveOpen: true);

            Type type = Nullable.GetUnderlyingType(declaredType) ?? declaredType;
            if (value == null) { return (Wire.Null, Array.Empty<byte>()); }
            if (IsAssetRef(type))
            {
                AssetId id = ExtractAssetId(value, type);
                var bytes = new byte[16];
                BitConverter.TryWriteBytes(bytes.AsSpan(0, 8), id.Low);
                BitConverter.TryWriteBytes(bytes.AsSpan(8, 8), id.High);
                return (Wire.AssetRef, bytes);
            }
            if (type == typeof(byte[])) { return (Wire.Bytes, (byte[])value); } // 不透明ブロブ(拡張データ等)
            if (Adapters.TryGetValue(type, out IFieldWireAdapter? adapter))
            {
                return (Wire.Bytes, adapter.Encode(value));
            }
            if (type == typeof(bool)) { w.Write((bool)value); return Finish(Wire.Bool); }
            if (type.IsEnum || IsSignedIntegral(type))
            {
                WriteZigZag(w, Convert.ToInt64(value));
                return Finish(Wire.VarIntSigned);
            }
            if (IsUnsignedIntegral(type)) { WriteVarULong(w, Convert.ToUInt64(value)); return Finish(Wire.VarIntUnsigned); }
            if (type == typeof(float)) { w.Write((float)value); return Finish(Wire.Fixed32); }
            if (type == typeof(double)) { w.Write((double)value); return Finish(Wire.Fixed64); }
            if (type == typeof(string)) { w.Write(Encoding.UTF8.GetBytes((string)value)); return Finish(Wire.String); }

            if (TryGetElementType(type, out Type? elementType) && elementType != null && value is IEnumerable enumerable)
            {
                object?[] items = enumerable.Cast<object?>().ToArray();
                w.Write7BitEncodedInt(items.Length);
                foreach (object? item in items)
                {
                    (Wire itemWire, byte[] itemBytes) = EncodeValue(item, elementType, options);
                    w.Write((byte)itemWire);
                    w.Write7BitEncodedInt(itemBytes.Length);
                    w.Write(itemBytes);
                }
                return Finish(Wire.Array);
            }

            // ネスト struct。宣言型が多相(abstract)なら "$type" を先頭に書き、実行時型で record を書く。
            if (IsPolymorphicBase(type))
            {
                Type runtime = value.GetType();
                WriteField(w, TypeFieldName, Wire.String, Encoding.UTF8.GetBytes(SchemaNameOf(type, runtime)));
                WriteRecord(w, value, CreateDefault(runtime), runtime, options);
            }
            else
            {
                WriteRecord(w, value, CreateDefault(type), type, options);
            }
            return Finish(Wire.Struct);

            (Wire, byte[]) Finish(Wire wire)
            {
                w.Flush();
                return (wire, ms.ToArray());
            }
        }

        // ===== deserialize(厳格・全 fail-loud) =====

        private object DeserializeCore(ReadOnlySpan<byte> bytes, Type type, object? target)
        {
            using var stream = new MemoryStream(bytes.ToArray());
            using var reader = new BinaryReader(stream, Encoding.UTF8);
            if (stream.Length < 6 || reader.ReadUInt32() != Magic)
            {
                throw new InvalidDataException("Invalid field-tagged stream.");
            }
            ushort version = reader.ReadUInt16();
            if (version != Version)
            {
                throw new InvalidDataException($"Unsupported field-tagged version: {version}(v{Version} のみ)");
            }

            // トップレベル多相: 先頭の "$type" で実行時型を解決してから読む。
            Type actual = type;
            HashSet<string>? seen = null;
            if (IsPolymorphicBase(type))
            {
                (string name, Wire wire, byte[] valueBytes) = ReadFieldStrict(reader, stream.Length);
                if (name != TypeFieldName || wire != Wire.String)
                {
                    throw new InvalidDataException($"{type.FullName}: 多相判別子 \"$type\" がありません。");
                }
                actual = ResolveSchemaType(type, Encoding.UTF8.GetString(valueBytes));
                seen = new HashSet<string>(StringComparer.Ordinal) { TypeFieldName };
            }

            object instance = (target != null && target.GetType() == actual ? target : CreateDefault(actual))
                ?? throw new InvalidOperationException($"Could not create {actual.FullName}.");
            ReadRecordInto(reader, stream.Length, instance, actual, seen);
            return instance;
        }

        /// <summary>1 フィールドを厳格に読む(長さ検証・不正 UTF-8 名拒否)。</summary>
        internal static (string Name, Wire Wire, byte[] Bytes) ReadFieldStrict(BinaryReader reader, long endPosition)
        {
            int nameLength = reader.Read7BitEncodedInt();
            if (nameLength < 0 || nameLength > endPosition - reader.BaseStream.Position)
            {
                throw new InvalidDataException($"フィールド名長が不正です: {nameLength}");
            }
            byte[] nameBytes = reader.ReadBytes(nameLength);
            if (nameBytes.Length != nameLength)
            {
                throw new InvalidDataException("ストリームが途中で切れています(フィールド名)。");
            }
            string name;
            try
            {
                name = new UTF8Encoding(encoderShouldEmitUTF8Identifier: false, throwOnInvalidBytes: true)
                    .GetString(nameBytes);
            }
            catch (DecoderFallbackException e)
            {
                throw new InvalidDataException("フィールド名が不正な UTF-8 です。", e);
            }

            var wire = (Wire)reader.ReadByte();
            int length = reader.Read7BitEncodedInt();
            if (length < 0 || length > endPosition - reader.BaseStream.Position)
            {
                throw new InvalidDataException($"フィールド '{name}' の値長が不正です: {length}");
            }
            byte[] valueBytes = reader.ReadBytes(length);
            if (valueBytes.Length != length)
            {
                throw new InvalidDataException($"ストリームが途中で切れています(フィールド '{name}')。");
            }
            return (name, wire, valueBytes);
        }

        private static void ReadRecordInto(
            BinaryReader reader, long endPosition, object target, Type declaredType, HashSet<string>? seen = null)
        {
            Member[] members = GetMembers(declaredType);
            seen ??= new HashSet<string>(StringComparer.Ordinal);
            while (reader.BaseStream.Position < endPosition)
            {
                (string name, Wire wire, byte[] valueBytes) = ReadFieldStrict(reader, endPosition);
                if (!seen.Add(name))
                {
                    throw new InvalidDataException($"{declaredType.FullName}: フィールド '{name}' が重複しています。");
                }

                Member? member = FindMember(members, name);
                if (member == null)
                {
                    // 未知フィールドは skip **かつ保持**(再保存で失わない = 前方互換の実体)。
                    UnknownFields.GetOrCreateValue(target).Fields.Add((name, (byte)wire, valueBytes));
                    continue;
                }
                // 既知プロパティの型不一致・setter 失敗も fail-loud(catch しない。互換不要方針)。
                member.Set(target, DecodeValue(wire, valueBytes, member.Type, member.Get(target)));
            }
        }

        private static Member? FindMember(Member[] members, string name)
        {
            // 名前 ordinal 昇順配列の二分探索。
            int lo = 0;
            int hi = members.Length - 1;
            while (lo <= hi)
            {
                int mid = (lo + hi) / 2;
                int cmp = string.CompareOrdinal(members[mid].Name, name);
                if (cmp == 0) { return members[mid]; }
                if (cmp < 0) { lo = mid + 1; } else { hi = mid - 1; }
            }
            return null;
        }

        private static object? DecodeValue(Wire wire, byte[] bytes, Type declaredType, object? current)
        {
            Type type = Nullable.GetUnderlyingType(declaredType) ?? declaredType;
            using var ms = new MemoryStream(bytes);
            using var r = new BinaryReader(ms, Encoding.UTF8);
            switch (wire)
            {
                case Wire.Null: return null;
                case Wire.Bool: return r.ReadBoolean();
                case Wire.VarIntSigned:
                {
                    long value = ReadZigZag(r);
                    return type.IsEnum ? Enum.ToObject(type, value) : Convert.ChangeType(value, type);
                }
                case Wire.VarIntUnsigned: return Convert.ChangeType(ReadVarULong(r), type);
                case Wire.Fixed32:
                {
                    float value = r.ReadSingle();
                    return type == typeof(double) ? (object)(double)value : value;
                }
                case Wire.Fixed64:
                {
                    double value = r.ReadDouble();
                    return type == typeof(float) ? (object)(float)value : value;
                }
                case Wire.String: return Encoding.UTF8.GetString(bytes);
                case Wire.AssetRef:
                {
                    if (bytes.Length != 16)
                    {
                        throw new InvalidDataException($"AssetRef は 16 バイト固定です(実際: {bytes.Length})。");
                    }
                    if (!IsAssetRef(type))
                    {
                        throw new InvalidDataException($"{type.FullName} は参照型ではありませんが AssetRef が来ました。");
                    }
                    var id = new AssetId(BitConverter.ToUInt64(bytes, 0), BitConverter.ToUInt64(bytes, 8));
                    return MakeAssetRef(type, id);
                }
                case Wire.Bytes:
                    if (type == typeof(byte[])) { return bytes; }
                    return Adapters.TryGetValue(type, out IFieldWireAdapter? adapter)
                        ? adapter.Decode(bytes)
                        : throw new InvalidDataException(
                            $"{type.FullName} の wire adapter が未登録です(RegisterAdapter が必要)。");
                case Wire.Array: return DecodeArray(r, bytes.Length, type);
                case Wire.Struct:
                {
                    Type actual = type;
                    HashSet<string>? seen = null;
                    if (IsPolymorphicBase(type))
                    {
                        (string name, Wire fieldWire, byte[] nameValue) = ReadFieldStrict(r, bytes.Length);
                        if (name != TypeFieldName || fieldWire != Wire.String)
                        {
                            throw new InvalidDataException($"{type.FullName}: 多相判別子 \"$type\" がありません。");
                        }
                        actual = ResolveSchemaType(type, Encoding.UTF8.GetString(nameValue));
                        seen = new HashSet<string>(StringComparer.Ordinal) { TypeFieldName };
                    }
                    object target = (current != null && current.GetType() == actual ? current : CreateDefault(actual))
                        ?? throw new InvalidOperationException($"Could not create {actual.FullName}.");
                    ReadRecordInto(r, bytes.Length, target, actual, seen);
                    return target;
                }
                default: throw new InvalidDataException($"Unknown wire type: {wire}");
            }
        }

        private static object DecodeArray(BinaryReader reader, long endPosition, Type declaredType)
        {
            TryGetElementType(declaredType, out Type? elementType);
            elementType ??= typeof(object);
            int count = reader.Read7BitEncodedInt();
            if (count < 0)
            {
                throw new InvalidDataException($"配列長が不正です: {count}");
            }
            var listType = typeof(List<>).MakeGenericType(elementType);
            var list = (IList)Activator.CreateInstance(listType)!;
            for (int i = 0; i < count; i++)
            {
                var itemWire = (Wire)reader.ReadByte();
                int itemLength = reader.Read7BitEncodedInt();
                if (itemLength < 0 || itemLength > endPosition - reader.BaseStream.Position)
                {
                    throw new InvalidDataException($"配列要素の値長が不正です: {itemLength}");
                }
                byte[] itemBytes = reader.ReadBytes(itemLength);
                if (itemBytes.Length != itemLength)
                {
                    throw new InvalidDataException("ストリームが途中で切れています(配列要素)。");
                }
                list.Add(DecodeValue(itemWire, itemBytes, elementType, null));
            }
            if (declaredType.IsArray)
            {
                Array array = Array.CreateInstance(elementType, list.Count);
                list.CopyTo(array, 0);
                return array;
            }
            return list;
        }

        // ===== 既定値差分(深い等値) =====

        private static bool DeepEquals(object? a, object? b, Type declaredType)
        {
            if (a == null) { return b == null; }
            if (b == null) { return false; }

            Type type = Nullable.GetUnderlyingType(declaredType) ?? declaredType;
            if (IsSimple(type))
            {
                return Equals(a, b);
            }
            if (TryGetElementType(type, out Type? elementType) && elementType != null)
            {
                object?[] ai = ((IEnumerable)a).Cast<object?>().ToArray();
                object?[] bi = ((IEnumerable)b).Cast<object?>().ToArray();
                if (ai.Length != bi.Length) { return false; }
                for (int i = 0; i < ai.Length; i++)
                {
                    if (!DeepEquals(ai[i], bi[i], elementType)) { return false; }
                }
                return true;
            }
            // 多相を含む一般の struct: 実行時型が違えば非等値。メンバ走査も実行時型(=wire に載る面)。
            if (a.GetType() != b.GetType()) { return false; }
            foreach (Member member in GetMembers(a.GetType()))
            {
                if (!DeepEquals(member.Get(a), member.Get(b), member.Type)) { return false; }
            }
            return true;
        }

        // ===== varint / zigzag =====

        internal static void WriteVarULong(BinaryWriter w, ulong v) => w.Write7BitEncodedInt64(unchecked((long)v));
        internal static ulong ReadVarULong(BinaryReader r) => unchecked((ulong)r.Read7BitEncodedInt64());
        internal static void WriteZigZag(BinaryWriter w, long v) => WriteVarULong(w, (ulong)((v << 1) ^ (v >> 63)));
        internal static long ReadZigZag(BinaryReader r) { ulong u = ReadVarULong(r); return (long)(u >> 1) ^ -(long)(u & 1); }

        // ===== 反射ヘルパ =====

        private static object? CreateDefault(Type type)
        {
            if (type.IsValueType) { return Activator.CreateInstance(type); }
            try { return Activator.CreateInstance(type); }
            catch { return null; }
        }

        private static bool IsSimple(Type type) =>
            type.IsEnum || type == typeof(bool) || type == typeof(string) || type == typeof(float)
            || type == typeof(double) || IsSignedIntegral(type) || IsUnsignedIntegral(type)
            || IsAssetRef(type)            // 参照は record struct の値等値
            || Adapters.ContainsKey(type); // adapter 型は Equals で比較(record/struct の値等値前提)

        private static bool IsSignedIntegral(Type type) =>
            type == typeof(sbyte) || type == typeof(short) || type == typeof(int) || type == typeof(long);

        private static bool IsUnsignedIntegral(Type type) =>
            type == typeof(byte) || type == typeof(ushort) || type == typeof(uint) || type == typeof(ulong);

        private static bool TryGetElementType(Type type, out Type? elementType)
        {
            if (type.IsArray)
            {
                elementType = type.GetElementType();
                return elementType != null;
            }
            if (type.IsGenericType && type.GetGenericTypeDefinition() == typeof(List<>))
            {
                elementType = type.GetGenericArguments()[0];
                return true;
            }
            elementType = null;
            return false;
        }
    }
}
