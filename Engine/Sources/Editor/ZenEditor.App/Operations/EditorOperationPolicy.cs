using System;
using System.Collections.Generic;
using ZenEditor.Operations.Headless;

namespace ZenEditor.App.Operations
{
    /// <summary>
    /// エディタの実行方針の組み立て(Docs/Design/AgentOperations.md §8): プロジェクト設定(<c>Config/Operations.toml</c>)+ 起動引数。
    /// 引数は厳しくする方向にしか効かない(<c>--ops-read-only</c> / <c>--ops-deny=a,b</c>。設定の禁止を引数で外せない)。
    /// </summary>
    internal static class EditorOperationPolicy
    {
        /// <summary>制御 API の待ち受けをユーザー設定に関わらず有効にする起動引数(<c>zen editor start</c> が付ける)。</summary>
        public const string ForceListenArgument = "--operations";

        public const string ReadOnlyArgument = "--ops-read-only";

        public const string DenyArgument = "--ops-deny";

        public static ProjectOperationPolicy Create(IReadOnlyList<string> commandLine)
        {
            bool readOnly = false;
            var deny = new List<string>();
            for (int i = 0; i < commandLine.Count; i++)
            {
                string argument = commandLine[i];
                if (argument == ReadOnlyArgument)
                {
                    readOnly = true;
                }
                else if (argument.StartsWith(DenyArgument + "=", StringComparison.Ordinal))
                {
                    deny.AddRange(OperationPolicyBuilder.SplitArgument(argument.Substring(DenyArgument.Length + 1)));
                }
                else if (argument == DenyArgument && i + 1 < commandLine.Count)
                {
                    deny.AddRange(OperationPolicyBuilder.SplitArgument(commandLine[++i]));
                }
            }
            return new ProjectOperationPolicy(OperationsProjectSettings.ProjectConfigDir, readOnly, deny);
        }
    }
}
