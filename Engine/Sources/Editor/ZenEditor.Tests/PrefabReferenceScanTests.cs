using Xunit;
using ZenEditor.Core.Assets;
using ZenEditor.Core.Serialization;
using ZenEditor.Prefab;

namespace ZenEditor.Tests
{
    /// <summary>
    /// レベル拡張ブロブ(Prefab インスタンス)内の「レベル → Prefab」参照が逆参照索引に載ること。
    /// <see cref="PrefabInstanceRecord.Prefab"/> が wire 種別 AssetRef で直列化される限り、
    /// <see cref="AssetReferenceScanner"/>(索引の Links 抽出)が拡張ブロブから拾える
    /// (= 参照されている Prefab の削除ガードが効く)。
    /// </summary>
    public sealed class PrefabReferenceScanTests
    {
        [Fact]
        public void Scanner_FindsPrefabReference_InExtensionBlob()
        {
            AssetId prefab = AssetId.New();
            var data = new PrefabExtensionData
            {
                Instances =
                {
                    new PrefabInstanceRecord { InstanceId = 1, Prefab = prefab },
                },
            };

            byte[] blob = new FieldTaggedSerializer().SerializeRuntime(data);

            Assert.Contains(prefab, AssetReferenceScanner.ScanPayload(blob));
        }

        [Fact]
        public void PrefabProperty_MirrorsLowHigh_BothDirections()
        {
            AssetId id = AssetId.New();
            var record = new PrefabInstanceRecord { Prefab = id };
            Assert.Equal(id.Low, record.PrefabLow);
            Assert.Equal(id.High, record.PrefabHigh);

            var fromParts = new PrefabInstanceRecord { PrefabLow = id.Low, PrefabHigh = id.High };
            Assert.Equal(id, fromParts.Prefab);
        }
    }
}
