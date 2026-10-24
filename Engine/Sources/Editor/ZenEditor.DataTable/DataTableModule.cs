using Microsoft.Extensions.DependencyInjection;
using ZenEditor.Core.Assets;
using ZenEditor.Core.Modules;

namespace ZenEditor.DataTable
{
    /// <summary>DataTable ドメインのモジュール。型レジストリへの自己登録(<see cref="DataTableContribution"/>)を行う。</summary>
    [Module(ModuleKind.Runtime)]
    public sealed class DataTableModule : IModule
    {
        public void RegisterServices(IServiceCollection services)
        {
            services.AddSingleton<IModuleContribution, DataTableContribution>();
        }
    }

    /// <summary>DataTable 型('DTBL')を中央レジストリへ自己登録する貢献。factory 付きなので "New Asset" に出る。cook は未実装。</summary>
    public sealed class DataTableContribution : IModuleContribution
    {
        private readonly IAssetTypeRegistry _types;
        private readonly IDataTableRowStructPicker? _picker;

        /// <param name="picker">エディタ側が登録する行構造体ピッカー(ヘッドレスでは null = 無対話)。</param>
        public DataTableContribution(IAssetTypeRegistry types, IDataTableRowStructPicker? picker = null)
        {
            _types = types;
            _picker = picker;
        }

        public void Contribute()
        {
            _types.RegisterType(new AssetTypeDescriptor
            {
                Type = typeof(DataTableAsset),
                DisplayName = "Data Table",
                AccentColor = "#3E8AC0",
                Factory = new DataTableFactory(_picker),
            });
        }
    }
}
