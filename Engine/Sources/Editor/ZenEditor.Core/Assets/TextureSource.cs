

using ZenEditor.Core.Serialization;

namespace ZenEditor.Core.Assets
{
    /// <summary>
    /// オリジナルデータ。
    /// </summary>
    public class TextureSource
    {
        private int _sizeX;
        private int _sizeY;
        private int _numMips;

        private BulkData _bulkData = new BulkData();

        public int SizeX => _sizeX;
        public int SizeY => _sizeY;
        public int NumMips => _numMips;

        public void Init(int sizeX, int sizeY, int numMips, ReadOnlyMemory<byte> rawData)
        {
            _sizeX = sizeX;
            _sizeY = sizeY;
            _numMips = numMips;
            _bulkData.UpdatePayload(rawData);
        }
    }
}
