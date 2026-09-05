using System.Collections.Generic;
using System.Threading.Tasks;
using ZenEditor.App.Viewport;
using ZenEditor.Operations;
using ZenEditor.Operations.Contracts;

namespace ZenEditor.App.Operations
{
    /// <summary><c>viewport.list</c>。ペインの真実は <see cref="ViewportService"/>(App)にあるためハンドラはここ。</summary>
    internal sealed class ViewportListHandler(ViewportService viewports) : IOperationHandler<ViewportListRequest, ViewportListResponse>
    {
        public Task<ViewportListResponse> HandleAsync(ViewportListRequest request, OperationContext context)
        {
            var list = new List<ViewportDto>
            {
                // メイン(sessionId=0)は常に存在。分割時は最大化の対象になり得る。
                new(0, "main", !viewports.IsViewportSplit || viewports.MaximizedPane is -1 or 0, 0, 0, true),
            };
            foreach (ViewportService.SceneViewportPane pane in viewports.ScenePanes)
            {
                list.Add(new ViewportDto((long)pane.SessionId, $"pane{pane.SessionId}", viewports.IsPaneVisible(pane),
                    pane.ViewModeValue, pane.AxisView, pane.ShowGrid));
            }
            return Task.FromResult(new ViewportListResponse(viewports.IsViewportSplit, viewports.MaximizedPane, list));
        }
    }

    internal sealed class ViewportSplitHandler(ViewportService viewports) : IOperationHandler<ViewportSplitRequest, ViewportSplitResponse>
    {
        public Task<ViewportSplitResponse> HandleAsync(ViewportSplitRequest request, OperationContext context)
        {
            if (request.On == request.Off)
            {
                throw new OperationException("Specify exactly one of --on / --off.", OperationExitCode.InvalidArguments);
            }
            viewports.SetViewportSplit(request.On);
            return Task.FromResult(new ViewportSplitResponse(viewports.IsViewportSplit));
        }
    }
}
