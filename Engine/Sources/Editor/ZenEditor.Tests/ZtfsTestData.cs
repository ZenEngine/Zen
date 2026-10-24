using ZenEditor.Core.Serialization;

namespace ZenEditor.Tests
{
    /// <summary>ZTFS v2 テスト用のバイト列組み立て(document / ネスト record / zigzag)。</summary>
    internal static class ZtfsTestData
    {
        /// <summary>ヘッダ付き完全 document。</summary>
        public static byte[] Document(params (string Name, ZtfsWire Wire, byte[] Bytes)[] fields)
        {
            using var writer = new ZtfsWriter();
            ZtfsWireFormat.WriteDocumentHeader(writer);
            WriteFields(writer, fields);
            return writer.ToArray();
        }

        /// <summary>ヘッダ無しの record 断片(ネスト Struct の値用)。</summary>
        public static byte[] Record(params (string Name, ZtfsWire Wire, byte[] Bytes)[] fields)
        {
            using var writer = new ZtfsWriter();
            WriteFields(writer, fields);
            return writer.ToArray();
        }

        public static byte[] ZigZag(long value)
        {
            using var writer = new ZtfsWriter();
            ZtfsWireFormat.WriteZigZag(writer, value);
            return writer.ToArray();
        }

        private static void WriteFields(ZtfsWriter writer, (string Name, ZtfsWire Wire, byte[] Bytes)[] fields)
        {
            foreach ((string name, ZtfsWire wire, byte[] bytes) in fields)
            {
                ZtfsWireFormat.WriteField(writer, name, wire, bytes);
            }
        }
    }
}
