using System.Threading.Tasks;
using ZenEditor.Ipc;

namespace ZenEditor.RuntimePreview
{
    /// <summary>
    /// C# スクリプトに関するランタイム操作の契約(機能エディタはトランスポートの <c>ZenEditor.Ipc</c> を知らない)。
    /// </summary>
    public interface IRuntimeScriptCommands
    {
        /// <summary>ランタイムに <c>script.debugger</c>(= <c>Debugger.Launch()</c>)を送り、Windows の JIT デバッガの選択を出させる。</summary>
        Task LaunchDebuggerAsync();
    }

    /// <summary><see cref="IRuntimeScriptCommands"/> のランタイム実装。コンソールコマンド文字列への変換はここに置く。</summary>
    internal sealed class RuntimeScriptCommands : IRuntimeScriptCommands
    {
        private readonly RuntimeChannel _channel;

        public RuntimeScriptCommands(RuntimeChannel channel) => _channel = channel;

        public Task LaunchDebuggerAsync() => _channel.SendConsoleCommandAsync("script.debugger");
    }
}
