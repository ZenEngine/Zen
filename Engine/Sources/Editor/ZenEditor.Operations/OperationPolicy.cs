using System;
using System.Collections.Generic;

namespace ZenEditor.Operations
{
    /// <summary>
    /// operation group の説明(Docs/Design/AgentOperations.md §9)。アセンブリ単位で 1 回宣言し、`$/listOperations` と MCP のツール説明の
    /// 先頭に載る(手書きのヒント = AI がどの group を見るべきかを判断する材料)。
    /// </summary>
    [AttributeUsage(AttributeTargets.Assembly, AllowMultiple = true)]
    public sealed class OperationGroupAttribute : Attribute
    {
        public OperationGroupAttribute(string group, string description)
        {
            Group = group;
            Description = description;
        }

        public string Group { get; }
        public string Description { get; }
    }

    /// <summary>
    /// 実行方針(Docs/Design/AgentOperations.md §8)。「一覧から隠す」(MCP の `--groups`)とは別物で、**実行を禁止する**判定。
    /// 判定は共通の実行経路(OperationInvoker)で行い、CLI・JSON-RPC・MCP・eval・console.exec・ops.script のどれから来ても同じ結果になる。
    /// null を返す = 許可。
    /// </summary>
    public interface IOperationPolicy
    {
        OperationError? Check(OperationDescriptor descriptor);
    }

    /// <summary>
    /// 契約(descriptor)が手元に無い op の判定(エディタだけが公開するプラグインの op を、MCP が生の JSON-RPC で送る前に使う)。
    /// 名前・readOnly・capability は相手の <c>$/listOperations</c> が言う値。
    /// </summary>
    public interface IRemoteOperationPolicy
    {
        OperationError? Check(string name, bool readOnly, IReadOnlyList<string> capabilities);
    }

    /// <summary>
    /// 既定の方針: 拒否リスト(op 名 / group / capability)と read-only。設定・起動引数から組む(段階 1 では空 = 全部許可)。
    /// 引数は設定より強い方向にしか変えられない(禁止を増やすだけ)。
    /// </summary>
    public sealed class OperationPolicy : IOperationPolicy, IRemoteOperationPolicy
    {
        private readonly HashSet<string> _denyNames = new(StringComparer.Ordinal);
        private readonly HashSet<string> _denyGroups = new(StringComparer.Ordinal);
        private readonly HashSet<string> _denyCapabilities = new(StringComparer.Ordinal);

        public static OperationPolicy AllowAll { get; } = new();

        /// <summary>true なら ReadOnly=false の op を全部拒否する。</summary>
        public bool ReadOnly { get; set; }

        /// <summary>拒否に足す(`game.step` = 名前、`game` = group、`capability:eval` = capability)。</summary>
        public OperationPolicy Deny(string entry)
        {
            if (entry.StartsWith("capability:", StringComparison.Ordinal))
            {
                _denyCapabilities.Add(entry.Substring("capability:".Length));
            }
            else if (entry.Contains('.'))
            {
                _denyNames.Add(entry);
            }
            else
            {
                _denyGroups.Add(entry);
            }
            return this;
        }

        public OperationError? Check(OperationDescriptor descriptor) => Check(descriptor.Name, descriptor.ReadOnly, descriptor.Capabilities);

        public OperationError? Check(string name, bool readOnly, IReadOnlyList<string> capabilities)
        {
            if (ReadOnly && !readOnly)
            {
                return Denied(name, "the host runs in read-only mode", "Start the host without --read-only, or use a read-only operation.");
            }
            if (_denyNames.Contains(name))
            {
                return Denied(name, "it is denied by the project policy (Operations.Policy.Deny)", "Ask the project owner to allow it in Operations.Policy.");
            }
            string group = name.LastIndexOf('.') is var dot && dot >= 0 ? name.Substring(0, dot) : string.Empty;
            if (_denyGroups.Contains(group))
            {
                return Denied(name, $"its group '{group}' is denied by the project policy", "Ask the project owner to allow the group in Operations.Policy.");
            }
            foreach (string capability in capabilities)
            {
                if (_denyCapabilities.Contains(capability))
                {
                    return Denied(name, $"capability '{capability}' is denied by the project policy", "Ask the project owner to allow the capability in Operations.Policy.");
                }
            }
            return null;
        }

        private static OperationError Denied(string name, string reason, string hint) =>
            new(OperationErrorKind.PolicyDenied, $"Operation '{name}' is not allowed: {reason}.", null, OperationExitCode.PolicyDenied, hint);
    }
}
