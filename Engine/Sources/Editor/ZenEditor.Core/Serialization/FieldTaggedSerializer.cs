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
    /// FieldId タグ付きバイナリ直列化(AssetSystemV2 §4 Source Payload codec。TaggedBinarySerializer の後継)。
    ///
    /// v1(プロパティ名キー)からの本質的な差分:
    /// - **wire キーは [ZField(N)] の永続 FieldId**(名前テーブル廃止)。rename が破壊的変更でなくなる。
    /// - **未知フィールドは skip かつ保持**: 古いスキーマで読んで再保存しても新スキーマのフィールドを
    ///   落とさない(前方互換。保持は ConditionalWeakTable で型を汚さない)。
    /// - **決定的**: フィールドは FieldId 昇順で直列化(同一入力 → 同一バイト列。payloadHash の前提)。
    ///
    /// wire 形式:
    ///   stream := magic(u32) version(u16) record
    ///   record := field*(FieldId 昇順・終端はバイト列の末尾)
    ///   field  := [fieldId: varint] [wireType: u8] [length: varint] [value bytes]
    /// 全フィールドが長さ前置なので、未知フィールドは wireType を解釈せずに保持/skip できる。
    /// ネスト Struct の value は record(再帰)。型名・プロパティ名は wire に存在しない。
    /// </summary>
    public sealed class FieldTaggedSerializer
    {
        private const uint Magic = 0x5346545Au; // 'ZTFS'
        private const ushort Version = 1;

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

        private enum Wire : byte
        {
            Null = 0,
            Bool = 1,
            VarIntSigned = 2,   // zigzag(符号付き整数・enum)
            VarIntUnsigned = 3,
            Fixed32 = 4,        // float
            Fixed64 = 5,        // double
            String = 6,         // UTF-8(長さは field length が兼ねる)
            Struct = 7,         // ネスト record
            Array = 8,          // [count: varint] { [wireType u8][length varint][bytes] }*
            Bytes = 9,          // adapter 符号化の不透明バイト列(AssetId・数学型等の外部型)
        }

        // ===== 外部型 adapter(SmSchema の foreign type aliasing 相当) =====

        /// <summary>
        /// [ZField] を付けられない外部型(AssetId・数学型・SDK 型)の wire 符号化。
        /// Encode は**決定的**であること(同値 → 同一バイト列)。登録は起動時(スレッド安全)。
        /// </summary>
        public interface IFieldWireAdapter
        {
            Type Type { get; }
            byte[] Encode(object value);
            object Decode(byte[] bytes);
        }

        private static readonly ConcurrentDictionary<Type, IFieldWireAdapter> Adapters = new();

        public static void RegisterAdapter(IFieldWireAdapter adapter) => Adapters[adapter.Type] = adapter;

        static FieldTaggedSerializer()
        {
            RegisterAdapter(new AssetIdWireAdapter());
        }

        private sealed class AssetIdWireAdapter : IFieldWireAdapter
        {
            public Type Type => typeof(AssetId);

            public byte[] Encode(object value)
            {
                var id = (AssetId)value;
                var bytes = new byte[16];
                BitConverter.TryWriteBytes(bytes.AsSpan(0, 8), id.Low);
                BitConverter.TryWriteBytes(bytes.AsSpan(8, 8), id.High);
                return bytes;
            }

            public object Decode(byte[] bytes) =>
                new AssetId(BitConverter.ToUInt64(bytes, 0), BitConverter.ToUInt64(bytes, 8));
        }

        // ===== 未知フィールドの保持(型を汚さないサイドテーブル) =====

        private sealed class UnknownFieldBag
        {
            public readonly List<(int FieldId, byte Wire, byte[] Bytes)> Fields = new();
        }

        private static readonly ConditionalWeakTable<object, UnknownFieldBag> UnknownFields = new();

        /// <summary>保持中の未知フィールド数(テスト/診断用)。</summary>
        public static int UnknownFieldCount(object instance) =>
            UnknownFields.TryGetValue(instance, out UnknownFieldBag? bag) ? bag.Fields.Count : 0;

        // ===== スキーマ(型 → FieldId 順のメンバ表。[ZField] 必須・重複検証) =====
        // internal: AssetDependencyVisitor が同じメンバ規約(=wire に載る面)で参照を列挙するために共有する。

        internal sealed record Member(int FieldId, string Name, Type Type,
            Func<object, object?> Get, Action<object, object?> Set);

        private static readonly ConcurrentDictionary<Type, Member[]> MemberCache = new();

        internal static Member[] GetMembers(Type type) => MemberCache.GetOrAdd(type, static t =>
        {
            var members = new List<Member>();
            foreach (PropertyInfo property in t.GetProperties(BindingFlags.Public | BindingFlags.Instance))
            {
                if (!property.CanRead || !property.CanWrite || IsBulk(property))
                {
                    continue;
                }
                var field = property.GetCustomAttribute<ZFieldAttribute>();
                if (field == null)
                {
                    // FieldId 必須(AssetSystemV2 §3)。名前 fallback を許すと rename 耐性が静かに壊れる。
                    throw new InvalidOperationException(
                        $"{t.FullName}.{property.Name} に [ZField(n)] がありません。" +
                        "直列化対象の public プロパティには永続 FieldId が必須です。");
                }
                members.Add(new Member(field.Id, property.Name, property.PropertyType,
                    property.GetValue, (obj, v) => property.SetValue(obj, v)));
            }

            var duplicate = members.GroupBy(m => m.FieldId).FirstOrDefault(g => g.Count() > 1);
            if (duplicate != null)
            {
                throw new InvalidOperationException(
                    $"{t.FullName} で FieldId {duplicate.Key} が重複しています: " +
                    string.Join(", ", duplicate.Select(m => m.Name)));
            }
            return members.OrderBy(m => m.FieldId).ToArray(); // 決定性: 常に FieldId 昇順
        });

        // bulk(AssetBulkData)は常に別経路で保存するので payload からは外す(v1 と同じ規約)。
        private static bool IsBulk(PropertyInfo member) =>
            typeof(AssetBulkData).IsAssignableFrom(member.PropertyType);

        // ===== serialize =====

        private byte[] SerializeCore(
            object value, Type declaredType, object? baseline, FieldTaggedSerializerOptions? options)
        {
            options ??= new FieldTaggedSerializerOptions();
            baseline ??= CreateDefault(declaredType);

            using var stream = new MemoryStream();
            using var writer = new BinaryWriter(stream, Encoding.UTF8);
            writer.Write(Magic);
            writer.Write(Version);
            WriteRecord(writer, value, baseline, declaredType, options);
            writer.Flush();
            return stream.ToArray();
        }

        private static void WriteRecord(
            BinaryWriter writer, object value, object? baseline, Type declaredType,
            FieldTaggedSerializerOptions options)
        {
            // 既知フィールド(FieldId 昇順)+ 保持中の未知フィールドを ID でマージして書く。
            // 既知と未知の ID が衝突した場合は既知が勝つ(tombstone 違反データへの安全側)。
            var known = new List<(int FieldId, byte Wire, byte[] Bytes)>();
            foreach (Member member in GetMembers(declaredType))
            {
                object? current = member.Get(value);
                object? baseValue = baseline != null ? member.Get(baseline) : CreateDefault(member.Type);
                if (options.OmitDefaultValues && DeepEquals(current, baseValue, member.Type))
                {
                    continue;
                }
                (Wire wire, byte[] bytes) = EncodeValue(current, baseValue, member.Type, options);
                known.Add((member.FieldId, (byte)wire, bytes));
            }

            IEnumerable<(int FieldId, byte Wire, byte[] Bytes)> merged = known;
            if (UnknownFields.TryGetValue(value, out UnknownFieldBag? bag) && bag.Fields.Count > 0)
            {
                var knownIds = known.Select(f => f.FieldId).ToHashSet();
                merged = known.Concat(bag.Fields.Where(f => !knownIds.Contains(f.FieldId)));
            }

            foreach ((int fieldId, byte wire, byte[] bytes) in merged.OrderBy(f => f.FieldId))
            {
                writer.Write7BitEncodedInt(fieldId);
                writer.Write(wire);
                writer.Write7BitEncodedInt(bytes.Length);
                writer.Write(bytes);
            }
        }

        private static (Wire Wire, byte[] Bytes) EncodeValue(
            object? value, object? baseline, Type declaredType, FieldTaggedSerializerOptions options)
        {
            using var ms = new MemoryStream();
            using var w = new BinaryWriter(ms, Encoding.UTF8, leaveOpen: true);

            Type type = Nullable.GetUnderlyingType(declaredType) ?? declaredType;
            if (value == null) { return (Wire.Null, Array.Empty<byte>()); }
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
                    (Wire itemWire, byte[] itemBytes) = EncodeValue(item, null, elementType, options);
                    w.Write((byte)itemWire);
                    w.Write7BitEncodedInt(itemBytes.Length);
                    w.Write(itemBytes);
                }
                return Finish(Wire.Array);
            }

            // ネスト struct: 型名は書かない(読み側はフィールド宣言型で復元。v1 と同じ意味論)。
            WriteRecord(w, value, CreateDefault(type), type, options);
            return Finish(Wire.Struct);

            (Wire, byte[]) Finish(Wire wire)
            {
                w.Flush();
                return (wire, ms.ToArray());
            }
        }

        // ===== deserialize =====

        private object DeserializeCore(ReadOnlySpan<byte> bytes, Type type, object? target)
        {
            using var stream = new MemoryStream(bytes.ToArray());
            using var reader = new BinaryReader(stream, Encoding.UTF8);
            if (reader.ReadUInt32() != Magic)
            {
                throw new InvalidDataException("Invalid field-tagged stream.");
            }
            ushort version = reader.ReadUInt16();
            if (version != Version)
            {
                throw new NotSupportedException($"Unsupported field-tagged version: {version}");
            }

            object instance = target ?? CreateDefault(type)
                ?? throw new InvalidOperationException($"Could not create {type.FullName}.");
            ReadRecordInto(reader, stream.Length, instance, type);
            return instance;
        }

        private static void ReadRecordInto(BinaryReader reader, long endPosition, object target, Type declaredType)
        {
            Member[] members = GetMembers(declaredType);
            while (reader.BaseStream.Position < endPosition)
            {
                int fieldId = reader.Read7BitEncodedInt();
                byte wire = reader.ReadByte();
                int length = reader.Read7BitEncodedInt();
                byte[] valueBytes = reader.ReadBytes(length);

                Member? member = FindMember(members, fieldId);
                if (member == null)
                {
                    // 未知フィールドは skip **かつ保持**(再保存で失わない = 前方互換の実体)。
                    UnknownFields.GetOrCreateValue(target).Fields.Add((fieldId, wire, valueBytes));
                    continue;
                }
                try
                {
                    member.Set(target, DecodeValue((Wire)wire, valueBytes, member.Type, member.Get(target)));
                }
                catch
                {
                    // 型が変わった等で読めないフィールドは既定値のまま(v1 と同じ寛容さ)。
                }
            }
        }

        private static Member? FindMember(Member[] members, int fieldId)
        {
            // FieldId 昇順配列の二分探索(型あたり数個〜数十個なので線形でもよいが、規約を活かす)。
            int lo = 0;
            int hi = members.Length - 1;
            while (lo <= hi)
            {
                int mid = (lo + hi) / 2;
                if (members[mid].FieldId == fieldId) { return members[mid]; }
                if (members[mid].FieldId < fieldId) { lo = mid + 1; } else { hi = mid - 1; }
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
                case Wire.Bytes:
                    if (type == typeof(byte[])) { return bytes; }
                    return Adapters.TryGetValue(type, out IFieldWireAdapter? adapter)
                        ? adapter.Decode(bytes)
                        : throw new InvalidDataException(
                            $"{type.FullName} の wire adapter が未登録です(RegisterAdapter が必要)。");
                case Wire.Array: return DecodeArray(r, type);
                case Wire.Struct:
                {
                    object target = current ?? CreateDefault(type)
                        ?? throw new InvalidOperationException($"Could not create {type.FullName}.");
                    ReadRecordInto(r, bytes.Length, target, type);
                    return target;
                }
                default: throw new InvalidDataException($"Unknown wire type: {wire}");
            }
        }

        private static object DecodeArray(BinaryReader reader, Type declaredType)
        {
            TryGetElementType(declaredType, out Type? elementType);
            elementType ??= typeof(object);
            int count = reader.Read7BitEncodedInt();
            var listType = typeof(List<>).MakeGenericType(elementType);
            var list = (IList)Activator.CreateInstance(listType)!;
            for (int i = 0; i < count; i++)
            {
                var itemWire = (Wire)reader.ReadByte();
                int itemLength = reader.Read7BitEncodedInt();
                byte[] itemBytes = reader.ReadBytes(itemLength);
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

        // ===== 既定値差分(深い等値。v1 と同じ意味論) =====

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
            foreach (Member member in GetMembers(type))
            {
                if (!DeepEquals(member.Get(a), member.Get(b), member.Type)) { return false; }
            }
            return true;
        }

        // ===== varint / zigzag =====

        private static void WriteVarULong(BinaryWriter w, ulong v) => w.Write7BitEncodedInt64(unchecked((long)v));
        private static ulong ReadVarULong(BinaryReader r) => unchecked((ulong)r.Read7BitEncodedInt64());
        private static void WriteZigZag(BinaryWriter w, long v) => WriteVarULong(w, (ulong)((v << 1) ^ (v >> 63)));
        private static long ReadZigZag(BinaryReader r) { ulong u = ReadVarULong(r); return (long)(u >> 1) ^ -(long)(u & 1); }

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
