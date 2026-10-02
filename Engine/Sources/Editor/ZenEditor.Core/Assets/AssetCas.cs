using System;
using System.IO;
using ZenEditor.Core.Diagnostics;

namespace ZenEditor.Core.Assets
{
    /// <summary>
    /// 内容アドレスの bulk チャンクストア(CAS。AssetSystemV2 §6 の「ChunkId=ContentHash」布石の実装)。
    /// cooked product の bulk チャンクをファイル内へ連結する代わりに、product と**同じディレクトリ**の
    /// <c>cas/&lt;hash&gt;.bin</c> へ置き、チャンク行は <see cref="BulkChunkKind.ContentHash"/> で参照する。
    ///
    /// 目的 = 重複排除: 同一バイト列(例: 親と同じ DXIL を焼くマテリアルインスタンス群)は
    /// 何個の product から参照されても**ディスク上 1 ファイル**になる。ハッシュ命名+
    /// write-if-absent なので書き込みは冪等・並行安全(温かいストアへの再 cook は I/O ゼロ)。
    ///
    /// 規約:
    ///  - ハッシュ = <see cref="AssetHash"/>(xxHash128)。チャンク行の 32B hash 欄には先頭 16B に
    ///    格納し残りゼロ(欄は将来の 256bit 用に広い。C++ 読み手 AssetFile.cpp と同一規約)。
    ///  - ストアの場所は **product ファイルからの相対**(sibling の <c>cas/</c>)。ディレクトリごと
    ///    移動すれば成立する = relocatable。GC(参照されない blob の掃除)は未実装 —
    ///    Intermediate/Cooked を丸ごと消せば整合的に空になる。**cas/ だけを消すと** product が
    ///    チャンクを解決できずロード失敗する(fail-loud → 再 cook で復旧)。
    /// </summary>
    public static class AssetCas
    {
        public const string DirectoryName = "cas";

        /// <summary>バイト列の CAS ハッシュ(xxHash128 を 32B 欄の先頭へ・残りゼロ)。</summary>
        public static ContentHash HashOf(ReadOnlySpan<byte> bytes)
        {
            Span<byte> full = stackalloc byte[ContentHash.Size];
            full.Clear();
            _ = Convert.FromHexString(AssetHash.OfBytesHex(bytes)).AsSpan().TryCopyTo(full);
            return new ContentHash(full);
        }

        /// <summary>ストア内のファイル名(先頭 16B の hex + ".bin")。</summary>
        public static string FileNameOf(in ContentHash hash)
        {
            Span<byte> full = stackalloc byte[ContentHash.Size];
            hash.WriteTo(full);
            return Convert.ToHexString(full[..16]) + ".bin";
        }

        /// <summary>product ファイルパスから、そのチャンクの CAS ファイルパスを解決する。</summary>
        public static string ResolvePath(string assetFilePath, in ContentHash hash)
        {
            string directory = Path.GetDirectoryName(assetFilePath) ?? string.Empty;
            return Path.Combine(directory, DirectoryName, FileNameOf(hash));
        }

        /// <summary>32 桁 hex(<see cref="AssetHash"/> の表現)から CAS ファイルパスを解決する(product 実体の置き場)。</summary>
        public static string ResolvePathByHex(string assetFilePath, string hashHex)
        {
            string directory = Path.GetDirectoryName(assetFilePath) ?? string.Empty;
            return Path.Combine(directory, DirectoryName, hashHex.ToUpperInvariant() + ".bin");
        }

        /// <summary>
        /// ファイルを実体としてストアへ入れ、内容ハッシュ(32 桁 hex)を返す。既存の同名 blob が**サイズ違い**なら破損とみなして
        /// 置き換える(内容アドレスは「名前 = 内容」を保証しないので、取り込み境界で最低限の完全性を見る)。
        /// </summary>
        public static string StoreFile(string assetDirectory, string filePath)
        {
            byte[] bytes = File.ReadAllBytes(filePath);
            string hex = AssetHash.OfBytesHex(bytes);
            EditorTelemetry.CountHashedBytes(bytes.LongLength, "cas");
            string storeDirectory = Path.Combine(assetDirectory, DirectoryName);
            string finalPath = Path.Combine(storeDirectory, hex + ".bin");
            if (File.Exists(finalPath) && new FileInfo(finalPath).Length == bytes.LongLength)
            {
                Touch(finalPath); // 再利用 = 回収の猶予に入れる(AssetCasGarbageCollector)
                return hex;
            }
            WriteBlob(storeDirectory, finalPath, bytes, overwrite: File.Exists(finalPath));
            return hex;
        }

        /// <summary>
        /// バイト列をストアへ書く(write-if-absent・temp+rename の原子的公開)。既存なら I/O なし。
        /// <paramref name="assetDirectory"/> = product ファイルの置き場(その下に cas/ を作る)。
        /// </summary>
        public static ContentHash Store(string assetDirectory, byte[] bytes)
        {
            ContentHash hash = HashOf(bytes);
            EditorTelemetry.CountHashedBytes(bytes.LongLength, "cas");
            string storeDirectory = Path.Combine(assetDirectory, DirectoryName);
            string finalPath = Path.Combine(storeDirectory, FileNameOf(hash));
            if (File.Exists(finalPath))
            {
                if (new FileInfo(finalPath).Length == bytes.LongLength)
                {
                    Touch(finalPath); // 再利用 = 回収の猶予に入れる(AssetCasGarbageCollector)
                    return hash; // 内容アドレスなので存在+同サイズ = 同一内容とみなす(衝突は xxh128 相当の確率で無視)
                }
                WriteBlob(storeDirectory, finalPath, bytes, overwrite: true); // サイズ違い = 破損。置き換えて修復する
                return hash;
            }
            WriteBlob(storeDirectory, finalPath, bytes, overwrite: false);
            return hash;
        }

        /// <summary>
        /// 既存 blob を再利用したことを更新時刻で示す(GC は猶予時間より新しい blob を消さない = product の公開前に
        /// 回収されない)。失敗しても内容は正しい(回収の猶予が効かないだけ)。
        /// </summary>
        private static void Touch(string path)
        {
            try
            {
                File.SetLastWriteTimeUtc(path, DateTime.UtcNow);
            }
            catch (Exception e) when (e is IOException or UnauthorizedAccessException)
            {
            }
        }

        private static void WriteBlob(string storeDirectory, string finalPath, byte[] bytes, bool overwrite)
        {
            Directory.CreateDirectory(storeDirectory);
            string tempPath = finalPath + "." + Guid.NewGuid().ToString("N") + ".tmp";
            try
            {
                File.WriteAllBytes(tempPath, bytes);
                File.Move(tempPath, finalPath, overwrite);
            }
            catch (IOException) when (!overwrite && File.Exists(finalPath))
            {
                // 並行書き込みの敗者(先着が公開済み)。内容は同一なので成功扱い。
            }
            finally
            {
                try { if (File.Exists(tempPath)) { File.Delete(tempPath); } } catch { /* best effort */ }
            }
        }
    }
}
