namespace ZenEngineSelection
{
    /// <summary>
    /// 個人の側のフォルダ(既定 %LOCALAPPDATA%\Zen)。<c>Engines.json</c> と共有の選択ツール(<c>Bin\</c>)を置く。
    /// 別の場所を使うとき(テスト・スクリプト)は、呼び手がコマンドライン引数で明示して <see cref="EngineRegistry"/> 等へ渡す
    /// (独自の環境変数で切り替えない = コマンド行に残る)。
    /// </summary>
    public static class LocalAppDir
    {
        public static string Default()
        {
            string local = Environment.GetFolderPath(Environment.SpecialFolder.LocalApplicationData);
            if (string.IsNullOrEmpty(local))
            {
                throw new EngineSelectionException(
                    "ユーザーのローカルデータフォルダ(%LOCALAPPDATA%)が取れません。--local-app-dir <dir> で場所を指定してください。");
            }
            return Path.Combine(local, "Zen");
        }
    }
}
