using System;
using System.Collections.Generic;
using System.IO;
using System.Text;
using System.Threading.Tasks;
using System.Threading;
using Xunit;
using ZenEditor.Core.Serialization;

namespace ZenEditor.Tests
{
    /// <summary>
    /// 静かな劣化の可視化(束 B): 未知フィールド保持と WarnOnce の dedupe。
    /// 挙動(保持/再出力)自体は従来どおりで、警告だけが増えることを固定する。
    /// sink はグローバルなので、これを触るテストは同一 collection で直列化する。
    /// </summary>
    [Collection("SerializationDiagnostics")]
    public sealed class SerializationDiagnosticsTests : IDisposable
    {
        private readonly List<string> _warnings = new();

        public SerializationDiagnosticsTests()
        {
            SerializationDiagnostics.Reset();
            SerializationDiagnostics.Warn = _warnings.Add;
        }

        public void Dispose()
        {
            SerializationDiagnostics.Warn = null;
            SerializationDiagnostics.Reset();
        }

        private sealed class Slim
        {
            [ZnProperty] public int Known { get; set; }
        }

        private static byte[] DocumentWithUnknown() =>
            ZtfsTestData.Document(("Ghost", ZtfsWire.String, Encoding.UTF8.GetBytes("boo")));

        [Fact]
        public void UnknownField_WarnsOnce_AndIsDropped()
        {
            using SerializationDiagnostics.Capture capture = SerializationDiagnostics.BeginCapture();
            var serializer = new FieldTaggedSerializer();
            _ = serializer.Deserialize<Slim>(DocumentWithUnknown());
            var second = serializer.Deserialize<Slim>(DocumentWithUnknown()); // 同じ型+名前 = 2 回目は黙る

            Assert.Single(capture.Messages, w => w.Contains("Slim.Ghost", StringComparison.Ordinal));

            // 即捨て方針: 再保存に未知フィールドは出ない(消えるからこそ警告する)。
            byte[] resaved = serializer.Serialize(second,
                options: new FieldTaggedSerializerOptions { OmitDefaultValues = false });
            Assert.DoesNotContain(Convert.ToHexString(Encoding.UTF8.GetBytes("Ghost")),
                Convert.ToHexString(resaved), StringComparison.Ordinal);
        }

        [Fact]
        public void WarnOnce_DedupesByKey_AndNullSinkIsSafe()
        {
            SerializationDiagnostics.WarnOnce("diagtest-k", "diagtest-a");
            SerializationDiagnostics.WarnOnce("diagtest-k", "diagtest-b");
            SerializationDiagnostics.WarnOnce("diagtest-k2", "diagtest-c");
            Assert.Equal(new List<string> { "diagtest-a", "diagtest-c" },
                _warnings.FindAll(w => w.StartsWith("diagtest-", StringComparison.Ordinal)));

            SerializationDiagnostics.Warn = null;
            SerializationDiagnostics.WarnOnce("k3", "dropped"); // 未結線でも落ちない
        }

        /// <summary>
        /// 捕捉(BeginCapture)は開いたフローの警告だけを受け、グローバルの sink へは出さない。dedupe は捕捉ごと
        /// (他所が先に同じ key を出していても自分の分は落ちない)。並列に走る他のフローの警告は混ざらない。
        /// </summary>
        [Fact]
        public async Task Capture_IsolatesFlow_AndDedupesPerCapture()
        {
            SerializationDiagnostics.WarnOnce("diagcap-k", "diagcap-global"); // グローバルで先に出た key
            using (SerializationDiagnostics.Capture capture = SerializationDiagnostics.BeginCapture())
            {
                SerializationDiagnostics.WarnOnce("diagcap-k", "diagcap-mine");
                SerializationDiagnostics.WarnOnce("diagcap-k", "diagcap-mine-again");
                await Task.Run(() => SerializationDiagnostics.WarnOnce("diagcap-k2", "diagcap-child")); // 子の Task は同じフロー
                // 捕捉の外で始めたフロー(ExecutionContext を持ち越さない)= 別のテスト相当。
                var other = new Thread(() => SerializationDiagnostics.WarnOnce("diagcap-k3", "diagcap-other"));
                using (ExecutionContext.SuppressFlow())
                {
                    other.Start();
                }
                other.Join();

                Assert.Equal(new[] { "diagcap-mine", "diagcap-child" }, capture.Messages);
            }
            Assert.Contains("diagcap-global", _warnings);
            Assert.Contains("diagcap-other", _warnings);
            Assert.DoesNotContain(_warnings, w => w.StartsWith("diagcap-mine", StringComparison.Ordinal) || w == "diagcap-child");
        }
    }
}
