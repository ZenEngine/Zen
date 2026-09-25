using Avalonia.Threading;
using ZenEditor.Core.Assets;
using ZenEditor.Core.Modules;
using ZenEditor.Core.Services;
using ZenEditor.Core.Sync;
using ZenEditor.UI;
using ZenEditor.Ipc;

namespace ZenEditor.App.Plugins.Contributions
{
    /// <summary>
    /// シーンを開く/切り替えるたびに、その編集セッションを <see cref="SceneSyncService"/> の同期対象に接続する。
    /// transport は DI で注入され、App では RuntimeChannel 経由で実ランタイムへ送る。
    /// また、アセット保存(マテリアル等)をランタイムのホットリロードへ橋渡しする
    /// (保存 → 再 cook → RegisterAssetPath 再送 → ランタイムが evict + 結線引き直し)。
    /// </summary>
    internal sealed class SceneSyncContribution : IModuleContribution
    {
        private readonly ISceneService _scene;
        private readonly SceneSyncService _sync;
        private readonly RuntimeChannel _runtime;
        private readonly IAssetManager _assets;

        public SceneSyncContribution(ISceneService scene, SceneSyncService sync, RuntimeChannel runtime, IAssetManager assets)
        {
            _scene = scene;
            _sync = sync;
            _runtime = runtime;
            _assets = assets;
        }

        public void Contribute()
        {
            _scene.ActiveSceneChanged += OnActiveSceneChanged;
            _runtime.RuntimeConnected += OnRuntimeConnected;
            _assets.Saved += _sync.NotifyAssetSaved;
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
            else
            {
                // レベルが無くても空のスナップショットを送る(ランタイムは受信完了まで Play を待つ。GameFramework.md §4 の 0)。
                _sync.SendEmptySnapshot();
            }
        }
    }
}
