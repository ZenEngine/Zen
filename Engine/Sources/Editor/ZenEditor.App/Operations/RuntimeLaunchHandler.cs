using System;
using System.Linq;
using System.Threading.Tasks;
using ZenEditor.App.Viewport;
using ZenEditor.Core.Assets;
using ZenEditor.Ipc;
using ZenEditor.Operations;
using ZenEditor.Operations.Contracts;

namespace ZenEditor.App.Operations
{
    /// <summary>
    /// <c>runtime.launch</c>: シェルフの「Standalone Game で起動」と同じサービスで cook → 起動し、
    /// 発行した LaunchId で名乗る接続が来るまで待つ(自分が起動したゲームは接続時に自動で操作対象になる)。
    /// 以後 console.exec / viewport.screenshot / game.* はそのゲームへ届き、<c>console exec app.quit</c> で止められる。
    /// </summary>
    internal sealed class RuntimeLaunchHandler(StandaloneLaunchService standalone, RuntimeChannel channel, IAssetRegistry registry)
        : IOperationHandler<RuntimeLaunchRequest, RuntimeLaunchResponse>
    {
        public async Task<RuntimeLaunchResponse> HandleAsync(RuntimeLaunchRequest request, OperationContext context)
        {
            AssetId? level = null;
            if (!string.IsNullOrWhiteSpace(request.Level))
            {
                string path = request.Level.Trim();
                if (!path.EndsWith(AssetFile.Extension, StringComparison.OrdinalIgnoreCase))
                {
                    path += AssetFile.Extension;
                }
                if (!registry.TryGetAsset(path, out AssetRecord record))
                {
                    throw new OperationException($"Level not found: {request.Level}", OperationExitCode.InvalidArguments)
                    {
                        Hint = "Pass the virtual path, e.g. /Game/Sponza/PL_Sponza (see `assets find`).",
                    };
                }
                level = record.AssetId;
            }

            StandaloneLaunchResult? launched = await standalone.LaunchAsync(level);
            if (launched == null)
            {
                throw new OperationException(standalone.LastError ?? "Standalone launch failed (see the Output Log).");
            }
            context.Info($"Launched {launched.Slot} (pid {launched.Pid}) for {launched.LevelPath}");
            if (!request.Wait)
            {
                return new RuntimeLaunchResponse(launched.Slot, launched.Pid, launched.LevelPath, false, null);
            }

            // 接続待ち: LaunchId で名乗った接続だけを自分のものとみなす(ポートや「最初に来た接続」で決めない)。
            DateTime deadline = DateTime.UtcNow.AddSeconds(Math.Max(1, request.TimeoutSeconds));
            while (DateTime.UtcNow < deadline)
            {
                context.Cancellation.ThrowIfCancellationRequested();
                RuntimeTarget? target = channel.Targets.FirstOrDefault(t => t.LaunchId == launched.LaunchId && t.IsConnected);
                if (target != null)
                {
                    if (!ReferenceEquals(channel.OperationTarget, target))
                    {
                        channel.SetActiveTarget(target);
                    }
                    return new RuntimeLaunchResponse(launched.Slot, launched.Pid, launched.LevelPath, true, target.SessionId);
                }
                await Task.Delay(250, context.Cancellation);
            }
            throw new OperationException(
                $"{launched.Slot} (pid {launched.Pid}) did not connect within {request.TimeoutSeconds}s.", OperationExitCode.Timeout)
            {
                Hint = "Check the Output Log (LogRuntime) for the runtime's startup errors; `log tail` returns it.",
            };
        }
    }
}
