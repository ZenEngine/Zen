using System.Collections.Generic;

namespace ZenEditor.Operations
{
    /// <summary>
    /// 1 つの対象の変更(変更前後の値。AgentOperations.md §1、Operations.md §6f.2)。<see cref="Asset"/> = 仮想パス、
    /// <see cref="Object"/> = アセットの中の場所(<c>object</c> の正規形。本体は空)。アセットを別の欄に持つので、複数のアセットの差分を
    /// 合成しても、どのアセットの <c>e12/c3</c> かが残る。
    /// </summary>
    public sealed record OperationChangeEntry(string Kind, string Asset, string Object, IReadOnlyDictionary<string, OperationFieldChange> Fields);

    public sealed record OperationFieldChange(object? Before, object? After);

    /// <summary>書き込み op の応答に載る変更の記録(envelope の <c>change</c>)。</summary>
    public sealed record OperationChange(bool WouldChange, IReadOnlyList<OperationChangeEntry> Affected);

    /// <summary>
    /// 書き込み op の response が実装する: 何が変わったか(dryRun なら何が変わるか)。CLI の envelope と JSON-RPC の応答が
    /// <c>change</c> として出す(AgentOperations.md §1)。
    /// </summary>
    public interface IHasChange
    {
        OperationChange? Change { get; }
    }
}
