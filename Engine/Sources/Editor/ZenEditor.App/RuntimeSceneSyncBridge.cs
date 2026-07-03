using System;
using System.Threading;
using ZenEditor.Core.Sync;
using ZenEditor.Ipc;

namespace ZenEditor.App
{
    internal sealed class RuntimeSceneSyncBridge : ISceneSyncBridge, IDisposable
    {
        private readonly RuntimeChannel _channel;
        private readonly SynchronizationContext? _context;

        public RuntimeSceneSyncBridge(RuntimeChannel channel)
        {
            _channel = channel;
            _context = SynchronizationContext.Current;
            _channel.SceneSyncReceived += OnSceneSyncReceived;
        }

        public event Action<SceneSyncMessage>? Received;

        public void Send(SceneSyncMessage message)
        {
            byte[] payload = SceneSyncCodec.Encode(message);
            _ = _channel.SendSceneSyncAsync(payload);
        }

        private void OnSceneSyncReceived(byte[] payload)
        {
            SceneSyncMessage message;
            try
            {
                message = SceneSyncCodec.Decode(payload);
            }
            catch
            {
                return;
            }

            Action<SceneSyncMessage>? handler = Received;
            if (handler == null)
            {
                return;
            }

            if (_context != null)
            {
                _context.Post(_ => handler(message), null);
            }
            else
            {
                handler(message);
            }
        }

        public void Dispose()
        {
            _channel.SceneSyncReceived -= OnSceneSyncReceived;
        }
    }
}
