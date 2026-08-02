using System;
using System.IO;
using System.Text;
using Xunit;
using ZenEditor.Core.Serialization;
using ZenEditor.Mathematics;

namespace ZenEditor.Tests
{
    /// <summary>
    /// 型変更の移行パターン: レガシー受けプロパティ([ZnProperty(LegacyReadOnly = true)] + alias)+
    /// <see cref="IPostDeserialize"/> で新プロパティへ変換する。
    /// レガシーは読みだけに参加し、再保存には出ない(=移行が一方向に完了する)ことを固定する。
    /// </summary>
    public sealed class FieldTaggedTypeMigrationTests
    {
        /// <summary>旧: float Speed(スカラ)→ 新: Vector3 Velocity(z 成分に移行)。</summary>
        private sealed class Mover : IPostDeserialize
        {
            [ZnProperty(LegacyReadOnly = true)]
            [ZnPropertyAlias("Speed")]
            public float LegacySpeed { get; set; }

            [ZnProperty] public Vector3 Velocity { get; set; }

            public int HookCalls { get; private set; }

            public void OnAfterDeserialize(DeserializeContext context)
            {
                HookCalls++;
                // 版の記録が無いデータは全システム 0 = 最古(context の既定挙動もここで固定する)。
                Assert.Equal(0u, context.Version(0xDEADBEEFu));
                if (LegacySpeed != 0.0f && Velocity == default)
                {
                    Velocity = new Vector3(0.0f, 0.0f, LegacySpeed);
                    LegacySpeed = 0.0f;
                }
            }
        }

        private sealed class Holder
        {
            [ZnProperty] public Mover? Nested { get; set; }
        }

        private static byte[] OldDocument(float speed) =>
            ZtfsTestData.Document(("Speed", ZtfsWire.Fixed32, BitConverter.GetBytes(speed)));

        [Fact]
        public void OldScalar_MigratesToNewType_ViaHook()
        {
            var loaded = new FieldTaggedSerializer().Deserialize<Mover>(OldDocument(4.0f));
            Assert.Equal(new Vector3(0.0f, 0.0f, 4.0f), loaded.Velocity);
            Assert.Equal(1, loaded.HookCalls);
        }

        [Fact]
        public void LegacyProperty_IsNotWritten()
        {
            var loaded = new FieldTaggedSerializer().Deserialize<Mover>(OldDocument(4.0f));
            byte[] resaved = new FieldTaggedSerializer().Serialize(loaded,
                options: new FieldTaggedSerializerOptions { OmitDefaultValues = false });
            string hex = Convert.ToHexString(resaved);
            Assert.DoesNotContain(Convert.ToHexString(Encoding.UTF8.GetBytes("LegacySpeed")), hex, StringComparison.Ordinal);
            Assert.DoesNotContain(Convert.ToHexString(Encoding.UTF8.GetBytes("Speed")), hex, StringComparison.Ordinal);
            Assert.Contains(Convert.ToHexString(Encoding.UTF8.GetBytes("Velocity")), hex, StringComparison.Ordinal);

            // 再保存後の round-trip は新形式だけで完結する。
            var again = new FieldTaggedSerializer().Deserialize<Mover>(resaved);
            Assert.Equal(new Vector3(0.0f, 0.0f, 4.0f), again.Velocity);
        }

        private sealed class VersionProbe : IPostDeserialize
        {
            [ZnProperty] public int Dummy { get; set; }
            public uint SeenVersion { get; private set; }
            public void OnAfterDeserialize(DeserializeContext context) => SeenVersion = context.Version(1);
        }

        [Fact]
        public void Context_ReachesHook_WithVersions()
        {
            var context = new DeserializeContext(new System.Collections.Generic.Dictionary<uint, uint> { [1] = 7 });
            var probe = new FieldTaggedSerializer().Deserialize<VersionProbe>(ZtfsTestData.Document(), context: context);
            Assert.Equal(7u, probe.SeenVersion);
        }

        [Fact]
        public void Hook_RunsForNestedRecords()
        {
            byte[] document = ZtfsTestData.Document(("Nested", ZtfsWire.Struct,
                ZtfsTestData.Record(("Speed", ZtfsWire.Fixed32, BitConverter.GetBytes(2.0f)))));

            var loaded = new FieldTaggedSerializer().Deserialize<Holder>(document);
            Assert.NotNull(loaded.Nested);
            Assert.Equal(new Vector3(0.0f, 0.0f, 2.0f), loaded.Nested!.Velocity);
            Assert.Equal(1, loaded.Nested.HookCalls);
        }
    }
}
