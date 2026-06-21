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

        /// <summary>ランタイム発のプロパティ変更(instance_id, property, 生 proto 値)。ブリッジがデコードする。</summary>
        public event Action<long, string, PropertyValue>? PropertyChangedReceived;

        public override Task<SelectedItemsResponse> SelectedItems(SelectedItemsRequest request, ServerCallContext context)
        {
            // 空実装。受信した ID をイベントで通知だけする。
            SelectionReceived?.Invoke(request.Ids.ToList());
            return Task.FromResult(new SelectedItemsResponse());
        }

        public override Task<PropertyChangedResponse> PropertyChanged(PropertyChangedRequest request, ServerCallContext context)
        {
            PropertyChangedReceived?.Invoke(request.InstanceId, request.Property, request.Value);
            return Task.FromResult(new PropertyChangedResponse());
        }

        /// <summary>ランタイム発のインスタンス生成(instance_id, type_name, 初期値マップ)。</summary>
        public event Action<InstanceCreatedRequest>? InstanceCreatedReceived;

        /// <summary>ランタイム発のインスタンス破棄(instance_id)。</summary>
        public event Action<long>? InstanceDestroyedReceived;

        public override Task<InstanceAck> InstanceCreated(InstanceCreatedRequest request, ServerCallContext context)
        {
            InstanceCreatedReceived?.Invoke(request);
            return Task.FromResult(new InstanceAck());
        }

        public override Task<InstanceAck> InstanceDestroyed(InstanceDestroyedRequest request, ServerCallContext context)
        {
            InstanceDestroyedReceived?.Invoke(request.InstanceId);
            return Task.FromResult(new InstanceAck());
        }
    }
}
