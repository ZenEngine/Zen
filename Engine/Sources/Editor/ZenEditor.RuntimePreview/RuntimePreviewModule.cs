using Microsoft.Extensions.DependencyInjection;
using ZenEditor.Core.Modules;

namespace ZenEditor.RuntimePreview
{
    /// <summary>
    /// ランタイムプレビュー基盤の自己登録。<see cref="AssetPreviewService"/> はここで登録し、
    /// アセット固有の消費者(StaticMesh ビューア/Prefab エディタ等)は各モジュールが ctor 注入で受け取る。
    /// <see cref="IRuntimeHost"/> の実装はランタイム埋め込みの所有者(App)が登録する。
    /// </summary>
    [Module(ModuleKind.Editor)]
    public sealed class RuntimePreviewModule : IModule
    {
        public void RegisterServices(IServiceCollection services)
        {
            services.AddSingleton<AssetPreviewService>();
            // 機能エディタ向けの viewport 操作契約。RuntimeChannel はここで包み、外へ出さない。
            services.AddSingleton<IPreviewCommands>(sp => new RuntimePreviewCommands(sp.GetRequiredService<Ipc.RuntimeChannel>()));
            // C# スクリプトのランタイム操作(デバッガの起動)。同じく RuntimeChannel を外へ出さない。
            services.AddSingleton<IRuntimeScriptCommands>(sp => new RuntimeScriptCommands(sp.GetRequiredService<Ipc.RuntimeChannel>()));
            // UI レイアウトのライブプレビュー(送信 + 出来事の受信)。解決はプレビューを開くときだけ。
            services.AddSingleton<IUiLayoutPreviewChannel>(sp => new RuntimeUiLayoutPreviewChannel(sp.GetRequiredService<Ipc.RuntimeChannel>()));
        }
    }
}
