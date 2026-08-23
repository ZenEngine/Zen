using System;
using System.IO;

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

        /// <summary>
        /// バイト列をストアへ書く(write-if-absent・temp+rename の原子的公開)。既存なら I/O なし。
        /// <paramref name="assetDirectory"/> = product ファイルの置き場(その下に cas/ を作る)。
        /// </summary>
        public static ContentHash Store(string assetDirectory, byte[] bytes)
        {
            ContentHash hash = HashOf(bytes);
            string storeDirectory = Path.Combine(assetDirectory, DirectoryName);
            string finalPath = Path.Combine(storeDirectory, FileNameOf(hash));
            if (File.Exists(finalPath))
            {
                return hash; // 内容アドレスなので存在 = 同一内容(衝突は xxh128 相当の確率で無視)
            }
            Directory.CreateDirectory(storeDirectory);
            string tempPath = finalPath + "." + Guid.NewGuid().ToString("N") + ".tmp";
            try
            {
                File.WriteAllBytes(tempPath, bytes);
                File.Move(tempPath, finalPath, overwrite: false);
            }
            catch (IOException) when (File.Exists(finalPath))
            {
                // 並行書き込みの敗者(先着が公開済み)。内容は同一なので成功扱い。
            }
            finally
            {
                try { if (File.Exists(tempPath)) { File.Delete(tempPath); } } catch { /* best effort */ }
            }
            return hash;
        }
    }
}
