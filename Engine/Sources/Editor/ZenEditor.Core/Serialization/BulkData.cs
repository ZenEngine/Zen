


namespace ZenEditor.Core.Serialization
{
    public class BulkData
    {
        private ReadOnlyMemory<byte> _date = new byte[0];

        public void UpdatePayload(ReadOnlyMemory<byte> data)
        {
            _date = data;
        }

        public ReadOnlySpan<byte> GetData()
        {
            return _date.Span;
        }
    }
}
