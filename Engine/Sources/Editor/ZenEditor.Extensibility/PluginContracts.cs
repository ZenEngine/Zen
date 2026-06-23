namespace ZenEditor.Extensibility
{
    /// <summary>
    /// DI 構築後に、エディタの拡張ポイント（コマンド/キーマップ/メニュー/各種レジストリ）へ登録する単位。
    /// 必要な依存は<b>コンストラクタ注入</b>で受け取る（サービスロケータは持たない）。
    /// composition root が <c>IEnumerable&lt;IEditorContribution&gt;</c> を列挙して <see cref="Contribute"/> を一度ずつ呼ぶ。
    /// 機能ごとに1実装（ContentBrowser/Outliner/…）に分けるのが基本。
    ///
    /// サービス登録(プラグインの入口)は <c>ZenEditor.Core.Modules.IModule</c> に統一。
    /// プラグインは <c>IModule.RegisterServices</c> で <c>AddSingleton&lt;IEditorContribution, T&gt;()</c> する。
    /// </summary>
    public interface IEditorContribution
    {
        void Contribute();
    }
}
