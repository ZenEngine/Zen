using Microsoft.Extensions.DependencyInjection;
using ZenEditor.Core.Assets;
using ZenEditor.Core.Modules;

namespace ZenEditor.Prefab.Integration
{
    /// <summary>Prefab ドメインを本体へ組み込むモジュール(DI 構築前)。</summary>
    [Module(ModuleKind.Editor)]
    public sealed class PrefabModule : IModule
    {
        public void RegisterServices(IServiceCollection services)
        {
            services.AddSingleton<IModuleContribution, PrefabContribution>();

            // Prefab 資産の同期読込(マージが読込/保存の途中で走るため)。
            services.AddSingleton<PrefabSource>();
            services.AddSingleton<IPrefabSource>(sp => sp.GetRequiredService<PrefabSource>());

            // ドキュメント拡張として登録すると、レベルを開いた EntityDocument が
            // hydrate/capture の正しい位相でこれを呼ぶ(Core は Prefab を知らないまま)。
            services.AddSingleton<PrefabLevelExtension>();
            services.AddSingleton<IEntityDocumentExtension>(sp => sp.GetRequiredService<PrefabLevelExtension>());

            // テンプレート保存 → 配置済みインスタンスへの伝播(レベルを開き直さない)。
            services.AddSingleton<PrefabInstanceService>();
        }
    }
}
