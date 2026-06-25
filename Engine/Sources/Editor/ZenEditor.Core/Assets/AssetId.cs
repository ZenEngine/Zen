using System;
using System.Buffers.Binary;

namespace ZenEditor.Core.Assets
{
    /// <summary>
    /// アセットの安定した同一性(128bit)。C++ <c>zen::Guid { uint64 low; uint64 high }</c> と同一レイアウトで、
    /// .znasset ヘッダにそのまま埋まる。保存・参照・リインポートの出力追跡に使う。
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
        public override string ToString()
        {
            Span<byte> bytes = stackalloc byte[16];
            BinaryPrimitives.WriteUInt64LittleEndian(bytes, Low);
            BinaryPrimitives.WriteUInt64LittleEndian(bytes[8..], High);
            return new Guid(bytes).ToString();
        }

        public static bool TryParse(string? input, out AssetId result)
        {
            if (Guid.TryParse(input, out Guid guid))
            {
                Span<byte> bytes = stackalloc byte[16];
                guid.TryWriteBytes(bytes);
                result = FromBytes(bytes);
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

    /// <summary>
    /// 型付きの <see cref="AssetId"/>。「この id は <typeparamref name="T"/> のアセットを指す」を
    /// コンパイル時に表す永続・型付き参照(ディスク上の同一性)。実行時ハンドルの
    /// <see cref="AssetHandle{T}"/> とは別物で、こちらはシリアライズ可能な参照・
    /// 「このアセットを開く/ロードする」等の型安全な指定に使う。
    /// </summary>
    public readonly record struct AssetId<T>(AssetId Value) where T : IAsset
    {
        public bool IsValid => Value.IsValid;

        /// <summary>レジストリ等、型を問わない API へ渡すための無印 <see cref="AssetId"/>。</summary>
        public static implicit operator AssetId(AssetId<T> id) => id.Value;

        /// <summary>無印 id に型を主張して付与する(呼び出し側の保証)。</summary>
        public static explicit operator AssetId<T>(AssetId id) => new(id);

        public override string ToString() => Value.ToString();
    }
}
