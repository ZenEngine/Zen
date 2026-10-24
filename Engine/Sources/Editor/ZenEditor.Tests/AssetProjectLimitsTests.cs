using System;
using System.Collections.Generic;
using System.Linq;
using Xunit;
using ZenEditor.Core.Assets;
using ZenEditor.Material;

namespace ZenEditor.Tests
{
    /// <summary>
    /// 資産型ごとの「プロジェクト内の数の上限」の検査(<see cref="AssetProjectLimits"/>)。cook の入口が呼び、
    /// 超えていたら cook を失敗させる(実行時に初めて分かる枠切れを作らない)。
    /// </summary>
    public class AssetProjectLimitsTests
    {
        private sealed class FakeRegistry(IEnumerable<AssetRecord> records) : IAssetRegistry
        {
            private readonly List<AssetRecord> _records = records.ToList();

            public IEnumerable<AssetRecord> Enumerate() => _records;

            public bool TryGetAsset(string virtualPath, out AssetRecord record)
            {
                record = _records.FirstOrDefault(r => r.Path == virtualPath);
                return record.AssetId.IsValid;
            }

            public bool TryGetAsset(AssetId id, out AssetRecord record)
            {
                record = _records.FirstOrDefault(r => r.AssetId == id);
                return record.AssetId.IsValid;
            }
        }

        private static AssetTypeRegistry BuildTypes(int profileLimit)
        {
            var types = new AssetTypeRegistry();
            types.RegisterType(new AssetTypeDescriptor
            {
                Type = typeof(SubsurfaceProfileAsset),
                DisplayName = "Subsurface Profile",
                MaxAssetsPerProject = profileLimit,
            });
            types.RegisterType(new AssetTypeDescriptor { Type = typeof(MaterialAsset), DisplayName = "Material" });
            return types;
        }

        private static IEnumerable<AssetRecord> Records(string typeName, int count, string prefix) =>
            Enumerable.Range(0, count).Select(i =>
                new AssetRecord($"/Game/{prefix}{i}.znasset", AssetId.New(), AssetTypeId.Hash(typeName)));

        [Fact]
        public void WithinTheLimit_ReportsNothing()
        {
            var registry = new FakeRegistry(Records(SubsurfaceProfileAsset.TypeName, 3, "P"));
            Assert.Empty(AssetProjectLimits.Validate(registry, BuildTypes(profileLimit: 3)));
        }

        [Fact]
        public void OverTheLimit_ReportsTheTypeCountAndLimit()
        {
            var registry = new FakeRegistry(Records(SubsurfaceProfileAsset.TypeName, 4, "P"));
            string error = Assert.Single(AssetProjectLimits.Validate(registry, BuildTypes(profileLimit: 3)));
            Assert.Contains("Subsurface Profile", error);
            Assert.Contains("4", error);
            Assert.Contains("3", error);
        }

        [Fact]
        public void TypesWithoutALimit_AndUnregisteredTypes_AreNotCounted()
        {
            // 上限を宣言していない型(Material)はいくつあってもよい。型が未登録の資産は数えない。
            var registry = new FakeRegistry(
                Records("Zen.Material", 1000, "M")
                    .Concat(Records("Zen.SomethingUnregistered", 1000, "U"))
                    .Concat(Records(SubsurfaceProfileAsset.TypeName, 2, "P")));
            Assert.Empty(AssetProjectLimits.Validate(registry, BuildTypes(profileLimit: 3)));
            // 上限 0 = 上限なし。
            Assert.Empty(AssetProjectLimits.Validate(
                new FakeRegistry(Records(SubsurfaceProfileAsset.TypeName, 1000, "P")), BuildTypes(profileLimit: 0)));
        }

        [Fact]
        public void SubsurfaceProfile_LimitMatchesTheRuntimeTable()
        {
            // ランタイムの表(C++ SubsurfaceProfileTable::kCapacity = 256。枠 0 = 既定)に入る数 = 255 個。
            // 255 個は通り、256 個で cook エラー(SubsurfaceScattering.md §8.1)。
            Assert.Equal(255, SubsurfaceProfileAsset.MaxAssetsPerProject);
            AssetTypeRegistry types = BuildTypes(SubsurfaceProfileAsset.MaxAssetsPerProject);
            Assert.Empty(AssetProjectLimits.Validate(
                new FakeRegistry(Records(SubsurfaceProfileAsset.TypeName, 255, "P")), types));
            Assert.Single(AssetProjectLimits.Validate(
                new FakeRegistry(Records(SubsurfaceProfileAsset.TypeName, 256, "P")), types));
        }

        [Fact]
        public void MaterialContribution_DeclaresTheLimitOnTheRegisteredType()
        {
            // 実際の登録(エディタ・CLI が使うもの)に上限が載っていること(宣言し忘れると検査が素通りする)。
            var types = new AssetTypeRegistry();
            new MaterialContribution(types).Contribute();
            Assert.True(types.TryGetType(typeof(SubsurfaceProfileAsset), out AssetTypeDescriptor descriptor));
            Assert.Equal(SubsurfaceProfileAsset.MaxAssetsPerProject, descriptor.MaxAssetsPerProject);
        }
    }
}
