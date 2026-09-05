using Microsoft.Extensions.DependencyInjection;
using ZenEditor.Core.Assets;
using ZenEditor.Core.Modules;

namespace ZenEditor.Prefab.Integration
{
    /// <summary>
    /// Prefab ドメインのデータ層(型登録・cook・同期読込・レベル拡張)。ヘッドレス CLI(<c>zen cook</c>)でも要るので
    /// <see cref="ModuleKind.Runtime"/>(エディタは Runtime+Editor の両方を走査するので両方載る)。
    /// </summary>
    [Module(ModuleKind.Runtime)]
    public sealed class PrefabDataModule : IModule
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
        }
    }

    /// <summary>Prefab ドメインのエディタ層(テンプレート保存 → 配置済みインスタンスへの伝播)。</summary>
    [Module(ModuleKind.Editor)]
    public sealed class PrefabModule : IModule
    {
        public void RegisterServices(IServiceCollection services)
        {
            // テンプレート保存 → 配置済みインスタンスへの伝播(レベルを開き直さない)。
            services.AddSingleton<PrefabInstanceService>();
            // 貢献として列挙されることで起動時に必ず生成される(IAssetManager.Saved の購読が起点)。
            services.AddSingleton<IModuleContribution, PrefabInstanceContribution>();
        }
    }

    /// <summary>PrefabInstanceService を起動時に生成するためだけの貢献(Contribute 自体は何もしない)。</summary>
    public sealed class PrefabInstanceContribution : IModuleContribution
    {
        public PrefabInstanceContribution(PrefabInstanceService instances) => _ = instances;

        public void Contribute()
        {
        }
    }
}
