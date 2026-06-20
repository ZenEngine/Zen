using System;

namespace ZenEditor.Core.Assets
{
    /// <summary>
    /// 空アセットの新規作成("New > Material" 等)。インポート(ソース→アセット)とは別概念にして、
    /// UE の UFactory が両方を兼ねる責務過多を避ける。設定が要るものは reflected options で。
    /// </summary>
    public interface IAssetCreator
    {
        AssetTypeId Type { get; }

        /// <summary>New メニュー等での表示名。</summary>
        string DisplayName { get; }

        /// <summary>作成時設定(親マテリアル選択等)。null は設定なし。</summary>
        object? CreateDefaultOptions();

        IAsset Create(object? options, IServiceProvider? services);
    }
}
