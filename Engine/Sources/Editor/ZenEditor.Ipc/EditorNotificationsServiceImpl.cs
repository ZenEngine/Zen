using Grpc.Core;
using ZenEditor.Ipc.Protocol;

namespace ZenEditor.Ipc
{
    /// <summary>
    /// ランタイム → エディタ通知の受け口。中身は未実装（空）。
    /// 将来、選択変更をアウトライナーへ反映するなどに使う。
    /// </summary>
    public sealed class EditorNotificationsServiceImpl : EditorNotifications.EditorNotificationsBase
    {
        public event Action<IReadOnlyList<ulong>>? SelectionReceived;

        public override Task<SelectedItemsResponse> SelectedItems(SelectedItemsRequest request, ServerCallContext context)
        {
            // 空実装。受信した ID をイベントで通知だけする。
            SelectionReceived?.Invoke(request.Ids.ToList());
            return Task.FromResult(new SelectedItemsResponse());
        }
    }
}
