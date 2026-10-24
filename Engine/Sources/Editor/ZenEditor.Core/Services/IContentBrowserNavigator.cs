namespace ZenEditor.Core.Services
{
    /// <summary>
    /// コンテンツブラウザへ「このアセットを表示せよ」と依頼する seam。詳細パネルのアセット参照欄などから呼ぶ。
    /// 実装(ContentBrowser 側)がフォルダ階層をたどって移動し、グリッドで選択して可視域へ ScrollIntoView する。
    /// 疎結合のため詳細パネルは ContentBrowser を直接知らず、このインターフェース越しに依頼する。
    /// </summary>
    public interface IContentBrowserNavigator
    {
        /// <summary>
        /// 指定アセット(仮想パス。例 <c>/Sponza/sponza_00.znasset</c>)を含むフォルダへ移動し、
        /// グリッドで選択して可視域へスクロールする。見つからなければ何もしない(ベストエフォート)。
        /// </summary>
        void RevealAsset(string assetVirtualPath);
    }
}
