using System;
using System.Threading;
using Microsoft.Extensions.DependencyInjection;
using ZenEditor.Core.Services;
using ZenEditor.UndoRedo;
using ZenEditor.Core.Sync;

namespace ZenEditor.Core.Modules
{
    /// <summary>
    /// アセット系ではない汎用エディタサービス(log/toast/selection/undo/scene/session/sync)。
    /// アセット基盤(<see cref="ContentModule"/>)とは別概念なので分離する(旧 CoreModule の一部)。UI 非依存。
    /// </summary>
    public sealed class EditorServicesModule : IModule
    {
        public void RegisterServices(IServiceCollection services)
        {
            // アウトライナーは現在シーン(ISceneService)駆動。シーンを開くと内容が反映される。
            services.AddSingleton<IOutlinerDataSource, SceneOutlinerDataSource>();
            services.AddSingleton<ILogService>(_ => new LogService());
            services.AddSingleton<IUndoRedo>(sp =>
            {
                var history = new UndoRedoHistory();
                ILogService log = sp.GetRequiredService<ILogService>();
                history.ObserverFailed += error =>
                    log.Log(LogLevel.Error, $"Undo/Redo observer failed: {error}", "UndoRedo");
                return history;
            });
            services.AddSingleton<IToastService, ToastService>();
            services.AddSingleton<IProgressService, ProgressService>();
            services.AddSingleton<ISelectionService, SelectionService>();
            // アウトライナー行のダブルクリック(アクティベート)配信。意味付けは購読側(PrefabEditor 等)。
            services.AddSingleton<IEntityActivationService, EntityActivationService>();
            // 開いている編集セッションの id 索引。型に依らない保存(コンテンツブラウザ等)の窓口。
            services.AddSingleton<IAssetSessionRegistry, AssetSessionRegistry>();
            // 開いているレベル・Prefab の文書の id 索引。外からの操作(op)が開いている文書へ当てる窓口。
            services.AddSingleton<IEntityDocumentRegistry, EntityDocumentRegistry>();
            services.AddSingleton<ISceneService, SceneService>();
            // エディタの一時非表示(Outliner の目アイコン)+階層合成の導出。document 外(Undo/Dirty/保存なし)。
            services.AddSingleton<IEntityVisibilityService, EntityVisibilityService>();
            // レベル設定(既定の Experience。GameFramework.md §3)。SceneService が IEnumerable<IEntityDocumentExtension> で拾う。
            services.AddSingleton<Assets.LevelSettingsExtension>();
            services.AddSingleton<Assets.IEntityDocumentExtension>(sp => sp.GetRequiredService<Assets.LevelSettingsExtension>());

            // Core owns the sync model/service. ZenEditor.App replaces this with RuntimeSceneSyncBridge.
            // schema(TypeRegistry)/asset path resolver は上位(App)が登録すれば使われる(無ければコンポーネント
            // 随伴送信を行わない=エンティティ骨格のみの同期にフォールバック)。
            services.AddSingleton<ISceneSyncBridge>(_ => new NoopSceneSyncBridge());
            services.AddSingleton<SceneSyncService>(sp =>
                new SceneSyncService(
                    sp.GetRequiredService<ISceneSyncBridge>(),
                    sp.GetService<ZenEditor.Reflection.TypeRegistry>(),
                    sp.GetService<ISyncAssetPathResolver>(),
                    // UI の SynchronizationContext を渡すと cook-on-resolve がバックグラウンド化される
                    // (レベルオープン時に material/texture の cook で UI が固まらない)。
                    SynchronizationContext.Current,
                    // 進捗ハブ(cook = Slang コンパイル/BC 圧縮 の進行をステータスバーへ)。
                    sp.GetService<IProgressService>(),
                    // 目アイコン(一時非表示)の変更をランタイムへ流す(document 外の状態)。
                    sp.GetService<IEntityVisibilityService>(),
                    // 起動構成(レベル設定 + プロジェクト設定)。プロジェクト設定の読み口は上位(App)が登録すれば使われる。
                    sp.GetService<Assets.LevelSettingsExtension>(),
                    sp.GetService<IGameSettingsSource>()));
        }

        private sealed class NoopSceneSyncBridge : ISceneSyncBridge
        {
            public event Action<SceneSyncMessage>? Received
            {
                add { }
                remove { }
            }

            public void Send(SceneSyncMessage message)
            {
            }
        }
    }
}
