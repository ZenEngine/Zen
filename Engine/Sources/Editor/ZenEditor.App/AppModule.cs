using System;
using System.IO;
using Microsoft.Extensions.DependencyInjection;
using ZenEditor.App.ViewModels;
using ZenEditor.App.Viewport;
using ZenEditor.Core;
using ZenEditor.Core.Modules;
using ZenEditor.Core.Sync;
using ZenEditor.UI;
using ZenEditor.AssetTools;
using ZenEditor.Ipc;
using ZenEditor.Reflection;
using ZenEditor.Reflection.Entities;
using ZenEditor.Reflection.Schema;
using ZenEditor.Settings;

namespace ZenEditor.App
{
    /// <summary>ホスト(App)が提供するサービスと拡張基盤を登録するモジュール。</summary>
    [Module(ModuleKind.Editor)]
    public sealed class AppModule : IModule
    {
        public void RegisterServices(IServiceCollection services)
        {
            // 拡張基盤（ホストが所有）。コマンド/キーマップ/文脈キーは中央の単一データ源。
            services.AddSingleton<ICommandRegistry, CommandRegistry>();
            services.AddSingleton<IKeymap, Keymap>();
            services.AddSingleton<IContextKeyService, ContextKeyService>();
            services.AddSingleton<IMenuService, MenuService>();
            services.AddSingleton<IAssetEditorService, AssetEditorService>();
            // アセットのサムネイル(AssetId → JPEG デコード + LRU)。ContentBrowser/マテリアルエディタで共有。
            services.AddSingleton<AssetTools.IThumbnailService, AssetTools.ThumbnailService>();
            // ランタイム描画によるサムネイル生成(StaticMesh/Prefab/Material)。要求口は UI 層の
            // interface、実体は App(Ipc/SceneSync 所有)側。ContentBrowser の自動要求と右クリック
            // コマンドが共有する。
            services.AddSingleton<AssetTools.IThumbnailGenerationService, Services.ThumbnailGenerationService>();

            // リフレクションのスキーマ(Details パネル等で共有する単一インスタンス)。
            // C++ ランタイムが --run=SchemaDump で出力した reflection.schema.json を読み込む。
            // 読めなかった場合、以前はモックへ黙ってフォールバックしていたが、それだと
            // 実スキーマの読み込み失敗に気付けない。将来は IDialogService でユーザーに通知する想定だが、
            // 今は例外を投げて即座に失敗させる。
            services.AddSingleton<TypeRegistry>(_ =>
            {
                if (!File.Exists(EditorPaths.ReflectionSchemaFile))
                {
                    throw new InvalidOperationException(
                        $"リフレクションスキーマを読み込めませんでした: {EditorPaths.ReflectionSchemaFile}。" +
                        "ランタイムで生成してください: " +
                        $"Zen-Entry.exe --run=SchemaDump --out=\"{EditorPaths.ReflectionSchemaFile}\"");
                }
                // C# スクリプト型スキーマ(ランタイム起動時に ZenManaged が出力)は任意のオーバーレイ。
                // あればマージされ、スクリプト型が EntityComponent 派生の ZnClass として Add Component
                // 一覧と詳細パネルに出る(無ければ C++ 型のみで起動)。
                return ReflectionSchemaLoader.LoadFromFileWithOverlay(
                    EditorPaths.ReflectionSchemaFile, EditorPaths.ScriptSchemaFile);
            });
            // スキーマからエンティティ/コンポーネントを生成するファクトリ(Entity メニューが使う)。
            services.AddSingleton<EntityFactory>();

            // 詳細パネルのクラス単位 customization(IDetailCustomization)。宣言的に RegisterServices で
            // 入れる(貢献=Contribute だとパネル VM の初回ビルドに間に合わない)。
            services.AddSingleton<DetailPanel.Customization.IDetailCustomizationRegistration,
                Details.LightComponentDetailsRegistration>();
            // アウトライナーは Core の SceneOutlinerDataSource(ISceneService 駆動)を使う。

            // 設定(TOML)。User 層が書き込み先、Engine/Project 層は読み取り専用の下位層(あれば上書き元)。
            services.AddSingleton<IConfigService>(_ =>
                // User(書込み可)= Project/Saved、Engine = 同梱の既定、Project = Project/Config。
                new ConfigService(
                    Path.Combine(EditorPaths.SavedDir, "UserEditor.toml"),
                    new[]
                    {
                        Path.Combine(EditorPaths.EngineDir, "EngineEditor.toml"),
                        Path.Combine(EditorPaths.ConfigDir, "ProjectEditor.toml"),
                    }));

            // ホスト固有
            services.AddSingleton<RuntimeChannel>(); // ランタイム⇔エディタの生 TCP チャネル
            services.AddSingleton<RuntimeSceneSyncBridge>();
            services.AddSingleton<ISceneSyncBridge>(sp => sp.GetRequiredService<RuntimeSceneSyncBridge>());
            // アセット参照 Guid → ランタイムが読める絶対パス(SceneSync の RegisterAssetPath 用)。
            // material/texture は cook-on-resolve(descriptor の RuntimeUsesCookedOutput 駆動)で cooked パスを返す。
            services.AddSingleton<ISyncAssetPathResolver>(sp => new AssetPathResolver(
                sp.GetRequiredService<Core.Assets.IAssetRegistry>(),
                sp.GetRequiredService<Core.Assets.IContentMount>(),
                sp.GetRequiredService<Core.Assets.IAssetTypeRegistry>(),
                sp.GetRequiredService<Core.Services.ILogService>()));
            services.AddSingleton<ViewportService>();
            // ランタイム PID の提供(VS デバッガアタッチ等)を具象非依存の seam として公開する。
            services.AddSingleton<Core.Services.IRuntimeProcessProvider>(sp => sp.GetRequiredService<ViewportService>());
            services.AddSingleton<PlayModeService>(); // シェルフ ▶/■ のスクリプト play/edit(接続時の edit 落とし含む)
            // ランタイムプレビュー基盤(AssetPreviewService)は ZenEditor.RuntimePreview モジュールが自己登録。
            // App はランタイムプロセスの起動口(IRuntimeHost)だけを提供する(実体 = ViewportService)。
            services.AddSingleton<ZenEditor.RuntimePreview.IRuntimeHost>(
                sp => sp.GetRequiredService<ViewportService>());
            // シーン(FBX)アセット合成(マテリアル復元+メッシュ組み立て)。Import Into Level と
            // コンテンツブラウザ FBX インポート(AssetImportService が遅延解決)の共有パイプライン。
            services.AddSingleton<Core.Assets.ISceneAssetPipeline, SceneAssetPipeline>();
            services.AddTransient<MeshPreviewViewModel>(); // 窓ごとに 1 インスタンス(合成ルートが SessionId を設定)
            // アニメプレビュー(SKEL/ANIM): 受信 fan-out は 1 登録(singleton)、VM は窓ごと。
            services.AddSingleton<AnimationPreviewMessages>();
            services.AddTransient<AnimationPreviewViewModel>();
            services.AddSingleton<ViewportViewModel>();
            services.AddSingleton<LogPanelViewModel>();
            services.AddSingleton<HistoryPanelViewModel>();
            services.AddSingleton<ToastHostViewModel>(); // トーストオーバーレイ(IToastService を購読)
            services.AddSingleton<StatusBarViewModel>(); // 下端ステータスバー(IProgressService を購読)
            services.AddSingleton<MainWindowViewModel>();
        }
    }
}
