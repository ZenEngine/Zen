using System;
using System.IO;
using System.IO.Hashing;
using System.Text;
using ZenEditor.Core.Diagnostics;

namespace ZenEditor.Core.Assets
{
    /// <summary>
    /// エディタ側の内容/キャッシュハッシュの**単一の真実源**。アルゴ = xxHash128(非暗号・高速・
    /// C#/C++ で byte 一致する実装が存在)。cook キャッシュキー/鮮度判定/ツールスタンプ/
    /// 派生キャッシュキー/product provenance に使う。
    ///
    /// <para>
    /// **使わない所**: 識別子(AssetId=Guid・安定 identity はハッシュ由来にしない)。暗号強度が要る用途
    /// (信頼しない配布物の改竄検知)には非対応 — 必要になったら別 <c>HashKind</c> を足す(今は未実装)。
    /// </para>
    /// <para>
    /// アルゴ/表現を変えたら <see cref="Version"/> を上げる。BuildKey(静的部)へ混ざり、既存の
    /// 派生キャッシュ/マニフェスト鮮度キーが自動で全て無効化される(silent stale を構造的に防ぐ)。
    /// </para>
    /// </summary>
    public static class AssetHash
    {
        /// <summary>ハッシュアルゴ/表現の版。上げると全キャッシュキーが変わる(= 全無効化)。</summary>
        public const int Version = 1;

        /// <summary>バイト列の 128bit ハッシュ(32 桁 hex・大文字)。</summary>
        public static string OfBytesHex(ReadOnlySpan<byte> data)
        {
            Span<byte> hash = stackalloc byte[16];
            XxHash128.Hash(data, hash);
            return Convert.ToHexString(hash);
        }

        /// <summary>UTF-8 文字列の 128bit ハッシュ(32 桁 hex)。</summary>
        public static string OfStringHex(string text) => OfBytesHex(Encoding.UTF8.GetBytes(text));

        /// <summary>
        /// ファイル内容の 128bit ハッシュ(ストリーム・32 桁 hex)。読んだバイト数は計測カウンタ
        /// (<see cref="EditorTelemetry.HashedBytes"/>、tag = <paramref name="purpose"/>)に数える。
        /// </summary>
        public static string OfFileHex(string path, string purpose = "other")
        {
            using var stream = new FileStream(path, FileMode.Open, FileAccess.Read, FileShare.Read);
            var hash = new XxHash128();
            hash.Append(stream);
            EditorTelemetry.CountHashedBytes(stream.Length, purpose);
            return Convert.ToHexString(hash.GetCurrentHash());
        }

        /// <summary>順序付き複数入力を 1 つのハッシュへまとめる増分器(例: シェーダモジュール群)。</summary>
        public static Incremental CreateIncremental() => new();

        /// <summary>増分ハッシュ器。xxHash128 実装を封じ込め、呼び手にアルゴを漏らさない。</summary>
        public sealed class Incremental
        {
            private readonly XxHash128 _hash = new();

            public void Append(ReadOnlySpan<byte> data) => _hash.Append(data);

            public string ToHex() => Convert.ToHexString(_hash.GetCurrentHash());
        }
    }
}
