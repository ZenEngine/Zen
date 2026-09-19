using System;
using System.Collections.Generic;
using Xunit;
using ZenEditor.Core.Assets;
using ZenEditor.DetailPanel.Customization;
using ZenEditor.MaterialInstanceEditor.ViewModels;
using ZenEditor.Reflection;

namespace ZenEditor.Tests
{
    /// <summary>
    /// Material Instance の親/テクスチャピッカーは共有 registry ではなく、<see cref="MaterialInstanceRows.ClassId"/>
    /// 限定の customization で差す。窓ごとの状態(自 id・親解決)は target が運び、親フィルタは
    /// 「自分自身」「循環する候補」を除外する。
    /// </summary>
    public sealed class MaterialInstanceDetailsCustomizationTests
    {
        private static readonly AssetTypeId Matl = AssetTypeId.Hash("Zen.Material");
        private static readonly AssetTypeId Mati = AssetTypeId.Hash("Zen.MaterialInstance");
        private static readonly AssetTypeId Tex2 = new AssetTypeId(0x54455832);

        private static AssetRecord Record(AssetId id, AssetTypeId typeId) =>
            new($"/Assets/{id}.znasset", id, typeId);

        [Fact]
        public void Registration_MatchesOnlyMaterialInstanceClass()
        {
            var registry = new DetailCustomizationRegistry(registry: null,
                new IDetailCustomizationRegistration[] { new MaterialInstanceDetailsRegistration(new EmptyRegistry(), types: null, thumbnails: null) });

            var self = new ZnClass { Id = MaterialInstanceRows.ClassId, Name = "MI" };
            var other = new ZnClass { Id = "SomethingElse", Name = "Other" };

            Assert.Single(registry.Resolve(new[] { self }));
            Assert.Empty(registry.Resolve(new[] { other }));
        }

        [Fact]
        public void ParentFilter_ExcludesSelfAndCycles_AllowsMaterials()
        {
            var self = AssetId.New();
            var root = AssetId.New();
            var child = AssetId.New(); // child → self が親(= 自分の子孫)
            var texture = AssetId.New();
            var parents = new Dictionary<AssetId, AssetId> { [child] = self };
            var target = new MaterialInstanceOverrideTarget
            {
                SelfId = self,
                ResolveParent = id => parents.TryGetValue(id, out AssetId p) ? p : AssetId.Empty,
            };

            Func<AssetRecord, bool> filter = MaterialInstanceDetailsCustomization.ParentFilter(target);

            Assert.True(filter(Record(root, Matl)));     // 無関係なマテリアル = 可
            Assert.False(filter(Record(self, Mati)));    // 自分自身 = 不可
            Assert.False(filter(Record(child, Mati)));   // 自分を祖先に持つ = 循環 = 不可
            Assert.False(filter(Record(texture, Tex2))); // 型違い = 不可
        }

        /// <summary>候補列挙を持たない最小の IAssetRegistry(登録の生成だけに使う)。</summary>
        private sealed class EmptyRegistry : IAssetRegistry
        {
            public IEnumerable<AssetRecord> Enumerate() => Array.Empty<AssetRecord>();
            public bool TryGetAsset(string virtualPath, out AssetRecord record) { record = default; return false; }
            public bool TryGetAsset(AssetId id, out AssetRecord record) { record = default; return false; }
        }
    }
}
