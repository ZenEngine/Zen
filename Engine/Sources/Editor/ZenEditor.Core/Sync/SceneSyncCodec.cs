using System;
using System.Buffers.Binary;
using System.IO;
using System.Text;
using ZenEditor.Core.Assets;

namespace ZenEditor.Core.Sync
{
    /// <summary>
    /// <see cref="SceneSyncMessage"/> の wire 直列化(自前 TCP 用)。すべて little-endian。
    /// フレーム = [int32 payloadLength][payload]。payload = [byte type][stamp][fields]。
    /// stamp = [16 bytes SessionId(不透明)][uint64 Sequence][byte Origin]。
    /// EntityId = uint64、AssetId = uint64 Low + uint64 High、string = [int32 byteLen][UTF-8]。
    /// C++ Runtime は同レイアウトで読み書きする(SessionId は不透明 16 バイトとして往復するだけ)。
    /// </summary>
    public static class SceneSyncCodec
    {
        private enum MsgType : byte
        {
            BeginLoad = 1,
            EndLoad = 2,
            Spawn = 3,
            Destroy = 4,
            Rename = 5,
            Reparent = 6,
            AttachComponent = 7,
            RegisterAssetPath = 8,
            DetachComponent = 9,
        }

        /// <summary>1 メッセージの payload(フレーム長プレフィックスは含まない)を作る。</summary>
        public static byte[] Encode(SceneSyncMessage message)
        {
            using var ms = new MemoryStream();
            using var w = new BinaryWriter(ms, Encoding.UTF8, leaveOpen: true);

            switch (message)
            {
                case BeginLoadLevel m:
                    w.Write((byte)MsgType.BeginLoad);
                    WriteStamp(w, m.Stamp);
                    w.Write(m.Level.Low);
                    w.Write(m.Level.High);
                    break;
                case EndLoadLevel m:
                    w.Write((byte)MsgType.EndLoad);
                    WriteStamp(w, m.Stamp);
                    break;
                case SpawnEntity m:
                    w.Write((byte)MsgType.Spawn);
                    WriteStamp(w, m.Stamp);
                    w.Write(m.Id.Value);
                    w.Write(m.Parent.Value);
                    w.Write(m.Index);
                    WriteString(w, m.Name);
                    break;
                case DestroyEntity m:
                    w.Write((byte)MsgType.Destroy);
                    WriteStamp(w, m.Stamp);
                    w.Write(m.Id.Value);
                    break;
                case RenameEntityMsg m:
                    w.Write((byte)MsgType.Rename);
                    WriteStamp(w, m.Stamp);
                    w.Write(m.Id.Value);
                    WriteString(w, m.Name);
                    break;
                case ReparentEntityMsg m:
                    w.Write((byte)MsgType.Reparent);
                    WriteStamp(w, m.Stamp);
                    w.Write(m.Id.Value);
                    w.Write(m.Parent.Value);
                    w.Write(m.Index);
                    break;
                case AttachComponentMsg m:
                    w.Write((byte)MsgType.AttachComponent);
                    WriteStamp(w, m.Stamp);
                    w.Write(m.Id.Value);
                    WriteString(w, m.ComponentTypeName);
                    w.Write(m.Fields.Length); // [i32 blobLen][blob=ZTFS v2 full doc]
                    w.Write(m.Fields);
                    break;
                case RegisterAssetPathMsg m:
                    w.Write((byte)MsgType.RegisterAssetPath);
                    WriteStamp(w, m.Stamp);
                    w.Write(m.Asset.Low);
                    w.Write(m.Asset.High);
                    WriteString(w, m.AbsolutePath);
                    break;
                case DetachComponentMsg m:
                    w.Write((byte)MsgType.DetachComponent);
                    WriteStamp(w, m.Stamp);
                    w.Write(m.Id.Value);
                    WriteString(w, m.ComponentTypeName);
                    break;
                default:
                    throw new NotSupportedException($"Unknown sync message: {message.GetType().Name}");
            }

            w.Flush();
            return ms.ToArray();
        }

        /// <summary>payload を 1 メッセージへ復元する。</summary>
        public static SceneSyncMessage Decode(ReadOnlySpan<byte> payload)
        {
            using var ms = new MemoryStream(payload.ToArray());
            using var r = new BinaryReader(ms, Encoding.UTF8);

            var type = (MsgType)r.ReadByte();
            ChangeStamp stamp = ReadStamp(r);
            return type switch
            {
                MsgType.BeginLoad => new BeginLoadLevel(stamp, new AssetId(r.ReadUInt64(), r.ReadUInt64())),
                MsgType.EndLoad => new EndLoadLevel(stamp),
                MsgType.Spawn => new SpawnEntity(stamp, new EntityId(r.ReadUInt64()), new EntityId(r.ReadUInt64()), r.ReadInt32(), ReadString(r)),
                MsgType.Destroy => new DestroyEntity(stamp, new EntityId(r.ReadUInt64())),
                MsgType.Rename => new RenameEntityMsg(stamp, new EntityId(r.ReadUInt64()), ReadString(r)),
                MsgType.Reparent => new ReparentEntityMsg(stamp, new EntityId(r.ReadUInt64()), new EntityId(r.ReadUInt64()), r.ReadInt32()),
                MsgType.AttachComponent => new AttachComponentMsg(stamp, new EntityId(r.ReadUInt64()), ReadString(r), r.ReadBytes(r.ReadInt32())),
                MsgType.RegisterAssetPath => new RegisterAssetPathMsg(stamp, new AssetId(r.ReadUInt64(), r.ReadUInt64()), ReadString(r)),
                MsgType.DetachComponent => new DetachComponentMsg(stamp, new EntityId(r.ReadUInt64()), ReadString(r)),
                _ => throw new InvalidDataException($"Unknown sync message type: {(byte)type}"),
            };
        }

        private static void WriteStamp(BinaryWriter w, ChangeStamp stamp)
        {
            Span<byte> guid = stackalloc byte[16];
            stamp.SessionId.TryWriteBytes(guid);
            w.Write(guid);
            w.Write(stamp.Sequence);
            w.Write((byte)stamp.Origin);
        }

        private static ChangeStamp ReadStamp(BinaryReader r)
        {
            byte[] guid = r.ReadBytes(16);
            ulong sequence = r.ReadUInt64();
            var origin = (ChangeOrigin)r.ReadByte();
            return new ChangeStamp(new Guid(guid), sequence, origin);
        }

        private static void WriteString(BinaryWriter w, string value)
        {
            byte[] bytes = Encoding.UTF8.GetBytes(value ?? string.Empty);
            w.Write(bytes.Length);
            w.Write(bytes);
        }

        private static string ReadString(BinaryReader r)
        {
            int length = r.ReadInt32();
            return length <= 0 ? string.Empty : Encoding.UTF8.GetString(r.ReadBytes(length));
        }

        /// <summary>フレーム長プレフィックスを書く(int32 LE)。</summary>
        public static void WriteFrameLength(Span<byte> destination, int length) =>
            BinaryPrimitives.WriteInt32LittleEndian(destination, length);

        /// <summary>フレーム長プレフィックスを読む(int32 LE)。</summary>
        public static int ReadFrameLength(ReadOnlySpan<byte> source) =>
            BinaryPrimitives.ReadInt32LittleEndian(source);
    }
}
