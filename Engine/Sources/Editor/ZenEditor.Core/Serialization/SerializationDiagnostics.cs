using System;
using System.Collections.Concurrent;
using System.Collections.Generic;
using System.Threading;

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
        private static readonly AsyncLocal<Capture?> s_capture = new();

        /// <summary>同一 key につきプロセス内 1 回だけ警告する(捕捉中はその捕捉の中で 1 回だけ・捕捉へ流す)。</summary>
        public static void WarnOnce(string key, string message)
        {
            if (s_capture.Value is { } capture)
            {
                capture.Add(key, message);
                return;
            }
            if (Warn is { } sink && Seen.TryAdd(key, 0))
            {
                sink(message);
            }
        }

        /// <summary>dedupe をリセットする(テスト用)。</summary>
        public static void Reset() => Seen.Clear();

        /// <summary>
        /// この非同期フロー(と、そこから始めた Task)で出る警告だけを捕捉する。捕捉中の警告はグローバルの sink へ出さず、
        /// dedupe も捕捉ごと。並列に動く他所の警告は混ざらず、他所が先に同じ key を出していても自分の分は落ちない。
        /// <c>using</c> で開いた同じメソッドの中で閉じること(AsyncLocal = 開いたフローにだけ効く)。
        /// </summary>
        public static Capture BeginCapture()
        {
            var capture = new Capture(s_capture.Value);
            s_capture.Value = capture;
            return capture;
        }

        /// <summary><see cref="BeginCapture"/> の捕捉。<see cref="Dispose"/> で 1 つ外側の捕捉(無ければグローバル)へ戻す。</summary>
        public sealed class Capture : IDisposable
        {
            private readonly Capture? _outer;
            private readonly ConcurrentDictionary<string, byte> _seen = new();
            private readonly ConcurrentQueue<string> _messages = new();

            internal Capture(Capture? outer) => _outer = outer;

            /// <summary>捕捉した警告(出た順)。</summary>
            public IReadOnlyList<string> Messages => _messages.ToArray();

            internal void Add(string key, string message)
            {
                if (_seen.TryAdd(key, 0))
                {
                    _messages.Enqueue(message);
                }
            }

            public void Dispose() => s_capture.Value = _outer;
        }
    }
}
