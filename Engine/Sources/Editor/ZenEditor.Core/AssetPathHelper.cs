

using System.Text;

namespace ZenEditor.Core
{
    public static class AssetPathHelper
    {
        public static string GetShortName(string longName)
        {
            int indexOfLastSlash = longName.LastIndexOf('/');
            return longName.Substring(indexOfLastSlash + 1); 
        }

        /// <summary>仮想アセットパス("/Assets/Foo") を実ファイルパスへ変換する。</summary>
        public static bool TryGetAssetPathToFilePath(string assetPath, out string result)
        {
            foreach (var pair in LongPackagePathsSingleton.Instance.ContentRootToPath)
            {
                if (assetPath.StartsWith(pair.RootPath))
                {
                    ReadOnlySpan<char> span = assetPath.AsSpan();
                    result = pair.ContentPath + span.Slice(pair.RootPath.Length).ToString();
                    return true;
                }
            }
            result = string.Empty;
            return false;
        }

        public static bool TryGetFilePathToAssetPath(string path, out string result)
        {
            StringBuilder stringBuilder = new StringBuilder();

            foreach (var pair in LongPackagePathsSingleton.Instance.ContentRootToPath)
            {
                if (path.StartsWith(pair.ContentPath))
                {
                    ReadOnlySpan<char> span = path.AsSpan();
                    stringBuilder.Append(pair.RootPath);
                    stringBuilder.Append(span.Slice(pair.ContentPath.Length));
                    result = stringBuilder.ToString();
                    return true;
                }
            }
            result = string.Empty;
            return false;
        }
    }
}
