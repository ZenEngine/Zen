namespace ZenEditor.Core.Assets
{
    /// <summary>
    /// エディタが扱うアセットの最小契約(マーカー)。型は <c>GetType()</c> で扱い、
    /// wire 用 ID への変換は <see cref="AssetTypeKey"/> がシリアライズ境界で行う。
    /// </summary>
    public interface IAsset
    {
        /// <summary>
        /// アセット型の現行版。作り方(import ロジック/出力フォーマット)を変えたら上げる。
        /// 保存時に <see cref="AssetFileHeader.SchemaVersion"/> へ焼き、これが上がった既存アセットは再インポート対象。
        /// </summary>
        int Version => 1;
    }
}
