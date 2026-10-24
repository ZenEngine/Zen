using Xunit;

namespace ZenEditor.Tests
{
    /// <summary>
    /// TreeDataGrid の source(<c>FlatTreeDataGridSource</c> / <c>HierarchicalTreeDataGridSource</c>)を作るテストを
    /// 1 コレクションへまとめ、**並列実行させない**(DisableParallelization)。source は選択モデルを作るときに
    /// Avalonia のプロセス共有の弱イベント表(<c>WeakEventHandlerManager</c> の静的 Dictionary・スレッド非安全)へ
    /// 登録するので、別クラスが並行して作ると表が壊れ、どちらかのテストが
    /// "Operations that change non-concurrent collections must have exclusive access" で時々落ちる。
    /// </summary>
    [CollectionDefinition("AvaloniaStatics", DisableParallelization = true)]
    public sealed class AvaloniaStaticsCollection
    {
    }
}
