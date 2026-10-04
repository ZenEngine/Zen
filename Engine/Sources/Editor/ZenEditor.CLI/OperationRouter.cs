using System;
using System.Threading.Tasks;
using ZenEditor.Operations;
using ZenEditor.Operations.Hosting;

namespace ZenEditor.CLI
{
    /// <summary>振り分けから見た「実行中のエディタ」(発見ファイル → JSON-RPC。テストでは差し替える)。</summary>
    internal interface IEditorGateway
    {
        /// <summary>同じプロジェクトのエディタが生きているか(発見ファイルの生存確認)。</summary>
        bool IsAlive();

        /// <summary>エディタで実行する(未接続は NotConnected の outcome)。</summary>
        Task<OperationOutcome> InvokeAsync(OperationDescriptor descriptor, object request);
    }

    /// <summary>
    /// operation の振り分け(Docs/Design/Operations.md §3.1)。入口(CLI / MCP)はこれだけを呼び、実行ホストを知らない。
    /// 規則は「状態の持ち主」:
    /// <list type="bullet">
    /// <item>編集セッション / ランタイムの状態(Target = Editor / Runtime)→ エディタ(無ければ未接続)。</item>
    /// <item>アセットを書く op(<see cref="OperationDescriptor.EditorOwnsWrites"/>)→ エディタが生きていればエディタ、無ければこのプロセス。</item>
    /// <item>それ以外(読み取り・アセットを書かない op・呼び出しプロセス固定の op)→ このプロセス。</item>
    /// </list>
    /// 方針(<see cref="IOperationPolicy"/>)は**振り分けの手前**でも判定する: 委譲する op はこのプロセスの <see cref="OperationInvoker"/> を
    /// 通らないので、ここで見ないと呼び出し側の制限(--read-only / --deny)が委譲で外れる。エディタ側は自分の方針で重ねて判定する。
    /// 応答には実行したホスト(<see cref="OperationOutcome.Host"/>)を必ず付ける。
    /// </summary>
    internal sealed class OperationRouter
    {
        /// <summary>呼び出しプロセスで書いた op に、エディタが生きているとき足す注意。</summary>
        internal const string EditorDoesNotReloadWarning =
            "An editor is running for this project, and this operation wrote asset files in this process. The editor does not reload "
            + "assets it has already loaded, so saving them there overwrites this change: reopen the affected assets (or restart the editor).";

        private readonly OperationInvoker _local;
        private readonly IEditorGateway _editor;
        private readonly Func<Task> _prepareLocal;

        /// <param name="prepareLocal">このプロセスで実行する直前に 1 回だけ要る準備(コンテンツ索引の走査)。</param>
        public OperationRouter(OperationInvoker local, IEditorGateway editor, Func<Task>? prepareLocal = null)
        {
            _local = local;
            _editor = editor;
            _prepareLocal = prepareLocal ?? (() => Task.CompletedTask);
        }

        /// <summary>
        /// エディタへ送る request。ローカルファイルの引数([LocalFile])は、このプロセスの作業ディレクトリで絶対パスにしてから送る
        /// (エディタの作業ディレクトリは exe の場所 = 相対パスのままだと見つからないか、別のファイルを読む)。
        /// </summary>
        private static object ForEditor(object request) => OperationLocalFiles.Absolutize(request, System.IO.Directory.GetCurrentDirectory());

        /// <summary>契約が手元に無い op(エディタだけが公開する = プラグイン由来)を MCP が生の JSON-RPC で送る前の、呼び出し側の方針の判定。</summary>
        public OperationError? CheckRemote(string name, bool readOnly, System.Collections.Generic.IReadOnlyList<string> capabilities) =>
            _local.Policy is IRemoteOperationPolicy remote
                ? remote.Check(name, readOnly, capabilities)
                : new OperationError(OperationErrorKind.PolicyDenied,
                    $"Operation '{name}' is not allowed: this host's policy cannot judge operations it has no contract for.",
                    null, OperationExitCode.PolicyDenied, "Call it through a zen build that includes the plugin, or relax the policy type.");

        public async Task<OperationOutcome> DispatchAsync(OperationDescriptor descriptor, object request)
        {
            if (_local.Policy.Check(descriptor) is { } denied)
            {
                return OperationOutcome.Failure(descriptor, denied).WithHost(OperationHosts.Headless);
            }
            if (descriptor.Target != OperationTarget.Headless)
            {
                return (await _editor.InvokeAsync(descriptor, ForEditor(request)).ConfigureAwait(false)).WithHost(OperationHosts.Editor);
            }
            // 発見ファイルを見るのはアセットを書く op のときだけ(読み取りと cook で毎回プロセスの生存確認をしない)。
            bool editorAlive = descriptor.WritesAssets && _editor.IsAlive();
            if (descriptor.EditorOwnsWrites && editorAlive)
            {
                return (await _editor.InvokeAsync(descriptor, ForEditor(request)).ConfigureAwait(false)).WithHost(OperationHosts.Editor);
            }
            await _prepareLocal().ConfigureAwait(false);
            OperationOutcome outcome = (await _local.InvokeAsync(descriptor, request).ConfigureAwait(false)).WithHost(OperationHosts.Headless);
            if (editorAlive && outcome.Ok)
            {
                // ここへ来るのは呼び出しプロセス固定(RunsInCallerProcess)でアセットを書く op。
                outcome = outcome.WithDiagnostic(new OperationDiagnostic(DiagnosticLevel.Warning, EditorDoesNotReloadWarning));
            }
            return outcome;
        }
    }
}
