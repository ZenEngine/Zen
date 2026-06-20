using System;

namespace ZenEditor.Core.Services
{
    /// <summary>
    /// エディタに埋め込んだスクリプト言語ホストの抽象。
    /// 実装(<c>ZenEditor.Scripting.PythonHost</c>)は CPython を in-process で埋め込む(UE/Maya 流)。
    /// GUI 版と headless(CLI)版で同じ実装を共有する。
    /// </summary>
    public interface IScriptHost
    {
        /// <summary>インタプリタが初期化済みか。</summary>
        bool IsInitialized { get; }

        /// <summary>インタプリタを初期化する(冪等)。CPython の解決に失敗した場合は例外。</summary>
        void Initialize();

        /// <summary>文字列のコードを実行する(REPL / コンソール用)。</summary>
        void RunString(string code);

        /// <summary>スクリプトファイルを実行する(<c>zen run script.py</c> 相当)。</summary>
        void RunFile(string path);

        /// <summary>stdout/stderr に書き込まれたテキスト。エディタのログ/コンソールへ転送する。</summary>
        event Action<string>? Output;

        /// <summary>インタプリタを終了する。</summary>
        void Shutdown();
    }
}
