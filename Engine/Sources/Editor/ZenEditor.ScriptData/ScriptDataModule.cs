using Microsoft.Extensions.DependencyInjection;
using ZenEditor.Core.Assets;
using ZenEditor.Core.Modules;
using ZenEditor.Reflection;
using ZenEditor.ScriptData.Cook;

namespace ZenEditor.ScriptData
{
    /// <summary>ScriptData 資産ドメインのモジュール。型レジストリへの自己登録(<see cref="ScriptDataContribution"/>)を行う。</summary>
    [Module(ModuleKind.Runtime)]
    public sealed class ScriptDataModule : IModule
    {
        public void RegisterServices(IServiceCollection services)
        {
            services.AddSingleton<IModuleContribution, ScriptDataContribution>();
        }
    }

    /// <summary>
    /// ScriptData 型('Zen.ScriptData')を中央レジストリへ自己登録する貢献。factory 付きなので "New Asset" に出る。
    /// ランタイムはソースを読まない → cook 出力(ScriptDataProduct)を登録する。
    /// </summary>
    public sealed class ScriptDataContribution : IModuleContribution
    {
        public const string AccentColor = "#8A6FC4";

        private readonly IAssetTypeRegistry _types;
        private readonly TypeRegistry? _reflection;
        private readonly IScriptDataTypePicker? _picker;

        /// <param name="reflection">スクリプト型を含む型レジストリ(cook の型検査。無い構成では検査しない)。</param>
        /// <param name="picker">エディタ側が登録する型の選択画面(ヘッドレスでは null = 無対話)。</param>
        public ScriptDataContribution(IAssetTypeRegistry types, TypeRegistry? reflection = null, IScriptDataTypePicker? picker = null)
        {
            _types = types;
            _reflection = reflection;
            _picker = picker;
        }

        public void Contribute() => Register(_types, _reflection, _picker);

        /// <summary>登録本体(テストが同じ記述子を使うため公開)。</summary>
        public static void Register(IAssetTypeRegistry types, TypeRegistry? reflection, IScriptDataTypePicker? picker = null)
        {
            types.RegisterType(new AssetTypeDescriptor
            {
                Type = typeof(ScriptDataAsset),
                DisplayName = "Script Data",
                AccentColor = AccentColor,
                Factory = new ScriptDataFactory(picker),
                Cooker = new ScriptDataCooker(types, reflection),
                RuntimeUsesCookedOutput = true,
            });
        }
    }
}
