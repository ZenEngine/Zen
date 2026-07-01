using ZenEditor.Core.Modules;
using ZenEditor.Core.Services;
using ZenEditor.Core.Sync;
using ZenEditor.Extensibility;

namespace ZenEditor.App.Plugins.Contributions
{
    /// <summary>
    /// シーンを開く/切り替えるたびに、その編集セッション(<see cref="ISceneService.ActiveDocument"/>)を
    /// <see cref="SceneSyncService"/> の同期対象に接続し、初期スナップショットを Runtime へ送る。
    /// 既定の transport は in-process ループバック + <see cref="RuntimeSceneReplica"/>(注入で起動させる)。
    /// 実 gRPC bridge を登録すれば、この配線のまま外部 Runtime に繋がる。
    /// </summary>
    internal sealed class SceneSyncContribution : IModuleContribution
    {
        private readonly ISceneService _scene;
        private readonly SceneSyncService _sync;

        public SceneSyncContribution(ISceneService scene, SceneSyncService sync, RuntimeSceneReplica replica)
        {
            _scene = scene;
            _sync = sync;
            // replica は注入により起動(in-process runtime replica が bridge を購読し始める)。保持は不要。
        }

        public void Contribute()
        {
            _scene.ActiveSceneChanged += OnActiveSceneChanged;
        }

        private void OnActiveSceneChanged()
        {
            if (_scene.ActiveDocument is { } document)
            {
                _sync.Attach(document); // 同期対象を差し替え + 初期スナップショット送信
            }
        }
    }
}
