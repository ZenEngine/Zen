namespace ZenEngineSelection
{
    internal static class PathUtil
    {
        /// <summary>比較用に絶対パス化し、区切りを揃えて末尾の区切りを落とす。</summary>
        public static string Normalize(string path)
        {
            string full = Path.GetFullPath(path).Replace('\\', '/');
            return full.Length > 3 ? full.TrimEnd('/') : full; // "C:/" は残す
        }

        public static bool SamePath(string a, string b) =>
            string.Equals(Normalize(a), Normalize(b), OperatingSystem.IsWindows()
                ? StringComparison.OrdinalIgnoreCase : StringComparison.Ordinal);

        /// <summary>一時ファイルに書いてから置き換える(書きかけのファイルを他が読まない)。</summary>
        public static void WriteAllTextAtomic(string path, string text)
        {
            string? dir = Path.GetDirectoryName(path);
            if (!string.IsNullOrEmpty(dir))
            {
                Directory.CreateDirectory(dir);
            }
            string temp = path + ".tmp-" + Environment.ProcessId;
            File.WriteAllText(temp, text);
            File.Move(temp, path, overwrite: true);
        }
    }
}
