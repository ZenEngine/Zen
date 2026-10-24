using System;
using System.IO;
using System.Threading;
using System.Threading.Tasks;
using ZenEditor.Core;
using ZenEditor.Ipc;

namespace ZenEditor.Diagnostics.GpuMemory
{
    /// <summary>ダンプを取った結果(成功 = Snapshot、失敗 = Error)。Path は読んだファイル。</summary>
    public sealed record GpuMemoryDumpResult(GpuMemorySnapshot? Snapshot, string? Path, string? Error);

    /// <summary>
    /// GPU メモリのダンプを取る口(VM はこれだけを見る = テストでは偽物に差し替える)。
    /// 本物は接続中のランタイムへ gpu.memdump を送り、書かれたファイルを読む(<see cref="RuntimeGpuMemoryDumpSource"/>)。
    /// </summary>
    public interface IGpuMemoryDumpSource
    {
        Task<GpuMemoryDumpResult> CaptureAsync(CancellationToken cancellationToken = default);

        /// <summary>保存済みのダンプ(AI が取ったものを含む)を読む。</summary>
        Task<GpuMemoryDumpResult> LoadAsync(string path, CancellationToken cancellationToken = default);

        /// <summary>ダンプの置き場所(開くダイアログの初期フォルダ)。</summary>
        string DumpDirectory { get; }
    }

    /// <summary>
    /// ランタイムへ <c>gpu.memdump &lt;名前&gt;</c> を送り、<c>{Project}/Saved/GpuMemory/&lt;名前&gt;.json</c> が書かれるのを待って読む。
    /// ランタイムは描画フレームの末尾で書くので、送信の完了ではなくファイルの出現で完了を知る(rendergraph.dump と同じ)。
    /// ランタイムは --project 経由で Paths::ProjectSavedDirectory() = {Project}/Saved へ書き、エディタの SavedDir もそこを指す。
    /// </summary>
    internal sealed class RuntimeGpuMemoryDumpSource : IGpuMemoryDumpSource
    {
        private static readonly TimeSpan Timeout = TimeSpan.FromSeconds(5);
        private static readonly TimeSpan PollInterval = TimeSpan.FromMilliseconds(100);

        private readonly RuntimeChannel _channel;

        public RuntimeGpuMemoryDumpSource(RuntimeChannel channel)
        {
            _channel = channel;
        }

        public string DumpDirectory => Path.Combine(EditorPaths.SavedDir, "GpuMemory");

        public async Task<GpuMemoryDumpResult> CaptureAsync(CancellationToken cancellationToken = default)
        {
            // 名前はエディタが決める(英数字と _ だけ = ランタイムのファイル名の制限に収まり、待つファイルが一意に決まる)。
            string name = $"Editor_{DateTime.Now:yyyyMMdd_HHmmss_fff}";
            string path = Path.Combine(DumpDirectory, name + ".json");
            try
            {
                await _channel.SendConsoleCommandAsync($"gpu.memdump {name}").ConfigureAwait(false);
            }
            catch (Exception ex)
            {
                return new GpuMemoryDumpResult(null, null, $"ランタイムへ送信できませんでした(未接続?): {ex.Message}");
            }

            DateTime deadline = DateTime.UtcNow + Timeout;
            while (!File.Exists(path))
            {
                if (DateTime.UtcNow > deadline)
                {
                    return new GpuMemoryDumpResult(null, path, $"ダンプが書かれませんでした(ランタイムが止まっている?): {path}");
                }
                await Task.Delay(PollInterval, cancellationToken).ConfigureAwait(false);
            }
            return await LoadWithRetryAsync(path, cancellationToken).ConfigureAwait(false);
        }

        public Task<GpuMemoryDumpResult> LoadAsync(string path, CancellationToken cancellationToken = default) =>
            LoadWithRetryAsync(path, cancellationToken);

        // 書き込み中のファイルを読むと途中で切れていることがある = 少し待って数回読み直す。
        private static async Task<GpuMemoryDumpResult> LoadWithRetryAsync(string path, CancellationToken cancellationToken)
        {
            Exception? last = null;
            for (int attempt = 0; attempt < 10; attempt++)
            {
                try
                {
                    string json = await File.ReadAllTextAsync(path, cancellationToken).ConfigureAwait(false);
                    return new GpuMemoryDumpResult(GpuMemoryDumpParser.Parse(json), path, null);
                }
                catch (FormatException ex)
                {
                    return new GpuMemoryDumpResult(null, path, ex.Message); // 形式・版の違いは読み直しても直らない
                }
                catch (Exception ex) when (ex is IOException or System.Text.Json.JsonException)
                {
                    last = ex;
                    await Task.Delay(PollInterval, cancellationToken).ConfigureAwait(false);
                }
            }
            return new GpuMemoryDumpResult(null, path, $"ダンプを読めませんでした: {last?.Message}");
        }
    }
}
