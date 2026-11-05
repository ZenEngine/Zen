using System;
using System.Collections.Generic;

namespace ZenEditor.Operations.Contracts
{
    //--- エディタコマンド(メニュー/ショートカット相当)とランタイムコンソール。---

    /// <summary><c>zen command list</c> — 外部から実行できるコマンド(<c>ExternallyInvocable</c>)の一覧と現在の CanExecute。</summary>
    [Operation("command.list", Description = "List editor commands that may be invoked externally, with their current enabled state",
        Target = OperationTarget.Editor, ReadOnly = true, Affinity = ThreadAffinity.Main, TimeoutSeconds = 10)]
    public sealed record CommandListRequest : IOperationRequest<CommandListResponse>
    {
        [Option("all", Description = "Include commands that are not externally invocable (listed as unavailable)")]
        public bool All { get; init; }
    }

    public sealed record CommandDto(string Id, string Title, string Category, bool ExternallyInvocable, bool CanExecute);

    public sealed record CommandListResponse(IReadOnlyList<CommandDto> Commands) : IHasSummary
    {
        public string Summary
        {
            get
            {
                var lines = new List<string>(Commands.Count);
                foreach (CommandDto c in Commands)
                {
                    lines.Add($"{(c.ExternallyInvocable ? (c.CanExecute ? "[x]" : "[-]") : "[ ]")} {c.Id,-32} {c.Title} ({c.Category})");
                }
                lines.Add("[x]=invocable now, [-]=invocable but disabled, [ ]=not externally invocable");
                return string.Join(Environment.NewLine, lines);
            }
        }
    }

    /// <summary><c>zen command invoke &lt;id&gt;</c> — <c>ExternallyInvocable</c> なコマンドを実行する(GUI と同じ経路=undo 統合済)。</summary>
    [Operation("command.invoke", Description = "Invoke an externally invocable editor command by id (same path as the menu/shortcut)",
        Target = OperationTarget.Editor, ReadOnly = false, Affinity = ThreadAffinity.Main, TimeoutSeconds = 30)]
    public sealed record CommandInvokeRequest : IOperationRequest<CommandInvokeResponse>
    {
        [Argument(Description = "Command id (see `zen command list`)")]
        public string Id { get; init; } = string.Empty;
    }

    public sealed record CommandInvokeResponse(string Id, bool Invoked) : IHasSummary
    {
        public string Summary => Invoked ? $"Invoked {Id}." : $"{Id} was not invoked.";
    }

    /// <summary><c>zen console exec &lt;line&gt;</c> — ランタイムのコンソールコマンド/CVar を実行し、結果文字列を requestId 相関で返す。</summary>
    [Operation("console.exec", Description = "Execute a runtime console command or cvar (e.g. \"r.MaxFPS 60\") and return its result",
        Target = OperationTarget.Editor, ReadOnly = false, Affinity = ThreadAffinity.Any, TimeoutSeconds = 15)]
    public sealed record ConsoleExecRequest : IOperationRequest<ConsoleExecResponse>
    {
        [Argument(Description = "Console line, e.g. \"r.MaxFPS\" or \"viewport.grid 1\"")]
        public string Line { get; init; } = string.Empty;
    }

    public sealed record ConsoleExecResponse(string Line, bool Ok, string Text) : IHasSummary
    {
        public string Summary => Text.Length > 0 ? Text : (Ok ? "(ok)" : "(failed)");
    }
}
