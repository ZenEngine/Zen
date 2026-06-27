namespace ZenEditor.Core.Modules
{
    /// <summary>
    /// DI 構築後に、生きたレジストリ/サービスへ命令的に配線するモジュールの貢献
    /// (<see cref="IModule.RegisterServices"/>=構築前 と対。エディタ非依存)。依存は ctor 注入で受け取る
    /// (サービスロケータは持たない)。composition root が <c>IEnumerable&lt;IModuleContribution&gt;</c> を
    /// 列挙して <see cref="Contribute"/> を一度ずつ呼ぶ。1モジュール=1コントリビュートを基本とする。
    /// </summary>
    public interface IModuleContribution
    {
        void Contribute();
    }
}
