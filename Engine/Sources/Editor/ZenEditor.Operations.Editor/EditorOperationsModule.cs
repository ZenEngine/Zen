using Microsoft.Extensions.DependencyInjection;
using ZenEditor.Core.Modules;
using ZenEditor.Operations.Contracts;
using ZenEditor.Operations.Editor.Handlers;
using ZenEditor.Operations.Hosting;

namespace ZenEditor.Operations.Editor
{
    /// <summary>
    /// エディタ側 operation の自己登録。App は DI 構築後に <see cref="EditorOperationsHost.Start"/> を呼ぶだけ。
    /// 新しい operation は契約(ZenEditor.Operations.Contracts)+ここでのハンドラ登録の 2 箇所で完結する。
    /// </summary>
    [Module(ModuleKind.Editor)]
    public sealed class EditorOperationsModule : IModule
    {
        public void RegisterServices(IServiceCollection services)
        {
            services.AddSingleton<EditorOperationsHost>();
            services.AddOperationHandler<EditorStatusRequest, EditorStatusResponse, EditorStatusHandler>();
            services.AddOperationHandler<EditorShutdownRequest, EditorShutdownResponse, EditorShutdownHandler>();
            // 観察系(読み取り専用)。
            services.AddOperationHandler<LogTailRequest, LogTailResponse, LogTailHandler>();
            services.AddOperationHandler<AssetsFindRequest, AssetsFindResponse, AssetsFindHandler>();
            services.AddOperationHandler<SceneDumpRequest, SceneDumpResponse, SceneDumpHandler>();
            services.AddOperationHandler<SelectionGetRequest, SelectionGetResponse, SelectionGetHandler>();
            // ランタイム委譲(requestId 相関)。
            services.AddSingleton<RuntimeRequestBridge>();
            services.AddOperationHandler<ConsoleExecRequest, ConsoleExecResponse, ConsoleExecHandler>();
            // 操作対象の一覧/選択(RuntimeTargets.md §8。シェルフの選択と同じ状態)。起動(runtime.launch)は App 側。
            services.AddOperationHandler<RuntimeTargetsRequest, RuntimeTargetsResponse, RuntimeTargetsHandler>();
            services.AddOperationHandler<RuntimeSelectRequest, RuntimeSelectResponse, RuntimeSelectHandler>();
            services.AddOperationHandler<ViewportScreenshotRequest, ViewportScreenshotResponse, ViewportScreenshotHandler>();
            // 検証ループ(Docs/Design/GameVerificationLoop.md §2): ランタイムの RuntimeOperationSubsystem へ委譲。
            services.AddOperationHandler<GameResetRequest, GameResetResponse, GameResetHandler>();
            services.AddOperationHandler<GameStepRequest, GameStepResponse, GameStepHandler>();
            services.AddOperationHandler<GamePauseRequest, GamePlayStateResponse, GamePauseHandler>();
            services.AddOperationHandler<GameResumeRequest, GamePlayStateResponse, GameResumeHandler>();
            services.AddOperationHandler<GameStateRequest, GameStateResponse, GameStateHandler>();
            services.AddOperationHandler<GameHashRequest, GameHashResponse, GameHashHandler>();
            services.AddOperationHandler<InputInjectRequest, InputInjectResponse, InputInjectHandler>();
            services.AddOperationHandler<PlaytestListRequest, PlaytestListResponse, PlaytestListHandler>();
            services.AddOperationHandler<PlaytestRunRequest, PlaytestRunResponse, PlaytestRunHandler>();
            services.AddOperationHandler<PlaytestCancelRequest, PlaytestCancelResponse, PlaytestCancelHandler>();
            // ユーザー設定(Docs/Design/UserSettings.md §3.4 の 5): ランタイムの C# 側へ委譲。
            services.AddOperationHandler<SettingsDescribeRequest, SettingsJsonResponse, SettingsDescribeHandler>();
            services.AddOperationHandler<SettingsGetRequest, SettingsJsonResponse, SettingsGetHandler>();
            services.AddOperationHandler<SettingsSetRequest, SettingsJsonResponse, SettingsSetHandler>();
            services.AddOperationHandler<SettingsResetRequest, SettingsJsonResponse, SettingsResetHandler>();
        }
    }

    /// <summary>エディタプロセスの寿命操作(App が Avalonia の lifetime で実装)。</summary>
    public interface IEditorLifetime
    {
        /// <summary>通常終了を要求する(未保存確認などは GUI と同じ経路)。受理したら true。</summary>
        bool RequestShutdown();
    }
}
