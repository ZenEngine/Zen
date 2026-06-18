using Microsoft.Extensions.DependencyInjection;

namespace ZenEditor.Extensibility
{
    /// <summary>
    /// エディタ拡張プラグインの契約。<see cref="Plugins"/> フォルダの DLL から
    /// 実装型がロードされ、本体機能も同じ契約で登録される（dogfooding）。
    /// </summary>
    public interface IEditorPlugin
    {
        string Name { get; }

        /// <summary>DI 構築前。サービスを登録できる。</summary>
        void RegisterServices(IServiceCollection services);

        /// <summary>DI 構築後。メニュー等の拡張ポイントへ登録する。</summary>
        void Initialize(IEditorHost host);
    }

    /// <summary>プラグインへ公開されるエディタ機能のファサード。</summary>
    public interface IEditorHost
    {
        IServiceProvider Services { get; }
        IMenuService Menus { get; }
    }
}
