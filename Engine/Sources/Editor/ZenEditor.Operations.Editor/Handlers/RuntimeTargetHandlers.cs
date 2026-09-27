using System;
using System.Collections.Generic;
using System.Linq;
using System.Threading.Tasks;
using ZenEditor.Ipc;
using ZenEditor.Operations.Contracts;

namespace ZenEditor.Operations.Editor.Handlers
{
    /// <summary>RuntimeTarget → DTO(runtime.targets / runtime.select / runtime.launch が同じ形で返す)。</summary>
    internal static class RuntimeTargetDtoMapper
    {
        public static RuntimeTargetDto ToDto(RuntimeTarget target, RuntimeChannel channel) => new(
            target.SessionId,
            target.DisplayName,
            target.Purpose switch
            {
                RuntimeTargetPurpose.EditorViewport => "viewport",
                RuntimeTargetPurpose.Game => "game",
                _ => "runtime",
            },
            target.ProcessId,
            target.IsConnected,
            ReferenceEquals(channel.OperationTarget, target),
            target.IsEditorViewport,
            target.LaunchedByThisEditor,
            target.RuntimeInstanceId,
            target.ProjectDir);

        public static RuntimeTargetsResponse Snapshot(RuntimeChannel channel)
        {
            IReadOnlyList<RuntimeTargetDto> targets = channel.Targets
                .OrderBy(t => t.IsEditorViewport ? 0 : 1).ThenBy(t => t.SessionId)
                .Select(t => ToDto(t, channel))
                .ToArray();
            return new RuntimeTargetsResponse(targets, channel.OperationTarget?.DisplayName ?? "(none)");
        }
    }

    /// <summary><c>runtime.targets</c> — 接続中のランタイム一覧と操作対象。</summary>
    internal sealed class RuntimeTargetsHandler(RuntimeChannel channel)
        : IOperationHandler<RuntimeTargetsRequest, RuntimeTargetsResponse>
    {
        public Task<RuntimeTargetsResponse> HandleAsync(RuntimeTargetsRequest request, OperationContext context)
            => Task.FromResult(RuntimeTargetDtoMapper.Snapshot(channel));
    }

    /// <summary>
    /// <c>runtime.select</c> — 操作対象を選ぶ(シェルフのコンボと同じ状態 = RuntimeChannel.ActiveTarget)。
    /// 一致は名前(大文字小文字無視)/ pid / session id / RuntimeInstanceId のいずれか。複数一致は候補を列挙して失敗
    /// (RuntimeTargets.md §8「候補が複数なら選ばずにエラー」)。
    /// </summary>
    internal sealed class RuntimeSelectHandler(RuntimeChannel channel)
        : IOperationHandler<RuntimeSelectRequest, RuntimeSelectResponse>
    {
        public Task<RuntimeSelectResponse> HandleAsync(RuntimeSelectRequest request, OperationContext context)
        {
            string key = request.Target.Trim();
            if (key.Length == 0)
            {
                throw new OperationException("Target is required (name, pid, session id, instance id, or `editor`).", OperationExitCode.InvalidArguments);
            }
            if (key.Equals("editor", StringComparison.OrdinalIgnoreCase))
            {
                channel.SetActiveTarget(null);
                RuntimeTarget? viewport = channel.EditorViewportTarget;
                if (viewport == null)
                {
                    throw new OperationException("Selected the embedded viewport, but it is not connected.", OperationExitCode.EditorNotConnected);
                }
                return Task.FromResult(new RuntimeSelectResponse(RuntimeTargetDtoMapper.ToDto(viewport, channel)));
            }

            List<RuntimeTarget> matches = channel.Targets.Where(t => Matches(t, key)).ToList();
            if (matches.Count == 0)
            {
                string available = string.Join(", ", channel.Targets.Select(t => $"{t.DisplayName} (pid {t.ProcessId}, session {t.SessionId})"));
                throw new OperationException($"No runtime target matches '{key}'. Available: {(available.Length == 0 ? "(none)" : available)}",
                    OperationExitCode.InvalidArguments)
                {
                    Hint = "Run `runtime targets` to list candidates, or `runtime launch` to start a standalone game.",
                };
            }
            if (matches.Count > 1)
            {
                string candidates = string.Join(", ", matches.Select(t => $"{t.DisplayName} (pid {t.ProcessId}, session {t.SessionId})"));
                throw new OperationException($"'{key}' matches {matches.Count} targets: {candidates}. Use the pid or session id.",
                    OperationExitCode.InvalidArguments);
            }
            RuntimeTarget chosen = matches[0];
            channel.SetActiveTarget(chosen);
            if (!chosen.IsConnected)
            {
                context.Warning($"Selected '{chosen.DisplayName}' but it is disconnected; runtime operations will fail until it reconnects.");
            }
            return Task.FromResult(new RuntimeSelectResponse(RuntimeTargetDtoMapper.ToDto(chosen, channel)));
        }

        private static bool Matches(RuntimeTarget target, string key)
        {
            if (string.Equals(target.DisplayName, key, StringComparison.OrdinalIgnoreCase)
                || string.Equals(target.InstanceName, key, StringComparison.OrdinalIgnoreCase)
                || string.Equals(target.RuntimeInstanceId, key, StringComparison.OrdinalIgnoreCase))
            {
                return true;
            }
            return long.TryParse(key, out long number) && (target.ProcessId == number || target.SessionId == number);
        }
    }
}
