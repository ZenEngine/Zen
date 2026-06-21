namespace ZenEditor.Core.Assets
{
    /// <summary>
    /// 空アセットの新規作成("New > Material" 等)。インポート(ソース→アセット)とは別概念にして、
    /// UE の UFactory が両方を兼ねる責務過多を避ける。型/表示名/アイコンは <see cref="AssetTypeDescriptor"/>
    /// が持つので、ファクトリは「作る」ことだけに専念する。設定が要るものは reflected options で。
    /// </summary>
    public interface IAssetFactory
    {
        /// <summary>作成時設定(親マテリアル選択等)。null は設定なし。</summary>
        object? CreateDefaultOptions();

        IAsset Create(object? options);
    }
}
