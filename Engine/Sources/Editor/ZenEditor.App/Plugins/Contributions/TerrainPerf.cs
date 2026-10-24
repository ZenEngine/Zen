using System.Collections.Generic;
using System.Diagnostics;
using System.Globalization;
using System.Text;
using ZenEditor.Core.Services;

namespace ZenEditor.App.Plugins.Contributions
{
    /// <summary>
    /// 地形編集の所要時間の計測(カテゴリ "TerrainPerf")。段階ごと(コピー / スナップショット / 評価 / 合成 / 転送 …)と、操作の開始から
    /// 表示への反映までの合計を 1 行で出す。直す順番を数字で決めるための計測(TerrainFields.md の性能調査)。
    /// </summary>
    internal sealed class TerrainPerf
    {
        public const string Category = "TerrainPerf";

        private readonly List<(string Name, double Ms)> _phases = new();
        private long _mark;

        public TerrainPerf(long startTimestamp = 0)
        {
            StartTimestamp = startTimestamp != 0 ? startTimestamp : Stopwatch.GetTimestamp();
            _mark = Stopwatch.GetTimestamp();
        }

        /// <summary>操作の開始(合計の起点。要求を受けた時刻など、計測を始めた時刻より前でもよい)。</summary>
        public long StartTimestamp { get; }

        /// <summary>直前の区切りからの時間を段階として記録する。</summary>
        public void Phase(string name)
        {
            long now = Stopwatch.GetTimestamp();
            _phases.Add((name, Stopwatch.GetElapsedTime(_mark, now).TotalMilliseconds));
            _mark = now;
        }

        /// <summary>区切りを今にする(測らない待ちを飛ばす)。</summary>
        public void Skip() => _mark = Stopwatch.GetTimestamp();

        public double TotalMs => Stopwatch.GetElapsedTime(StartTimestamp).TotalMilliseconds;

        public void Log(ILogService log, string operation, string? detail = null)
        {
            var sb = new StringBuilder();
            sb.Append("計測 ").Append(operation).Append(": 合計 ").Append(TotalMs.ToString("0.0", CultureInfo.InvariantCulture)).Append(" ms");
            foreach ((string name, double ms) in _phases)
            {
                sb.Append(" / ").Append(name).Append(' ').Append(ms.ToString("0.0", CultureInfo.InvariantCulture));
            }
            if (!string.IsNullOrEmpty(detail))
            {
                sb.Append(" (").Append(detail).Append(')');
            }
            log.Log(LogLevel.Info, sb.ToString(), Category);
        }

        public static double Ms(long from, long to) => Stopwatch.GetElapsedTime(from, to).TotalMilliseconds;
    }
}
