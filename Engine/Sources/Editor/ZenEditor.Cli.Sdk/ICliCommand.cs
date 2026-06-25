namespace ZenEditor.Cli.Sdk
{
    /// <summary>
    /// CLI コマンドの契約。依存はコンストラクタ注入、引数/オプションは属性付きプロパティに束縛され、
    /// 本メソッドが実行される(System.CommandLine の組み立て/束縛はソースジェネレータが行う)。
    /// </summary>
    public interface ICliCommand
    {
        /// <summary>コマンド本体。終了コードを返す。</summary>
        int Execute();
    }
}
