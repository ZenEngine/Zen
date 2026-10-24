using Xunit;

namespace ZenEditor.Tests
{
    /// <summary>
    /// 静的 <c>EditorPaths</c>(プロセス唯一の FPaths 相当)を <c>Configure*</c> で書き換えるテストを
    /// 1 コレクションへまとめ、**並列実行させない**(DisableParallelization)。別クラスが並行して
    /// EditorPaths を張り替えると IntermediateDir 等が食い違い、cook キャッシュ/索引/派生キャッシュの
    /// パスが揺れてテストが不安定になるため。
    /// </summary>
    [CollectionDefinition("EditorPaths", DisableParallelization = true)]
    public sealed class EditorPathsCollection
    {
    }
}
