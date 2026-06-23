using System;
using System.Collections;
using System.Collections.Generic;
using System.IO;
using System.Linq;
using System.Reflection;
using System.Text;
using ZenEditor.Core.Assets;

namespace ZenEditor.Core.Serialization
{
    public sealed class TaggedBinarySerializerOptions
    {
        /// <summary>既定(baseline)と等しいフィールドを書かない(UE の CDO 差分相当)。</summary>
        public bool OmitDefaultValues { get; init; } = true;
    }

    /// <summary>
    /// UE エディタ流のタグ付きバイナリ直列化。
    /// - <b>型名を埋めない</b>:ルート型は呼び出し側が、ネスト型はフィールド宣言型が分かる(AQN 不使用=版/移動に強い・コンパクト)。
    /// - <b>名前テーブルで intern</b>:フィールド名は1回だけ書き、以降はインデックス参照。
    /// - <b>名前タグ + 長さプレフィックス</b>:未知フィールドは長さで skip、欠落はインスタンス既定のまま(スキーマ進化に強い)。
    /// - <b>既定値差分</b>:baseline(未指定なら型の new インスタンス=CDO)と等しいフィールドは書かない。
    /// - <b>varint / zigzag</b>:整数を詰める(8 バイト固定 widening をしない)。
    /// </summary>
    public sealed class TaggedBinarySerializer
    {
        private const uint Magic = 0x5342545Au; // 'ZTBS'
        private const ushort Version = 2;

        public byte[] Serialize<T>(T value, T? baseline = default, TaggedBinarySerializerOptions? options = null)
            where T : notnull =>
            SerializeCore(value, typeof(T), baseline, options);

        /// <summary>
        /// 実行時型(<c>value.GetType()</c>)で直列化する(IAsset 等を実型のまま書きたい時)。
        /// ジェネリック版とオーバーロード解決で衝突しないよう名前を分けている。
        /// </summary>
        public byte[] SerializeRuntime(object value, TaggedBinarySerializerOptions? options = null) =>
            SerializeCore(value, value.GetType(), baseline: null, options);

        public T Deserialize<T>(ReadOnlySpan<byte> bytes, T? target = default)
            where T : notnull =>
            (T)DeserializeCore(bytes, typeof(T), target);

        /// <summary>型を実行時に指定して復元する(ヘッダの型 ID から逆引きした Type で読みたい時)。</summary>
        public object DeserializeRuntime(ReadOnlySpan<byte> bytes, Type type, object? target = null) =>
            DeserializeCore(bytes, type, target);

        private byte[] SerializeCore(object value, Type declaredType, object? baseline, TaggedBinarySerializerOptions? options)
        {
            options ??= new TaggedBinarySerializerOptions();
            baseline ??= CreateDefault(declaredType);

            var names = new NameTable();
            using var body = new MemoryStream();
            using (var bodyWriter = new BinaryWriter(body, Encoding.UTF8, leaveOpen: true))
            {
                WriteObject(bodyWriter, value, baseline, declaredType, names, options);
            }

            using var stream = new MemoryStream();
            using var writer = new BinaryWriter(stream, Encoding.UTF8);
            writer.Write(Magic);
            writer.Write(Version);
            names.Write(writer);
            writer.Write(body.ToArray()); // 名前テーブルの直後に本体(残り全部)
            writer.Flush();
            return stream.ToArray();
        }

        private object DeserializeCore(ReadOnlySpan<byte> bytes, Type type, object? target)
        {
            using var stream = new MemoryStream(bytes.ToArray());
            using var reader = new BinaryReader(stream, Encoding.UTF8);
            if (reader.ReadUInt32() != Magic)
            {
                throw new InvalidDataException("Invalid tagged binary stream.");
            }
            ushort version = reader.ReadUInt16();
            if (version != Version)
            {
                throw new NotSupportedException($"Unsupported tagged binary version: {version}");
            }

            string[] names = NameTable.Read(reader);
            object instance = target ?? CreateDefault(type)
                ?? throw new InvalidOperationException($"Could not create {type.FullName}.");
            ReadObjectInto(reader, instance, type, names);
            return instance;
        }

        // ===== 書き込み =====

        private static void WriteObject(
            BinaryWriter writer, object value, object? baseline, Type declaredType,
            NameTable names, TaggedBinarySerializerOptions options)
        {
            var written = new List<(int NameIndex, byte[] Value)>();
            foreach (SerializableMember member in GetMembers(declaredType))
            {
                object? current = member.Get(value);
                object? baseValue = baseline != null && member.CanReadFrom(baseline.GetType())
                    ? member.Get(baseline)
                    : CreateDefault(member.Type);

                if (options.OmitDefaultValues && DeepEquals(current, baseValue, member.Type))
                {
                    continue;
                }
                written.Add((names.Intern(member.Name), WriteValueToBytes(current, baseValue, member.Type, names, options)));
            }

            writer.Write7BitEncodedInt(written.Count);
            foreach ((int nameIndex, byte[] valueBytes) in written)
            {
                writer.Write7BitEncodedInt(nameIndex);
                writer.Write7BitEncodedInt(valueBytes.Length); // 未知フィールドはこの長さで skip できる
                writer.Write(valueBytes);
            }
        }

        private static byte[] WriteValueToBytes(
            object? value, object? baseline, Type declaredType, NameTable names, TaggedBinarySerializerOptions options)
        {
            using var ms = new MemoryStream();
            using (var w = new BinaryWriter(ms, Encoding.UTF8, leaveOpen: true))
            {
                WriteValue(w, value, baseline, declaredType, names, options);
            }
            return ms.ToArray();
        }

        private static void WriteValue(
            BinaryWriter w, object? value, object? baseline, Type declaredType,
            NameTable names, TaggedBinarySerializerOptions options)
        {
            Type type = Nullable.GetUnderlyingType(declaredType) ?? declaredType;
            if (value == null) { w.Write((byte)Kind.Null); return; }
            if (type == typeof(bool)) { w.Write((byte)Kind.Bool); w.Write((bool)value); return; }
            if (IsSignedIntegral(type)) { w.Write((byte)Kind.Int); WriteZigZag(w, Convert.ToInt64(value)); return; }
            if (IsUnsignedIntegral(type)) { w.Write((byte)Kind.UInt); WriteVarULong(w, Convert.ToUInt64(value)); return; }
            if (type == typeof(float)) { w.Write((byte)Kind.Single); w.Write((float)value); return; }
            if (type == typeof(double)) { w.Write((byte)Kind.Double); w.Write((double)value); return; }
            if (type == typeof(string)) { w.Write((byte)Kind.String); w.Write((string)value); return; }
            if (type.IsEnum) { w.Write((byte)Kind.Enum); WriteZigZag(w, Convert.ToInt64(value)); return; }

            if (TryGetElementType(type, out Type? elementType) && elementType != null && value is IEnumerable enumerable)
            {
                w.Write((byte)Kind.Array);
                object?[] items = enumerable.Cast<object?>().ToArray();
                w.Write7BitEncodedInt(items.Length);
                foreach (object? item in items)
                {
                    WriteValue(w, item, null, elementType, names, options);
                }
                return;
            }

            // ネストオブジェクト:型名は書かない(読み側はフィールド宣言型で復元)。
            w.Write((byte)Kind.Object);
            WriteObject(w, value, baseline ?? CreateDefault(type), type, names, options);
        }

        // ===== 読み込み =====

        private static void ReadObjectInto(BinaryReader reader, object target, Type declaredType, string[] names)
        {
            IReadOnlyList<SerializableMember> members = GetMembers(declaredType);
            int fieldCount = reader.Read7BitEncodedInt();
            for (int i = 0; i < fieldCount; i++)
            {
                int nameIndex = reader.Read7BitEncodedInt();
                int length = reader.Read7BitEncodedInt();
                byte[] valueBytes = reader.ReadBytes(length);

                string? name = (uint)nameIndex < (uint)names.Length ? names[nameIndex] : null;
                SerializableMember? member = name != null ? members.FirstOrDefault(m => m.Name == name) : null;
                if (member == null)
                {
                    continue; // 未知フィールドは読み飛ばす(skip)
                }

                try
                {
                    using var vms = new MemoryStream(valueBytes);
                    using var vr = new BinaryReader(vms, Encoding.UTF8);
                    member.Set(target, ReadValue(vr, member.Type, member.Get(target), names));
                }
                catch
                {
                    // 型が変わった等で読めないフィールドは既定値のまま。
                }
            }
        }

        private static object? ReadValue(BinaryReader reader, Type declaredType, object? current, string[] names)
        {
            Type type = Nullable.GetUnderlyingType(declaredType) ?? declaredType;
            var kind = (Kind)reader.ReadByte();
            return kind switch
            {
                Kind.Null => null,
                Kind.Bool => reader.ReadBoolean(),
                Kind.Int => Convert.ChangeType(ReadZigZag(reader), type),
                Kind.UInt => Convert.ChangeType(ReadVarULong(reader), type),
                Kind.Single => type == typeof(double) ? (object)(double)reader.ReadSingle() : reader.ReadSingle(),
                Kind.Double => type == typeof(float) ? (object)(float)reader.ReadDouble() : reader.ReadDouble(),
                Kind.String => reader.ReadString(),
                Kind.Enum => Enum.ToObject(type, ReadZigZag(reader)),
                Kind.Array => ReadArray(reader, type, names),
                Kind.Object => ReadObjectValue(reader, type, current, names),
                _ => throw new InvalidDataException($"Unknown tagged value kind: {kind}"),
            };
        }

        private static object ReadArray(BinaryReader reader, Type declaredType, string[] names)
        {
            TryGetElementType(declaredType, out Type? elementType);
            elementType ??= typeof(object);
            int count = reader.Read7BitEncodedInt();
            var listType = typeof(List<>).MakeGenericType(elementType);
            var list = (IList)Activator.CreateInstance(listType)!;
            for (int i = 0; i < count; i++)
            {
                list.Add(ReadValue(reader, elementType, null, names));
            }
            if (declaredType.IsArray)
            {
                Array array = Array.CreateInstance(elementType, list.Count);
                list.CopyTo(array, 0);
                return array;
            }
            return list;
        }

        private static object ReadObjectValue(BinaryReader reader, Type declaredType, object? current, string[] names)
        {
            object target = current ?? CreateDefault(declaredType)
                ?? throw new InvalidOperationException($"Could not create {declaredType.FullName}.");
            ReadObjectInto(reader, target, declaredType, names);
            return target;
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
            foreach (SerializableMember member in GetMembers(type))
            {
                if (!DeepEquals(member.Get(a), member.Get(b), member.Type)) { return false; }
            }
            return true;
        }

        // ===== 名前テーブル(intern) =====

        private sealed class NameTable
        {
            private readonly Dictionary<string, int> _index = new(StringComparer.Ordinal);
            private readonly List<string> _names = new();

            public int Intern(string name)
            {
                if (_index.TryGetValue(name, out int existing)) { return existing; }
                int id = _names.Count;
                _names.Add(name);
                _index[name] = id;
                return id;
            }

            public void Write(BinaryWriter writer)
            {
                writer.Write7BitEncodedInt(_names.Count);
                foreach (string name in _names) { writer.Write(name); }
            }

            public static string[] Read(BinaryReader reader)
            {
                int count = reader.Read7BitEncodedInt();
                var names = new string[count];
                for (int i = 0; i < count; i++) { names[i] = reader.ReadString(); }
                return names;
            }
        }

        // ===== varint / zigzag =====

        private static void WriteVarULong(BinaryWriter w, ulong v) => w.Write7BitEncodedInt64(unchecked((long)v));
        private static ulong ReadVarULong(BinaryReader r) => unchecked((ulong)r.Read7BitEncodedInt64());
        private static void WriteZigZag(BinaryWriter w, long v) => WriteVarULong(w, (ulong)((v << 1) ^ (v >> 63)));
        private static long ReadZigZag(BinaryReader r) { ulong u = ReadVarULong(r); return (long)(u >> 1) ^ -(long)(u & 1); }

        // ===== 反射ヘルパ =====

        private static IReadOnlyList<SerializableMember> GetMembers(Type type) =>
            type.GetProperties(BindingFlags.Public | BindingFlags.Instance)
                .Where(p => p.CanRead && p.CanWrite && !IsBulk(p))
                .Select(p => new SerializableMember(
                    p.Name,
                    p.PropertyType,
                    p.DeclaringType ?? type,
                    obj => p.GetValue(obj),
                    (obj, value) => p.SetValue(obj, value)))
                .ToArray();

        // bulk(AssetBulkData)は常に別経路で保存するので payload からは外す。
        // 永続化の関心は UI 表示([Browsable])とは独立(Browsable では分岐しない)。
        private static bool IsBulk(PropertyInfo member) =>
            typeof(AssetBulkData).IsAssignableFrom(member.PropertyType);

        private static object? CreateDefault(Type type)
        {
            if (type.IsValueType) { return Activator.CreateInstance(type); }
            try { return Activator.CreateInstance(type); }
            catch { return null; }
        }

        private static bool IsSimple(Type type) =>
            type.IsEnum || type == typeof(bool) || type == typeof(string) || type == typeof(float) ||
            type == typeof(double) || IsSignedIntegral(type) || IsUnsignedIntegral(type);

        private static bool IsSignedIntegral(Type type) =>
            type == typeof(sbyte) || type == typeof(short) || type == typeof(int) || type == typeof(long);

        private static bool IsUnsignedIntegral(Type type) =>
            type == typeof(byte) || type == typeof(ushort) || type == typeof(uint) || type == typeof(ulong);

        private static bool TryGetElementType(Type type, out Type? elementType)
        {
            elementType = null;
            if (type == typeof(string)) { return false; }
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
            return false;
        }

        private enum Kind : byte
        {
            Null = 0,
            Bool = 1,
            Int = 2,
            UInt = 3,
            Single = 4,
            Double = 5,
            String = 6,
            Enum = 7,
            Object = 8,
            Array = 9,
        }

        private sealed record SerializableMember(
            string Name,
            Type Type,
            Type DeclaringType,
            Func<object, object?> Get,
            Action<object, object?> Set)
        {
            public bool CanReadFrom(Type type) => DeclaringType.IsAssignableFrom(type);
        }
    }
}
