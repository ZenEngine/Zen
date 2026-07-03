using Avalonia.Threading;
using ZenEditor.Core.Modules;
using ZenEditor.Core.Services;
using ZenEditor.Core.Sync;
using ZenEditor.Extensibility;
using ZenEditor.Ipc;

namespace ZenEditor.App.Plugins.Contributions
{
    /// <summary>
    /// シーンを開く/切り替えるたびに、その編集セッションを <see cref="SceneSyncService"/> の同期対象に接続する。
    /// transport は DI で注入され、App では RuntimeChannel 経由で実ランタイムへ送る。
    /// </summary>
    internal sealed class SceneSyncContribution : IModuleContribution
    {
        private readonly ISceneService _scene;
        private readonly SceneSyncService _sync;
        private readonly RuntimeChannel _runtime;

        public SceneSyncContribution(ISceneService scene, SceneSyncService sync, RuntimeChannel runtime)
        {
            _scene = scene;
            _sync = sync;
            _runtime = runtime;
        }

        public void Contribute()
        {
            _scene.ActiveSceneChanged += OnActiveSceneChanged;
            _runtime.RuntimeConnected += OnRuntimeConnected;
        }

        private void OnActiveSceneChanged()
        {
            AttachActiveScene();
        }

        private void OnRuntimeConnected()
        {
            Dispatcher.UIThread.Post(AttachActiveScene);
        }

        private void AttachActiveScene()
        {
            if (_scene.ActiveDocument is { } document)
            {
                _sync.Attach(document); // 同期対象を差し替え + 初期スナップショット送信
            }
        }
    }
}
