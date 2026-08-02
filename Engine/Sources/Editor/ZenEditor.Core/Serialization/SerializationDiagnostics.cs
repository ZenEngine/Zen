using System;
using System.Collections.Concurrent;

namespace ZenEditor.Core.Serialization
{
    /// <summary>
    /// シリアライズ層の「静かな劣化」を可視化する診断ハブ。
    /// 耐性挙動(未知フィールドの破棄・未知コンポーネント型 skip・壊れフィールドの既定値維持)は
    /// 正しい設計だが**無警告**は危険 — ここに流して観測可能にする(挙動自体は変えない)。
    ///
    /// Core は出力先を知らない(静的 sink)。App 起動時に ILogService へ、CLI は Console.Error へ結線する。
    /// 未結線(テスト等)は破棄。同一キーは 1 回だけ(移行窓の間ロードのたびに氾濫させない)。
    /// </summary>
    public static class SerializationDiagnostics
    {
        /// <summary>警告の出力先(null = 破棄)。App/CLI が起動時に結線する。</summary>
        public static Action<string>? Warn { get; set; }

        private static readonly ConcurrentDictionary<string, byte> Seen = new();

        /// <summary>同一 key につきプロセス内 1 回だけ警告する。</summary>
        public static void WarnOnce(string key, string message)
        {
            if (Warn is { } sink && Seen.TryAdd(key, 0))
            {
                sink(message);
            }
        }

        /// <summary>dedupe をリセットする(テスト用)。</summary>
        public static void Reset() => Seen.Clear();
    }
}
