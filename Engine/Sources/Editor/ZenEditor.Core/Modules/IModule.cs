using Microsoft.Extensions.DependencyInjection;

namespace ZenEditor.Core.Modules
{
    /// <summary>
    /// 機能モジュール（.csproj 単位）が自分の DI サービスを登録するためのエントリ。
    /// Prism の IModule 相当。各モジュールが自分の責務を水平分割して所有する。
    /// </summary>
    public interface IModule
    {
        /// <summary>診断・隔離ログ用の表示名(既定は型名)。外部プラグインは上書き推奨。</summary>
        string Name => GetType().Name;

        /// <summary>このモジュールが提供するサービスを登録する（DI 構築前に全モジュール分が呼ばれる）。</summary>
        void RegisterServices(IServiceCollection services);
    }
}
