using Microsoft.Extensions.DependencyInjection;

namespace ZenEditor.Core.Modules
{
    /// <summary>
    /// 機能モジュール（.csproj 単位）が自分の DI サービスを登録するためのエントリ。
    /// Prism の IModule 相当。各モジュールが自分の責務を水平分割して所有する。
    /// </summary>
    public interface IModule
    {
        /// <summary>このモジュールが提供するサービスを登録する（DI 構築前に全モジュール分が呼ばれる）。</summary>
        void RegisterServices(IServiceCollection services);
    }
}
