namespace ZenEditor.Core.Assets
{
    /// <summary>
    /// cook の対象プロファイル(プラットフォーム/API 軸)。BuildKey の一部(AssetSystemV2 §6)。
    ///
    /// 現状は単一固定だが、**キーに最初から含める**ことで、将来プロファイルを増やしたときに
    /// 「全 cooked が黙って再利用される」事故を構造的に防ぐ(後からキーへ足すと全再 cook になる)。
    /// </summary>
    public static class CookProfile
    {
        public const string Current = "windows-dx12";
    }
}
