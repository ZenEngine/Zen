using System;
using System.Buffers.Binary;

namespace ZenEditor.Primitives
{
    /// <summary>
    /// アセットの安定した同一性(128bit)。C++ <c>zen::Guid { uint64 low; uint64 high }</c> と同一レイアウトで、
    /// .znasset ヘッダにそのまま埋まる。保存・参照・リインポートの出力追跡に使う。
    /// wire(ZPRB product / IPC)にもこの型を直接使う(レイアウト凍結: Low@0 / High@8 のリトルエンディアン)。
    /// </summary>
    public readonly record struct AssetId(ulong Low, ulong High) : IComparable<AssetId>
    {
        public static readonly AssetId Empty = default;

        public bool IsValid => Low != 0 || High != 0;

        /// <summary>新しいランダム ID(version 4 Guid)を生成する。</summary>
        public static AssetId New()
        {
            Span<byte> bytes = stackalloc byte[16];
            Guid.NewGuid().TryWriteBytes(bytes);
            return FromBytes(bytes);
        }

        public int CompareTo(AssetId other) =>
            High != other.High ? High.CompareTo(other.High) : Low.CompareTo(other.Low);

        /// <summary>標準的な Guid 文字列("xxxxxxxx-xxxx-…")。</summary>
        public override string ToString() => ToGuid().ToString();

        /// <summary>System.Guid から(バイト列 = <see cref="ToGuid"/> と往復一致)。IPC で Guid の id を wire へ載せるとき。</summary>
        public static AssetId FromGuid(Guid guid)
        {
            Span<byte> bytes = stackalloc byte[16];
            guid.TryWriteBytes(bytes);
            return FromBytes(bytes);
        }

        /// <summary>System.Guid へ(<see cref="FromGuid"/> の逆)。</summary>
        public Guid ToGuid()
        {
            Span<byte> bytes = stackalloc byte[16];
            BinaryPrimitives.WriteUInt64LittleEndian(bytes, Low);
            BinaryPrimitives.WriteUInt64LittleEndian(bytes[8..], High);
            return new Guid(bytes);
        }

        public static bool TryParse(string? input, out AssetId result)
        {
            if (Guid.TryParse(input, out Guid guid))
            {
                result = FromGuid(guid);
                return true;
            }
            result = default;
            return false;
        }

        public static AssetId Parse(string input) =>
            TryParse(input, out AssetId result) ? result : throw new FormatException($"Invalid AssetId: {input}");

        private static AssetId FromBytes(ReadOnlySpan<byte> bytes) =>
            new(BinaryPrimitives.ReadUInt64LittleEndian(bytes), BinaryPrimitives.ReadUInt64LittleEndian(bytes[8..]));
    }
}
