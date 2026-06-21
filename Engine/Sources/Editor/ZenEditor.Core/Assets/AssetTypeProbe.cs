using System;

namespace ZenEditor.Core.Assets
{
    /// <summary>仮想パスのアセットから型 ID(.znasset ヘッダの AssetTypeId)を読む小ヘルパ。</summary>
    public static class AssetTypeProbe
    {
        /// <summary>.znasset のヘッダから型 ID を返す。アセットでない/読めない場合は 0。</summary>
        public static uint ReadTypeId(string virtualPath)
        {
            if (AssetPathHelper.TryGetAssetPathToFilePath(virtualPath, out string real)
                && !string.IsNullOrEmpty(real)
                && real.EndsWith(AssetFile.Extension, StringComparison.OrdinalIgnoreCase)
                && AssetFile.TryReadHeader(real, out AssetFileHeader header))
            {
                return header.AssetTypeId;
            }
            return 0;
        }
    }
}
