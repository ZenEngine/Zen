namespace ZenEditor.Core.Assets
{
    /// <summary>エディタが扱うアセットの最小契約。型の同一性だけを要求する。</summary>
    public interface IAsset
    {
        AssetTypeId Type { get; }
    }
}
