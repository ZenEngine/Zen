using System;
using System.Linq;
using System.Threading.Tasks;
using ZenEditor.Core;
using ZenEditor.Core.Assets;
using ZenEditor.Core.Services;
using ZenEditor.Operations.Contracts;

namespace ZenEditor.Operations.Editor.Handlers
{
    /// <summary><c>editor.status</c>(UI スレッド。ISceneService はスレッド親和性があるため)。</summary>
    internal sealed class EditorStatusHandler(
        EditorOperationsHost host,
        IRuntimeProcessProvider runtime,
        ISceneService scenes,
        IAssetRegistry assets)
        : IOperationHandler<EditorStatusRequest, EditorStatusResponse>
    {
        public Task<EditorStatusResponse> HandleAsync(EditorStatusRequest request, OperationContext context)
        {
            string? scenePath = null;
            if (scenes.ActiveSceneId.IsValid && assets.TryGetAsset(scenes.ActiveSceneId.Value, out AssetRecord record))
            {
                scenePath = record.Path;
            }
            else if (scenes.ActiveDocument != null)
            {
                scenePath = "(unsaved)";
            }

            int? runtimePid = runtime.RuntimeProcessId;
            return Task.FromResult(new EditorStatusResponse(
                Environment.ProcessId,
                EditorPaths.HasProject ? EditorPaths.ProjectDir : string.Empty,
                host.StartedAt,
                runtimePid != null,
                runtimePid,
                scenePath,
                host.Capabilities.OrderBy(c => c, StringComparer.Ordinal).ToArray(),
                host.Catalog.All.Count));
        }
    }

    /// <summary><c>editor.shutdown</c>(UI スレッド)。</summary>
    internal sealed class EditorShutdownHandler(IEditorLifetime lifetime)
        : IOperationHandler<EditorShutdownRequest, EditorShutdownResponse>
    {
        public Task<EditorShutdownResponse> HandleAsync(EditorShutdownRequest request, OperationContext context)
            => Task.FromResult(new EditorShutdownResponse(lifetime.RequestShutdown()));
    }
}
