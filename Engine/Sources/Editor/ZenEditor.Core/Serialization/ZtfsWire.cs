using System;
using System.Buffers;
using System.Buffers.Binary;
using System.IO;
using System.Text;

namespace ZenEditor.Core.Serialization
{
    /// <summary>
    /// ZTFS v2 の wire 種別。C++ 側 <c>FieldTaggedReader.h</c> の <c>FieldWireType</c> と一致(ビット契約)。
    /// </summary>
    internal enum ZtfsWire : byte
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
        AssetRef = 10,      // アセット参照(16B = Low u64 + High u64 LE)。AssetId / AssetId&lt;T&gt;

        // ===== first-class 数学型(v2 追加タグ。旧リーダーはフィールドレベルで length skip する)=====
        Float2 = 11,        // 8B  = f32 x, y(LE)。Vector2
        Float3 = 12,        // 12B = f32 x, y, z。Vector3
        Float4 = 13,        // 16B = f32 ×4。Vector4(x,y,z,w)/ Quaternion(x,y,z,w)/ LinearColor(r,g,b,a)
        Color32 = 14,       // 4B  = u8 r, g, b, a。Color(LDR)
        Guid = 15,          // 16B = RFC 4122(big-endian)。System.Guid の正準表現(旧: Wire.Bytes 特例)
        // オブジェクト参照(Entity / コンポーネント)。16B = entityId u64 + componentId u64。**ランタイムへ渡すとき専用**
        // (同期 / cook。保存形式では identity の文字列 = Wire.String)。受け側が id を実行時ハンドルへ変換する。
        ObjectRef = 16,
    }

    /// <summary>
    /// ZTFS の書き出し先(<see cref="IBufferWriter{T}"/>)。バッファは ArrayPool から借りて伸ばし、Dispose で返す。
    /// 数値はすべて little-endian(旧 BinaryWriter と同じバイト列)。
    ///
    /// 長さ前置の値は「長さ 1 バイトを仮置き → 値を直接書く → 確定時に長さを書く」で書く
    /// (<see cref="BeginLengthPrefixed"/> / <see cref="EndLengthPrefixed"/>)。値ごとの一時バッファは作らない。
    /// 長さが 128 以上で varint が 2 バイト以上になるときだけ、値の部分を後ろへずらす(varint は常に最短形 = 決定的)。
    /// </summary>
    internal sealed class ZtfsWriter : IBufferWriter<byte>, IDisposable
    {
        private byte[] _buffer;
        private int _length;

        public ZtfsWriter(int initialCapacity = 256)
        {
            _buffer = ArrayPool<byte>.Shared.Rent(Math.Max(initialCapacity, 16));
        }

        public int Length => _length;

        public ReadOnlySpan<byte> WrittenSpan => _buffer.AsSpan(0, _length);

        public byte[] ToArray() => WrittenSpan.ToArray();

        /// <summary>書いた末尾を <paramref name="length"/> まで巻き戻す(書きかけの値の取り消し)。</summary>
        public void Truncate(int length)
        {
            if ((uint)length > (uint)_length)
            {
                throw new ArgumentOutOfRangeException(nameof(length));
            }
            _length = length;
        }

        /// <summary>書き済みの 1 バイトを書き換える(仮置きした wire 種別の確定)。</summary>
        public void PatchByte(int position, byte value)
        {
            if ((uint)position >= (uint)_length)
            {
                throw new ArgumentOutOfRangeException(nameof(position));
            }
            _buffer[position] = value;
        }

        public void Dispose()
        {
            byte[] buffer = _buffer;
            _buffer = Array.Empty<byte>();
            _length = 0;
            if (buffer.Length > 0)
            {
                ArrayPool<byte>.Shared.Return(buffer);
            }
        }

        // ===== IBufferWriter<byte> =====

        public void Advance(int count)
        {
            if (count < 0 || _length + count > _buffer.Length)
            {
                throw new ArgumentOutOfRangeException(nameof(count));
            }
            _length += count;
        }

        public Memory<byte> GetMemory(int sizeHint = 0)
        {
            EnsureFree(Math.Max(sizeHint, 1));
            return _buffer.AsMemory(_length);
        }

        public Span<byte> GetSpan(int sizeHint = 0)
        {
            EnsureFree(Math.Max(sizeHint, 1));
            return _buffer.AsSpan(_length);
        }

        // ===== プリミティブ =====

        public void WriteByte(byte value)
        {
            EnsureFree(1);
            _buffer[_length++] = value;
        }

        public void WriteBytes(ReadOnlySpan<byte> bytes)
        {
            EnsureFree(bytes.Length);
            bytes.CopyTo(_buffer.AsSpan(_length));
            _length += bytes.Length;
        }

        public void WriteBool(bool value) => WriteByte(value ? (byte)1 : (byte)0);

        public void WriteUInt16(ushort value)
        {
            BinaryPrimitives.WriteUInt16LittleEndian(GetSpan(2), value);
            _length += 2;
        }

        public void WriteUInt32(uint value)
        {
            BinaryPrimitives.WriteUInt32LittleEndian(GetSpan(4), value);
            _length += 4;
        }

        public void WriteUInt64(ulong value)
        {
            BinaryPrimitives.WriteUInt64LittleEndian(GetSpan(8), value);
            _length += 8;
        }

        public void WriteSingle(float value)
        {
            BinaryPrimitives.WriteSingleLittleEndian(GetSpan(4), value);
            _length += 4;
        }

        public void WriteDouble(double value)
        {
            BinaryPrimitives.WriteDoubleLittleEndian(GetSpan(8), value);
            _length += 8;
        }

        /// <summary>LEB128(7bit ずつ・最短形)。</summary>
        public void WriteVarULong(ulong value)
        {
            Span<byte> span = GetSpan(10);
            int i = 0;
            while (value >= 0x80)
            {
                span[i++] = (byte)(value | 0x80);
                value >>= 7;
            }
            span[i++] = (byte)value;
            _length += i;
        }

        /// <summary>文字列を UTF-8 で書く(長さは書かない)。</summary>
        public void WriteUtf8(string value)
        {
            int count = Encoding.UTF8.GetByteCount(value);
            Encoding.UTF8.GetBytes(value, GetSpan(count));
            _length += count;
        }

        // ===== 長さ前置の区間 =====

        /// <summary>長さ varint の 1 バイトを仮置きし、区間の開始位置を返す。</summary>
        public int BeginLengthPrefixed()
        {
            WriteByte(0);
            return _length - 1;
        }

        /// <summary>仮置きした位置に区間の長さを書く(2 バイト以上要るときは値をずらす)。</summary>
        public void EndLengthPrefixed(int lengthPosition)
        {
            int valueStart = lengthPosition + 1;
            int valueLength = _length - valueStart;
            int prefixSize = VarUIntSize((uint)valueLength);
            if (prefixSize > 1)
            {
                EnsureFree(prefixSize - 1);
                _buffer.AsSpan(valueStart, valueLength).CopyTo(_buffer.AsSpan(lengthPosition + prefixSize));
                _length += prefixSize - 1;
            }
            uint v = (uint)valueLength;
            int i = lengthPosition;
            while (v >= 0x80)
            {
                _buffer[i++] = (byte)(v | 0x80);
                v >>= 7;
            }
            _buffer[i] = (byte)v;
        }

        private static int VarUIntSize(uint value)
        {
            int size = 1;
            while (value >= 0x80)
            {
                value >>= 7;
                size++;
            }
            return size;
        }

        private void EnsureFree(int count)
        {
            if (_buffer.Length - _length >= count)
            {
                return;
            }
            int required = checked(_length + count);
            byte[] grown = ArrayPool<byte>.Shared.Rent(Math.Max(required, _buffer.Length * 2));
            _buffer.AsSpan(0, _length).CopyTo(grown);
            if (_buffer.Length > 0)
            {
                ArrayPool<byte>.Shared.Return(_buffer);
            }
            _buffer = grown;
        }
    }

    /// <summary>
    /// ZTFS の読み取り(<see cref="ReadOnlySpan{T}"/> 上を前へ進むだけ。コピーしない)。
    /// 入れ子の Struct / Array は値の区間をそのまま新しい reader に渡す(区間の末尾 = record の末尾)。
    /// 足りない・壊れた入力はすべて <see cref="InvalidDataException"/>。
    /// </summary>
    internal ref struct ZtfsReader
    {
        private readonly ReadOnlySpan<byte> _data;
        private int _position;

        public ZtfsReader(ReadOnlySpan<byte> data)
        {
            _data = data;
            _position = 0;
        }

        public readonly bool End => _position >= _data.Length;

        public readonly int Remaining => _data.Length - _position;

        public ReadOnlySpan<byte> ReadBytes(int count)
        {
            if (count < 0 || count > Remaining)
            {
                throw new InvalidDataException("ストリームが途中で切れています。");
            }
            ReadOnlySpan<byte> bytes = _data.Slice(_position, count);
            _position += count;
            return bytes;
        }

        public byte ReadByte() => ReadBytes(1)[0];

        public bool ReadBool() => ReadByte() != 0;

        public ushort ReadUInt16() => BinaryPrimitives.ReadUInt16LittleEndian(ReadBytes(2));

        public uint ReadUInt32() => BinaryPrimitives.ReadUInt32LittleEndian(ReadBytes(4));

        public ulong ReadUInt64() => BinaryPrimitives.ReadUInt64LittleEndian(ReadBytes(8));

        public float ReadSingle() => BinaryPrimitives.ReadSingleLittleEndian(ReadBytes(4));

        public double ReadDouble() => BinaryPrimitives.ReadDoubleLittleEndian(ReadBytes(8));

        /// <summary>LEB128 の u64(最大 10 バイト。10 バイト目は 1 bit だけ有効)。</summary>
        public ulong ReadVarULong()
        {
            ulong result = 0;
            for (int shift = 0; shift < 63; shift += 7)
            {
                byte b = ReadByte();
                result |= (ulong)(b & 0x7F) << shift;
                if (b < 0x80)
                {
                    return result;
                }
            }
            byte last = ReadByte();
            if (last > 1)
            {
                throw new InvalidDataException("varint(64bit)が長すぎます。");
            }
            return result | ((ulong)last << 63);
        }

        /// <summary>LEB128 の 32bit 値(長さ・個数。最大 5 バイト)。int に収まらない値は負になる(呼び出し側が検証)。</summary>
        public int ReadVarInt32()
        {
            uint result = 0;
            for (int shift = 0; shift < 28; shift += 7)
            {
                byte b = ReadByte();
                result |= (uint)(b & 0x7F) << shift;
                if (b < 0x80)
                {
                    return (int)result;
                }
            }
            byte last = ReadByte();
            if (last > 0x0F)
            {
                throw new InvalidDataException("varint(32bit)が長すぎます。");
            }
            return (int)(result | ((uint)last << 28));
        }
    }

    /// <summary>
    /// ZTFS v2 のビット契約(magic/version・フィールド/配列要素フレーミング・varint/zigzag)の**単一実装**。
    ///
    ///   stream := magic(u32 'ZTFS') version(u16 = 2) record
    ///   record := field*
    ///   field  := [nameLen: varint][name: UTF-8][wireType: u8][length: varint][value bytes]
    ///   array  := [count: varint] { [wireType: u8][length: varint][value bytes] }*
    ///
    /// 入力モデル([ZnProperty] reflection = <see cref="FieldTaggedSerializer"/> /
    /// C++ スキーマ駆動 StructValue = <see cref="StructValueTaggedCodec"/> /
    /// 参照スキャン = <c>AssetReferenceScanner</c>)はこの上に乗り、バイト列の形をここ以外で知らない。
    /// 書きは <see cref="ZtfsWriter"/> へ直接(値ごとの一時バッファなし)、読みは <see cref="ZtfsReader"/> で
    /// 入力の区間を切り出すだけ(コピーなし)。
    /// 読みは厳格・fail-loud(長さ不整合・途中切れ・不正 UTF-8 名は <see cref="InvalidDataException"/>)。
    /// </summary>
    internal static class ZtfsWireFormat
    {
        internal const uint Magic = 0x5346545Au; // 'ZTFS'
        internal const ushort Version = 2;

        private static readonly UTF8Encoding StrictUtf8 =
            new(encoderShouldEmitUTF8Identifier: false, throwOnInvalidBytes: true);

        /// <summary>フィールド 1 個の書きかけ(<see cref="BeginField"/> → 値を書く → <see cref="EndField"/>)。</summary>
        internal readonly struct FieldScope
        {
            internal FieldScope(int start, int wirePosition, int lengthPosition)
            {
                Start = start;
                WirePosition = wirePosition;
                LengthPosition = lengthPosition;
            }

            internal int Start { get; }
            internal int WirePosition { get; }
            internal int LengthPosition { get; }
        }

        // ===== document ヘッダ =====

        internal static void WriteDocumentHeader(ZtfsWriter writer)
        {
            writer.WriteUInt32(Magic);
            writer.WriteUInt16(Version);
        }

        /// <summary>ヘッダを検証して読む(magic/version 不一致は InvalidDataException)。</summary>
        internal static void ReadDocumentHeader(ref ZtfsReader reader)
        {
            if (reader.Remaining < 6 || reader.ReadUInt32() != Magic)
            {
                throw new InvalidDataException("Invalid field-tagged stream.");
            }
            ushort version = reader.ReadUInt16();
            if (version != Version)
            {
                throw new InvalidDataException($"Unsupported field-tagged version: {version}(v{Version} のみ)");
            }
        }

        /// <summary>ヘッダを投げずに判定して読む(スキャナ用)。非 ZTFS v2 は false。</summary>
        internal static bool TryReadDocumentHeader(ref ZtfsReader reader, out ushort version)
        {
            version = 0;
            if (reader.Remaining < 6 || reader.ReadUInt32() != Magic)
            {
                return false;
            }
            version = reader.ReadUInt16();
            return version == Version;
        }

        // ===== フィールドフレーミング =====

        /// <summary>名前を書き、wire 種別と長さを仮置きする。値は呼び出し側が writer へ直接書く。</summary>
        internal static FieldScope BeginField(ZtfsWriter writer, string name)
        {
            int start = writer.Length;
            int nameLength = Encoding.UTF8.GetByteCount(name);
            writer.WriteVarULong((uint)nameLength);
            writer.WriteUtf8(name);
            int wirePosition = writer.Length;
            writer.WriteByte(0);
            return new FieldScope(start, wirePosition, writer.BeginLengthPrefixed());
        }

        /// <summary>wire 種別と値の長さを確定する。</summary>
        internal static void EndField(ZtfsWriter writer, in FieldScope scope, ZtfsWire wire)
        {
            writer.PatchByte(scope.WirePosition, (byte)wire);
            writer.EndLengthPrefixed(scope.LengthPosition);
        }

        /// <summary>書きかけのフィールドを丸ごと取り消す(値が書けない = フィールド省略)。</summary>
        internal static void CancelField(ZtfsWriter writer, in FieldScope scope) => writer.Truncate(scope.Start);

        internal static void WriteField(ZtfsWriter writer, string name, ZtfsWire wire, ReadOnlySpan<byte> bytes)
        {
            FieldScope scope = BeginField(writer, name);
            writer.WriteBytes(bytes);
            EndField(writer, scope, wire);
        }

        internal static void WriteStringField(ZtfsWriter writer, string name, string value)
        {
            FieldScope scope = BeginField(writer, name);
            writer.WriteUtf8(value);
            EndField(writer, scope, ZtfsWire.String);
        }

        /// <summary>1 フィールドを厳格に読む(長さ検証・不正 UTF-8 名拒否)。値は入力の区間(コピーなし)。</summary>
        internal static ReadOnlySpan<byte> ReadField(ref ZtfsReader reader, out string name, out ZtfsWire wire)
        {
            int nameLength = reader.ReadVarInt32();
            if (nameLength < 0 || nameLength > reader.Remaining)
            {
                throw new InvalidDataException($"フィールド名長が不正です: {nameLength}");
            }
            ReadOnlySpan<byte> nameBytes = reader.ReadBytes(nameLength);
            try
            {
                name = StrictUtf8.GetString(nameBytes);
            }
            catch (DecoderFallbackException e)
            {
                throw new InvalidDataException("フィールド名が不正な UTF-8 です。", e);
            }

            wire = (ZtfsWire)reader.ReadByte();
            int length = reader.ReadVarInt32();
            if (length < 0 || length > reader.Remaining)
            {
                throw new InvalidDataException($"フィールド '{name}' の値長が不正です: {length}");
            }
            return reader.ReadBytes(length);
        }

        // ===== 配列要素フレーミング =====

        internal static void WriteArrayCount(ZtfsWriter writer, int count) => writer.WriteVarULong((uint)count);

        /// <summary>要素の wire 種別と長さを仮置きする。値は呼び出し側が writer へ直接書く。</summary>
        internal static FieldScope BeginArrayItem(ZtfsWriter writer)
        {
            int start = writer.Length;
            writer.WriteByte(0);
            return new FieldScope(start, start, writer.BeginLengthPrefixed());
        }

        internal static void EndArrayItem(ZtfsWriter writer, in FieldScope scope, ZtfsWire wire) =>
            EndField(writer, scope, wire);

        /// <summary>書きかけの要素を取り消す(呼び出し側が代わりの要素を書く)。</summary>
        internal static void CancelArrayItem(ZtfsWriter writer, in FieldScope scope) => writer.Truncate(scope.Start);

        internal static void WriteArrayItem(ZtfsWriter writer, ZtfsWire wire, ReadOnlySpan<byte> bytes)
        {
            FieldScope scope = BeginArrayItem(writer);
            writer.WriteBytes(bytes);
            EndArrayItem(writer, scope, wire);
        }

        internal static int ReadArrayCount(ref ZtfsReader reader)
        {
            int count = reader.ReadVarInt32();
            if (count < 0)
            {
                throw new InvalidDataException($"配列長が不正です: {count}");
            }
            return count;
        }

        internal static ReadOnlySpan<byte> ReadArrayItem(ref ZtfsReader reader, out ZtfsWire wire)
        {
            wire = (ZtfsWire)reader.ReadByte();
            int length = reader.ReadVarInt32();
            if (length < 0 || length > reader.Remaining)
            {
                throw new InvalidDataException($"配列要素の値長が不正です: {length}");
            }
            return reader.ReadBytes(length);
        }

        // ===== varint / zigzag =====

        internal static void WriteVarULong(ZtfsWriter w, ulong v) => w.WriteVarULong(v);
        internal static ulong ReadVarULong(ref ZtfsReader r) => r.ReadVarULong();
        internal static void WriteZigZag(ZtfsWriter w, long v) => WriteVarULong(w, (ulong)((v << 1) ^ (v >> 63)));
        internal static long ReadZigZag(ref ZtfsReader r) { ulong u = ReadVarULong(ref r); return (long)(u >> 1) ^ -(long)(u & 1); }
    }
}
