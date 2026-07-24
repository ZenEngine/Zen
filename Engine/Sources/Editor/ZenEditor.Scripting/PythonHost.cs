using System;
using System.IO;
using System.Text;
using Microsoft.Extensions.DependencyInjection;
using Python.Runtime;
using ZenEditor.Core.Services;

namespace ZenEditor.Scripting
{
    /// <summary>
    /// CPython を in-process で埋め込むスクリプトホスト(pythonnet)。
    /// 同梱 CPython を <see cref="PythonRuntimeLocator"/> で解決し、stdout/stderr を
    /// <see cref="Output"/> へ転送、<c>zen</c> ファサードを builtins に注入して
    /// どのスクリプトからも参照できるようにする。
    /// </summary>
    public sealed class PythonHost : IScriptHost, IDisposable
    {
        private readonly IServiceProvider _services;
        private readonly ILogService? _log;
        private readonly StringBuilder _lineBuffer = new();
        private IntPtr _threadState;
        private ZenApi? _api;

        public PythonHost(IServiceProvider services, ILogService? log = null)
        {
            _services = services;
            _log = log;
        }

        public bool IsInitialized { get; private set; }

        public event Action<string>? Output;

        /// <summary>zen.log(...) など 1 行完結のメッセージを Output + ログへ流す。</summary>
        private void LogLine(string s)
        {
            Output?.Invoke(s);
            _log?.Log(LogLevel.Info, s, category: "LogPython", source: "Python");
        }

        /// <summary>stdout/stderr の生テキストを受けて、Output 発火＋行単位でログへ転送する。</summary>
        private void HandleOutput(string s)
        {
            Output?.Invoke(s);
            if (_log == null)
            {
                return;
            }
            // 改行で区切って 1 行ずつログへ(断片で来るため貯めてから流す)。
            foreach (char c in s)
            {
                if (c == '\n')
                {
                    string line = _lineBuffer.ToString().TrimEnd('\r');
                    _lineBuffer.Clear();
                    if (line.Length > 0)
                    {
                        _log.Log(LogLevel.Info, line, category: "LogPython", source: "Python");
                    }
                }
                else
                {
                    _lineBuffer.Append(c);
                }
            }
        }

        public void Initialize()
        {
            if (IsInitialized)
            {
                return;
            }

            PythonRuntimeLocator.Resolved r = PythonRuntimeLocator.Resolve();
            Runtime.PythonDLL = r.PythonDll;
            PythonEngine.PythonHome = r.Home;

            PythonEngine.Initialize();
            // メインスレッドの GIL を解放し、以後は Py.GIL() で取り直す。
            _threadState = PythonEngine.BeginAllowThreads();

            // zen.log(...) は 1 行完結なので Output + ログへ直接流す。
            _api = new ZenApi(_services, LogLine);

            using (Py.GIL())
            {
                dynamic sys = Py.Import("sys");
                foreach (string p in r.Paths)
                {
                    sys.path.append(p);
                }

                // stdout/stderr は断片で来るので行バッファ経由でログへ転送。
                var writer = new OutputWriter(HandleOutput);
                PyObject pw = writer.ToPython();
                sys.stdout = pw;
                sys.stderr = pw;

                // zen ファサードを全スコープから見えるよう builtins に注入。
                dynamic builtins = Py.Import("builtins");
                builtins.zen = _api.ToPython();
            }

            IsInitialized = true;
        }

        public void RunString(string code)
        {
            EnsureInitialized();
            using (Py.GIL())
            {
                using PyModule scope = Py.CreateScope();
                scope.Exec(code);
            }
        }

        public void RunFile(string path)
        {
            EnsureInitialized();
            string code = File.ReadAllText(path);
            using (Py.GIL())
            {
                using PyModule scope = Py.CreateScope();
                scope.Set("__file__", path);
                scope.Exec(code);
            }
        }

        public void Shutdown()
        {
            if (!IsInitialized)
            {
                return;
            }
            PythonEngine.EndAllowThreads(_threadState);
            PythonEngine.Shutdown();
            IsInitialized = false;
        }

        public void Dispose() => Shutdown();

        private void EnsureInitialized()
        {
            if (!IsInitialized)
            {
                Initialize();
            }
        }

        /// <summary>Python の file プロトコル(write/flush)を満たし、出力を C# へ橋渡しする。</summary>
        private sealed class OutputWriter
        {
            private readonly Action<string> _sink;
            public OutputWriter(Action<string> sink) => _sink = sink;

            // Python から sys.stdout.write(...) として呼ばれる。
            public void write(string? s)
            {
                if (!string.IsNullOrEmpty(s))
                {
                    _sink(s);
                }
            }

            public void flush() { }
        }
    }
}
