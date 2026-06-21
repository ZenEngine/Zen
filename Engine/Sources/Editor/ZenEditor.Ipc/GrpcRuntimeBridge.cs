using ZenEditor.Reflection;
using ZenEditor.Reflection.Runtime;
using RPropertyValue = ZenEditor.Reflection.PropertyValue;
using Proto = ZenEditor.Ipc.Protocol;

namespace ZenEditor.Ipc
{
    /// <summary>
    /// <see cref="IRuntimeBridge"/> の gRPC 実装。<see cref="RuntimeIpc"/>(エディタ⇔ランタイム接続)をラップする。
    ///  - 送信: <see cref="RuntimeIpc"/> の各 RPC(editor→runtime、ベストエフォート/投げっぱなし)。
    ///  - 受信: エディタ側サーバ(<see cref="EditorNotificationsServiceImpl"/>)のイベントを購読し、デコードして発火。
    /// 初期値/プロパティの struct/array をデコードするため任意で <see cref="TypeRegistry"/>(RuntimeType カタログ)を渡す。
    /// </summary>
    public sealed class GrpcRuntimeBridge : IRuntimeBridge, IDisposable
    {
        private readonly RuntimeIpc _ipc;
        private readonly TypeRegistry? _types;

        public GrpcRuntimeBridge(RuntimeIpc ipc, TypeRegistry? types = null)
        {
            _ipc = ipc;
            _types = types;
            _ipc.Notifications.PropertyChangedReceived += OnPropertyChanged;
            _ipc.Notifications.InstanceCreatedReceived += OnInstanceCreated;
            _ipc.Notifications.InstanceDestroyedReceived += OnInstanceDestroyed;
        }

        // ---- プロパティ同期 ----

        public event Action<long, string, RPropertyValue>? Received;

        public void Send(long handle, string property, RPropertyValue value) =>
            _ = _ipc.SetPropertyAsync(handle, property, PropertyValueCodec.Encode(value));

        private void OnPropertyChanged(long handle, string property, Proto.PropertyValue proto)
        {
            if (PropertyValueCodec.Decode(proto) is { } value)
            {
                Received?.Invoke(handle, property, value);
            }
        }

        // ---- ライフサイクル ----

        public event Action<long, string, StructValue>? InstanceCreated;
        public event Action<long>? InstanceDestroyed;

        public void SendCreate(long handle, string typeName, StructValue initial)
        {
            var req = new Proto.CreateInstanceRequest { InstanceId = handle, TypeName = typeName };
            PropertyValueCodec.EncodeFields(initial, req.Values);
            _ = _ipc.CreateInstanceAsync(req);
        }

        public void SendDestroy(long handle) => _ = _ipc.DestroyInstanceAsync(handle);

        private void OnInstanceCreated(Proto.InstanceCreatedRequest req)
        {
            ZnClass? cls = _types?.FindClass(req.TypeName);
            StructValue values = PropertyValueCodec.DecodeFields(req.Values, cls, _types);
            InstanceCreated?.Invoke(req.InstanceId, req.TypeName, values);
        }

        private void OnInstanceDestroyed(long handle) => InstanceDestroyed?.Invoke(handle);

        public void Dispose()
        {
            _ipc.Notifications.PropertyChangedReceived -= OnPropertyChanged;
            _ipc.Notifications.InstanceCreatedReceived -= OnInstanceCreated;
            _ipc.Notifications.InstanceDestroyedReceived -= OnInstanceDestroyed;
        }
    }
}
