using Microsoft.Extensions.DependencyInjection;
using ZenEditor.Core.Assets;
using ZenEditor.Core.Modules;
using ZenEditor.Reflection.Entities;
using ZenEditor.Sequence.Cook;

namespace ZenEditor.Sequence
{
    /// <summary>Sequence ドメインのモジュール。型レジストリへの自己登録(<see cref="SequenceContribution"/>)を行う。</summary>
    [Module(ModuleKind.Runtime)]
    public sealed class SequenceModule : IModule
    {
        public void RegisterServices(IServiceCollection services)
        {
            services.AddSingleton<IModuleContribution, SequenceContribution>();
        }
    }

    /// <summary>Sequence 型('SEQN')を中央レジストリへ自己登録する貢献。factory 付きなので "New Asset" に出る。</summary>
    public sealed class SequenceContribution : IModuleContribution
    {
        private readonly IAssetTypeRegistry _types;
        private readonly EntityFactory? _entities;

        /// <param name="entities">スキーマ(TypeRegistry)の持ち主。cook が Property トラックの名前解決に使う(無ければ解決なしで焼く)。</param>
        public SequenceContribution(IAssetTypeRegistry types, EntityFactory? entities = null)
        {
            _types = types;
            _entities = entities;
        }

        public void Contribute()
        {
            _types.RegisterType(new AssetTypeDescriptor
            {
                Type = typeof(SequenceAsset),
                DisplayName = "Sequence",
                AccentColor = "#C08A3E",
                Factory = new SequenceFactory(),
                Cooker = new SequenceCooker(_types, () => _entities?.Registry),
                // ランタイムはソース(ZTFS)を読めない → cook 出力(ZPRB SequenceProduct)を登録する。
                RuntimeUsesCookedOutput = true,
            });
        }
    }
}
