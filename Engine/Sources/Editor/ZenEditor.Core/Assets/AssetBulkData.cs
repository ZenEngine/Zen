namespace ZenEditor.Core.Assets
{
    public sealed class AssetBulkData
    {
        private readonly string? _assetFilePath;
        private readonly BulkChunkRef _chunk;
        private byte[]? _cached;

        public AssetBulkData(byte[] data)
        {
            _cached = data;
            _chunk = default;
        }

        public AssetBulkData(string assetFilePath, BulkChunkRef chunk)
        {
            _assetFilePath = assetFilePath;
            _chunk = chunk;
        }

        public ulong RawSize => _cached != null ? (ulong)_cached.LongLength : _chunk.RawSize;

        public bool IsLoaded => _cached != null;

        public byte[] Load()
        {
            if (_cached != null)
            {
                return _cached;
            }

            if (string.IsNullOrEmpty(_assetFilePath))
            {
                throw new InvalidOperationException("Bulk data has no file path.");
            }

            _cached = AssetFile.ReadBulkChunk(_assetFilePath, _chunk);
            return _cached;
        }

        public void Unload() => _cached = null;
    }
}
