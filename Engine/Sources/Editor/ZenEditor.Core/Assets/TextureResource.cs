

namespace ZenEditor.Core.Assets
{
    public class Texture2DMipMap
    {
        ushort SizeX;
        ushort SizeY;
        ushort SizeZ;
    }

    /// <summary>
    /// ランタイムで使うリソース
    /// </summary>
    public class TextureResource
    {
        private const uint BitMask_Cubemap = 1u << 31;

        /// <summary>テクスチャの幅</summary>
        public readonly int SizeX;
        /// <summary>テクスチャの高さ</summary>
        public int SizeY;
        public uint PackedData;

        public TextureResource()
        {
            SizeX = 0;
            SizeY = 0;
            PackedData = 0;
        }

        public bool IsCubemap() => (PackedData & BitMask_Cubemap) == BitMask_Cubemap;
    }
}
