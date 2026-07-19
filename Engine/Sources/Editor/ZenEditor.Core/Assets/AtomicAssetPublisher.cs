using System;
using System.IO;
using System.Threading;

namespace ZenEditor.Core.Assets
{
    /// <summary>
    /// cook 成果物のアトミック公開(AssetSystemV2 §6 実行規律の部品)。
    ///
    /// cooker には最終パスと同一ディレクトリの一時ファイルへ書かせ、検証後に atomic rename で
    /// 置き換える。途中クラッシュ・cook 失敗・検証失敗のどの場合でも**旧成果物が必ず残り**、
    /// 「半分書けた cooked をランタイムが読む」窓が存在しない。
    /// 同一ボリューム内 rename 前提(temp は必ず final の隣に作る)。
    /// </summary>
    public static class AtomicAssetPublisher
    {
        /// <summary>最終パスの隣(同一ボリューム)に一意な一時パスを作る。</summary>
        public static string MakeTempPath(string finalPath) =>
            finalPath + ".cooking-" + Guid.NewGuid().ToString("N");

        /// <summary>
        /// temp → final を atomic rename で公開する。final を開いている読み手(ランタイムのロード中)が
        /// いる短い窓は共有違反になり得るため少数回リトライする。失敗時は temp を削除し、
        /// final(旧世代)はそのまま残る。
        /// </summary>
        public static bool TryPublish(string tempPath, string finalPath, out string? error)
        {
            error = null;
            if (!File.Exists(tempPath))
            {
                error = $"temp output missing: {tempPath}";
                return false;
            }

            const int maxAttempts = 5;
            for (int attempt = 1; ; ++attempt)
            {
                try
                {
                    File.Move(tempPath, finalPath, overwrite: true);
                    return true;
                }
                catch (IOException) when (attempt < maxAttempts)
                {
                    Thread.Sleep(20 * attempt); // 読み手がファイルを閉じるのを待って再試行
                }
                catch (Exception ex)
                {
                    error = $"publish failed: {ex.Message}";
                    TryDelete(tempPath);
                    return false;
                }
            }
        }

        /// <summary>一時ファイルの後始末(失敗経路用。消せなくても致命ではないので握りつぶす)。</summary>
        public static void TryDelete(string path)
        {
            try
            {
                if (File.Exists(path))
                {
                    File.Delete(path);
                }
            }
            catch (IOException)
            {
            }
            catch (UnauthorizedAccessException)
            {
            }
        }
    }
}
