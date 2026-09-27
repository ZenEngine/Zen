using System;
using System.Collections.Generic;
using System.Linq;
using System.Security.Cryptography;
using System.Threading.Tasks;
using ZenEditor.Core;
using ZenEditor.Core.Services;
using ZenEditor.Operations.Hosting;
using ZenEditor.Operations.JsonRpc;

namespace ZenEditor.Operations.Editor
{
    /// <summary>
    /// エディタ内の <see cref="OperationServer"/> の所有者。起動でトークン生成→listen→発見ファイル書き込み、
    /// 破棄(DI コンテナの Dispose)で listen 停止→発見ファイル削除。
    /// capability(例 "eval")はエディタ起動引数/設定からのみ有効化される(クライアントからは不可)。
    /// </summary>
    public sealed class EditorOperationsHost : IAsyncDisposable
    {
        private readonly IServiceProvider _services;
        private readonly ILogService? _log;
        private readonly HashSet<string> _capabilities = new(StringComparer.Ordinal);
        private OperationServer? _server;
        private string? _savedDir;

        public EditorOperationsHost(IServiceProvider services, ILogService? log = null)
        {
            _services = services;
            _log = log;
            StartedAt = DateTimeOffset.UtcNow;
            // エディタが提供する operation = 契約アセンブリのうち Target が Editor/Runtime のもの(headless は zen.exe 側)。
            var catalog = new OperationCatalog();
            foreach (OperationDescriptor d in OperationCatalog.From(typeof(OperationAttribute).Assembly).All
                         .Where(d => d.Target != OperationTarget.Headless || d.EditorOwnsWrites))
            {
                catalog.Add(d);
            }
            Catalog = catalog;
        }

        public OperationCatalog Catalog { get; }

        public DateTimeOffset StartedAt { get; }

        public IReadOnlySet<string> Capabilities => _capabilities;

        public int Port => _server?.Port ?? 0;

        public bool IsRunning => _server != null;

        /// <summary>起動前に呼ぶ(例: <c>--allow-eval</c> → "eval")。</summary>
        public void EnableCapability(string capability) => _capabilities.Add(capability);

        public void Start()
        {
            if (_server != null)
            {
                return;
            }
            string token = Convert.ToHexString(RandomNumberGenerator.GetBytes(32));
            var invoker = new OperationInvoker(_services, _capabilities);
            var server = new OperationServer(Catalog, invoker, token);
            server.Trace += message => _log?.Log(LogLevel.Debug, message, "LogOperations", "Editor");
            server.Start();
            _server = server;

            _savedDir = EditorPaths.SavedDir;
            int pid = Environment.ProcessId;
            try
            {
                OperationDiscovery.Write(_savedDir, new OperationEndpoint(
                    pid, OperationDiscovery.CurrentProcessStartTime(), server.Port, token, StartedAt,
                    EditorPaths.HasProject ? EditorPaths.ProjectDir : string.Empty));
                _log?.Log(LogLevel.Info, $"Operations endpoint listening on 127.0.0.1:{server.Port} ({OperationDiscovery.FilePath(_savedDir, pid)})",
                    "LogOperations", "Editor");
            }
            catch (Exception ex) when (ex is System.IO.IOException or UnauthorizedAccessException)
            {
                _log?.Log(LogLevel.Error, "Failed to write operations discovery file: " + ex.Message, "LogOperations", "Editor");
            }
        }

        public async ValueTask DisposeAsync()
        {
            if (_savedDir != null)
            {
                OperationDiscovery.Delete(_savedDir, Environment.ProcessId);
                _savedDir = null;
            }
            if (_server != null)
            {
                await _server.DisposeAsync().ConfigureAwait(false);
                _server = null;
            }
        }
    }
}
