using System;

namespace ZenEditor.Core.Sync
{
    /// <summary>
    /// Editor 端点と Runtime 端点を相互接続する in-process チャネル(同期ループバック)。
    /// 一方の <see cref="ISceneSyncBridge.Send"/> が他方の <see cref="ISceneSyncBridge.Received"/> を直接呼ぶ。
    /// 実トランスポート(gRPC)を差し込むまでの参照接続 + 検証用。
    /// </summary>
    public sealed class InProcessSceneSyncChannel
    {
        private sealed class Endpoint : ISceneSyncBridge
        {
            internal Endpoint Peer = null!;
            public event Action<SceneSyncMessage>? Received;
            public void Send(SceneSyncMessage message) => Peer.Received?.Invoke(message);
        }

        private readonly Endpoint _editor = new();
        private readonly Endpoint _runtime = new();

        public InProcessSceneSyncChannel()
        {
            _editor.Peer = _runtime;
            _runtime.Peer = _editor;
        }

        /// <summary>Editor(SceneSyncService)が使う端点。</summary>
        public ISceneSyncBridge EditorEndpoint => _editor;

        /// <summary>Runtime(RuntimeSceneReplica)が使う端点。</summary>
        public ISceneSyncBridge RuntimeEndpoint => _runtime;
    }
}
