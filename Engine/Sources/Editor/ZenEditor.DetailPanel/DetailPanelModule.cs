using Microsoft.Extensions.DependencyInjection;
using ZenEditor.Core.Assets;
using ZenEditor.Core.Modules;
using ZenEditor.Core.Services;
using ZenEditor.DetailPanel.Integration;
using ZenEditor.DetailPanel.ViewModels;

namespace ZenEditor.DetailPanel
{
    /// <summary>Details パネルの ViewModel・共有プロパティ編集子レジストリ・貢献を登録するモジュール。</summary>
    [Module(ModuleKind.Editor)]
    public sealed class DetailPanelModule : IModule
    {
        public void RegisterServices(IServiceCollection services)
        {
            // アセット参照ピッカー(共有・単一構築)。ここが唯一の composition root — 窓系エディタ
            // (Prefab / Material)もこの 1 個を注入で受け取る。GetRequiredService で解決するので、
            // 依存(索引/型/ナビゲータ/サムネ)の登録漏れは初回解決=起動時に例外で気づける。
            // 呼び出し側での new(サービス欠けの野良構築)は「Show in Content Browser が静かに消える」
            // 事故の温床なので禁止(ctor から既定引数も撤去済み)。
            services.AddSingleton<AssetReferencePropertyEditor>(sp => new AssetReferencePropertyEditor(
                sp.GetRequiredService<IAssetRegistry>(),
                sp.GetRequiredService<IAssetTypeRegistry>(),
                sp.GetRequiredService<IContentBrowserNavigator>(),
                sp.GetRequiredService<ZenEditor.AssetTools.IThumbnailService>(),
                // 生成サービスは App 層が登録する(ヘッドレス/テストでは未登録 = null で「要求しない」)。
                sp.GetService<ZenEditor.AssetTools.IThumbnailGenerationService>(),
                sp.GetRequiredService<ZenEditor.AssetTools.IAssetEditorService>(),
                sp.GetRequiredService<ILogService>()));

            // 詳細パネル共有のプロパティ編集子レジストリ。アセット参照ピッカーを差しておくことで、
            // C++ reflection の ResourceRef(TResourcePtr<T> / TResourceId<T>)/ C# の HardAssetId<T> /
            // SoftAssetId<T> フィールドがアセットピッカーになる。
            // DetailPanelViewModel は IPropertyEditorRegistry を DI 注入で受け取る(未登録なら自前生成にフォールバック)。
            services.AddSingleton<IPropertyEditorRegistry>(sp =>
            {
                // 画面スポイトはプラットフォームモジュール(Windows)が登録する。無ければボタンが出ないだけ。
                var registry = new PropertyEditorRegistry(sp.GetService<ZenEditor.Controls.IScreenColorProvider>());
                registry.RegisterEditor(sp.GetRequiredService<AssetReferencePropertyEditor>().Create);
                // オブジェクト参照(C++ の EntityHandle / ComponentHandle / TComponentHandle<T>)のピッカー。
                // ISceneService は「どのドキュメントか」を Undo 履歴から引けなかったときのフォールバック(ヘッドレスでは null)。
                registry.RegisterEditor(new SceneObjectRefPropertyEditor(sp.GetService<ISceneService>()).Create);
                // 型参照(C# SubclassOf<T> / C++ TSubclassOf<T>)の選択欄。候補は型制約の派生で作れる型。
                registry.RegisterEditor(new TypeReferencePropertyEditor().Create);
                // 上位モジュールのドメイン型(カーブ等)の編集子。組み込みの後で登録順に呼ぶ。
                foreach (IPropertyEditorRegistration registration in sp.GetServices<IPropertyEditorRegistration>())
                {
                    registration.Register(registry);
                }
                return registry;
            });
            // クラス単位のレイアウト customization(IDetailCustomization)。登録は各モジュールが
            // RegisterServices で IDetailCustomizationRegistration を DI へ入れる(宣言的)。
            // IModuleContribution で後から入れる方式は不可 — パネル VM は解決された瞬間に初回ビルドするが、
            // contribution の実行はその後(初回描画に反映されない)。
            services.AddSingleton<Customization.IDetailCustomizationRegistry>(sp =>
                new Customization.DetailCustomizationRegistry(
                    sp.GetService<ZenEditor.Reflection.TypeRegistry>(),
                    sp.GetServices<Customization.IDetailCustomizationRegistration>()));
            services.AddSingleton<DetailPanelViewModel>();

            // 詳細パネル機能の配線はこのモジュールが所有する(1 機能 = 自前の貢献)。
            services.AddSingleton<IModuleContribution, DetailsContribution>();          // 値のコピー/ペースト
            services.AddSingleton<IModuleContribution, DetailPanelRefreshContribution>(); // document 編集(Undo 含む)→ パネル反映
        }
    }
}
