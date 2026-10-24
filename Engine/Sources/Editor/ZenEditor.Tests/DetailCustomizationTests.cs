using System;
using System.Collections.Generic;
using System.Linq;
using Avalonia.Controls;
using Xunit;
using ZenEditor.DetailPanel;
using ZenEditor.DetailPanel.Customization;
using ZenEditor.Reflection;
using ZenEditor.Reflection.Mock;

namespace ZenEditor.Tests
{
    /// <summary>
    /// IDetailCustomization(クラス単位のレイアウト組み替え)の不変条件:
    ///  - 解決 = 継承チェーンの合成(基底→派生)・複数選択はチェーンの積集合
    ///  - customization 無しならレイアウト経由でも従来と同一のツリー
    ///  - GetProperty は行と同一の PropertyHandle(複数選択の Set/Undo/通知が正しく束なる)
    ///  - 非表示プロパティはエディタ Control ごと作られない(仕様方式の証明)
    /// </summary>
    public sealed class DetailCustomizationTests
    {
        // ===== 道具 =====

        private sealed class NullEditors : IPropertyEditorRegistry
        {
            public Control? Create(PropertyHandle handle) => null;
        }

        /// <summary>Create 呼び出しを数える(HideProperty_DoesNotCreateEditorControl 用)。</summary>
        private sealed class CountingEditors : IPropertyEditorRegistry
        {
            public List<string> Created { get; } = new();

            public Control? Create(PropertyHandle handle)
            {
                Created.Add(handle.Desc.Name);
                return null;
            }
        }

        private sealed class Registration : IDetailCustomizationRegistration
        {
            private readonly Func<IDetailCustomization> _factory;

            public Registration(TypeId classId, Func<IDetailCustomization> factory)
            {
                ClassId = classId;
                _factory = factory;
            }

            public TypeId ClassId { get; }
            public IDetailCustomization Create() => _factory();
        }

        /// <summary>委譲 customization(テスト本体にロジックを書けるように)。</summary>
        private sealed class Lambda : IDetailCustomization
        {
            private readonly Action<IDetailLayoutBuilder> _action;
            public Lambda(Action<IDetailLayoutBuilder> action) => _action = action;
            public void CustomizeDetails(IDetailLayoutBuilder builder) => _action(builder);
        }

        private static (TypeRegistry reg, ZnClass cls, StructValue doc) Setup(string className = "StaticMeshComponent")
        {
            TypeRegistry reg = MockSchemaProvider.Build();
            ZnClass cls = reg.FindClass(className)!;
            StructValue doc = DefaultValues.ForClass(reg, cls);
            return (reg, cls, doc);
        }

        private static DetailRowContext Ctx(TypeRegistry reg, IPropertyEditorRegistry? editors = null) => new()
        {
            Registry = reg,
            Editors = editors ?? new NullEditors(),
            RequestRebuild = _ => { },
        };

        /// <summary>customization を適用したレイアウトを組む(VM の BuildLayout と同じ手順)。</summary>
        private static (DetailLayout Layout, List<DetailRow> Rows) BuildWith(
            TypeRegistry reg, ZnClass cls, StructValue doc,
            Action<IDetailLayoutBuilder>? customize = null, IPropertyEditorRegistry? editors = null)
        {
            DetailRowContext ctx = Ctx(reg, editors);
            var targets = new IPropertyTarget[] { new DocumentTarget(doc) };
            var builder = new DetailLayoutBuilder(ctx, new[] { cls }, reg.GetAllFields(cls), targets);
            customize?.Invoke(builder);
            DetailLayout layout = builder.Freeze();
            return (layout, DetailRowBuilder.Build(ctx, layout));
        }

        // ===== 解決順 =====

        private static DetailCustomizationRegistry MakeRegistry(
            TypeRegistry reg, params (string ClassId, Func<IDetailCustomization> Factory)[] entries) =>
            new(reg, entries.Select(e => (IDetailCustomizationRegistration)new Registration(e.ClassId, e.Factory)));

        [Fact]
        public void Registry_DuplicateClassId_KeepsFirst()
        {
            // DI 列挙順(= モジュール名のアルファベット順)に意味は無いので後勝ちにしない。先着優先。
            TypeRegistry reg = MockSchemaProvider.Build();
            var first = new Lambda(_ => { });
            var second = new Lambda(_ => { });
            DetailCustomizationRegistry registry = MakeRegistry(reg,
                ("SceneComponent", () => first),
                ("SceneComponent", () => second));

            IReadOnlyList<IDetailCustomization> resolved =
                registry.Resolve(new[] { reg.FindClass("SceneComponent")! });

            Assert.Same(first, Assert.Single(resolved));
        }

        [Fact]
        public void Resolve_ComposesBaseThenDerived()
        {
            TypeRegistry reg = MockSchemaProvider.Build();
            var order = new List<string>();
            DetailCustomizationRegistry registry = MakeRegistry(reg,
                ("StaticMeshComponent", () => new Lambda(_ => order.Add("mesh"))),
                ("SceneComponent", () => new Lambda(_ => order.Add("scene"))));

            foreach (IDetailCustomization c in registry.Resolve(new[] { reg.FindClass("StaticMeshComponent")! }))
            {
                c.CustomizeDetails(null!);
            }

            Assert.Equal(new[] { "scene", "mesh" }, order); // 基底が先
        }

        [Fact]
        public void Resolve_WalksBaseChain_WhenOnlyBaseRegistered()
        {
            // PointLight → Light → Scene の 2 ホップ先(Scene)への登録が効く。
            TypeRegistry reg = MockSchemaProvider.Build();
            DetailCustomizationRegistry registry = MakeRegistry(reg,
                ("SceneComponent", () => new Lambda(_ => { })));

            Assert.Single(registry.Resolve(new[] { reg.FindClass("PointLightComponent")! }));
        }

        [Fact]
        public void Resolve_MultiSelect_IntersectsChains()
        {
            // Point + Directional の共通チェーンは Scene→Light。葉(Point/Directional)の登録は走らない。
            TypeRegistry reg = MockSchemaProvider.Build();
            var invoked = new List<string>();
            DetailCustomizationRegistry registry = MakeRegistry(reg,
                ("SceneComponent", () => new Lambda(_ => invoked.Add("scene"))),
                ("LightComponent", () => new Lambda(_ => invoked.Add("light"))),
                ("PointLightComponent", () => new Lambda(_ => invoked.Add("point"))),
                ("DirectionalLightComponent", () => new Lambda(_ => invoked.Add("directional"))));

            foreach (IDetailCustomization c in registry.Resolve(new[]
                     {
                         reg.FindClass("PointLightComponent")!,
                         reg.FindClass("DirectionalLightComponent")!,
                     }))
            {
                c.CustomizeDetails(null!);
            }

            Assert.Equal(new[] { "scene", "light" }, invoked);
        }

        [Fact]
        public void Resolve_MultiSelect_UnrelatedLeaves_ReturnsCommonAncestorsOnly()
        {
            // StaticMesh + PointLight の共通は SceneComponent だけ。
            TypeRegistry reg = MockSchemaProvider.Build();
            var invoked = new List<string>();
            DetailCustomizationRegistry registry = MakeRegistry(reg,
                ("SceneComponent", () => new Lambda(_ => invoked.Add("scene"))),
                ("StaticMeshComponent", () => new Lambda(_ => invoked.Add("mesh"))),
                ("LightComponent", () => new Lambda(_ => invoked.Add("light"))));

            foreach (IDetailCustomization c in registry.Resolve(new[]
                     {
                         reg.FindClass("StaticMeshComponent")!,
                         reg.FindClass("PointLightComponent")!,
                     }))
            {
                c.CustomizeDetails(null!);
            }

            Assert.Equal(new[] { "scene" }, invoked);
        }

        [Fact]
        public void Resolve_NoRegistration_IsEmpty()
        {
            TypeRegistry reg = MockSchemaProvider.Build();
            DetailCustomizationRegistry registry = MakeRegistry(reg);
            Assert.Empty(registry.Resolve(new[] { reg.FindClass("StaticMeshComponent")! }));
        }

        [Fact]
        public void Resolve_ProducesFreshInstancePerCall()
        {
            // パネルは複数窓で同時に生きる。状態を持つ共有インスタンスは窓をまたいで漏れるため、
            // Resolve のたびに factory から新しいインスタンスを作る契約。
            TypeRegistry reg = MockSchemaProvider.Build();
            DetailCustomizationRegistry registry = MakeRegistry(reg,
                ("SceneComponent", () => new Lambda(_ => { })));
            var cls = new[] { reg.FindClass("SceneComponent")! };

            Assert.NotSame(registry.Resolve(cls)[0], registry.Resolve(cls)[0]);
        }

        // ===== レイアウト操作 =====

        [Fact]
        public void NoCustomization_ProducesIdenticalTreeToLegacyPath()
        {
            // 回帰ガード: customization を一切適用しないレイアウト経由は、従来経路とツリーが完全一致する。
            var (reg, cls, doc) = Setup();
            List<DetailRow> legacy = DetailRowBuilder.Build(
                Ctx(reg), reg.GetAllFields(cls), new IPropertyTarget[] { new DocumentTarget(doc) });
            var (_, viaLayout) = BuildWith(reg, cls, doc);

            static IEnumerable<(DetailRowKind, string, string, int)> Flatten(IEnumerable<DetailRow> rows)
            {
                foreach (DetailRow r in rows)
                {
                    yield return (r.Kind, r.Header, r.Key, r.Depth);
                    foreach (var child in Flatten(r.Children))
                    {
                        yield return child;
                    }
                }
            }

            Assert.Equal(Flatten(legacy).ToArray(), Flatten(viaLayout).ToArray());
        }

        [Fact]
        public void HideProperty_RemovesRow()
        {
            var (reg, cls, doc) = Setup();
            var (_, rows) = BuildWith(reg, cls, doc, b => b.HideProperty("BoundsScale"));

            DetailRow rendering = rows.First(c => c.Header == "Rendering");
            Assert.DoesNotContain(rendering.Children, r => r.Header == "BoundsScale");
        }

        [Fact]
        public void HideProperty_DoesNotCreateEditorControl()
        {
            // 仕様方式の証明: 非表示はエディタ Control の生成前に決まる(作ってから捨てるのではない)。
            var (reg, cls, doc) = Setup();
            var counting = new CountingEditors();
            _ = BuildWith(reg, cls, doc, b => b.HideProperty("BoundsScale"), counting);

            Assert.DoesNotContain("BoundsScale", counting.Created);
            Assert.Contains("bCastShadow", counting.Created); // 他は作られている
        }

        [Fact]
        public void HideCategory_RemovesCategoryAndChildren()
        {
            var (reg, cls, doc) = Setup();
            var (_, rows) = BuildWith(reg, cls, doc, b => b.HideCategory("Lighting"));

            Assert.DoesNotContain(rows, c => c.Header == "Lighting");
        }

        [Fact]
        public void EditCategory_DisplayName_ChangesHeaderNotKey()
        {
            // 改名で展開状態(Key)が吹き飛ばないこと。Key は内部名のまま。
            var (reg, cls, doc) = Setup();
            var (_, rows) = BuildWith(reg, cls, doc, b => b.EditCategory("Rendering", displayName: "描画"));

            DetailRow rendering = rows.First(c => c.Header == "描画");
            Assert.Equal("#Rendering", rendering.Key);
        }

        [Fact]
        public void EditCategory_SortOrderReordersCategories()
        {
            var (reg, cls, doc) = Setup();
            // 既定順は宣言順(Transform, Lighting, Rendering, Tags)。Tags を先頭へ。
            var (_, rows) = BuildWith(reg, cls, doc, b => b.EditCategory("Tags", sortOrder: 0));

            Assert.Equal("Tags", rows[0].Header);
            // 残りは既定順のまま。
            Assert.Equal(new[] { "Tags", "Transform", "Lighting", "Rendering" }, rows.Select(r => r.Header));
        }

        [Fact]
        public void MoveProperty_RelocatesToTargetCategory()
        {
            var (reg, cls, doc) = Setup();
            var (_, rows) = BuildWith(reg, cls, doc, b => b.MoveProperty("BoundsScale", "Transform"));

            Assert.DoesNotContain(rows.First(c => c.Header == "Rendering").Children, r => r.Header == "BoundsScale");
            DetailRow moved = rows.First(c => c.Header == "Transform")
                .Children.First(r => r.Header == "BoundsScale");
            Assert.Equal("#Transform/BoundsScale", moved.Key); // 展開キーは移動先に従う
        }

        [Fact]
        public void MoveProperty_ToUnknownCategory_CreatesIt()
        {
            var (reg, cls, doc) = Setup();
            var (_, rows) = BuildWith(reg, cls, doc, b => b.MoveProperty("BoundsScale", "Advanced"));

            Assert.Contains(rows, c => c.Header == "Advanced");
        }

        [Fact]
        public void SortProperty_ReordersWithinCategory()
        {
            var (reg, cls, doc) = Setup();
            // Transform 既定順: RelativeLocation, Mobility。Mobility を先頭へ。
            var (_, rows) = BuildWith(reg, cls, doc, b => b.SortProperty("Mobility", 0));

            Assert.Equal(new[] { "Mobility", "RelativeLocation" },
                rows.First(c => c.Header == "Transform").Children.Select(r => r.Header));
        }

        // ===== カスタム行 =====

        [Fact]
        public void CustomRow_AppearsInCategory_WithStableKey()
        {
            var (reg, cls, doc) = Setup();

            static void Customize(IDetailLayoutBuilder b) =>
                b.EditCategory("Utilities").AddCustomRow("Reset").NameText("Utilities");

            var (_, first) = BuildWith(reg, cls, doc, Customize);
            var (_, second) = BuildWith(reg, cls, doc, Customize);

            DetailRow row = first.First(c => c.Header == "Utilities").Children.Single();
            Assert.True(row.IsCustom);
            Assert.Equal("#Utilities/@custom:Reset", row.Key);
            // 再ビルドしてもキーが安定(展開状態の復元キー)。
            Assert.Equal(row.Key, second.First(c => c.Header == "Utilities").Children.Single().Key);
        }

        [Fact]
        public void CustomRow_DuplicateKeyInCategory_Throws()
        {
            var (reg, cls, doc) = Setup();
            Assert.Throws<ArgumentException>(() => BuildWith(reg, cls, doc, b =>
            {
                IDetailCategoryBuilder cat = b.EditCategory("Utilities");
                cat.AddCustomRow("Dup");
                cat.AddCustomRow("Dup");
            }));
        }

        [Fact]
        public void CustomRow_SortOrder_InterleavesWithProperties()
        {
            var (reg, cls, doc) = Setup();
            var (_, rows) = BuildWith(reg, cls, doc, b =>
            {
                // Transform(RelativeLocation, Mobility)の間へ差し込む。
                b.SortProperty("RelativeLocation", 0);
                b.SortProperty("Mobility", 20);
                b.EditCategory("Transform").AddCustomRow("Between").NameText("Between").SortOrder(10);
            });

            Assert.Equal(new[] { "RelativeLocation", "Between", "Mobility" },
                rows.First(c => c.Header == "Transform").Children.Select(r => r.Header));
        }

        [Fact]
        public void CustomRow_WholeRowContent_SetsIsCustomWhole()
        {
            var (reg, cls, doc) = Setup();
            var (_, rows) = BuildWith(reg, cls, doc, b =>
                b.EditCategory("Utilities").AddCustomRow("Banner").WholeRowContent(new Border()));

            DetailRow row = rows.First(c => c.Header == "Utilities").Children.Single();
            Assert.True(row.IsCustomWhole);
            Assert.False(row.IsCustomSplit);
        }

        [Fact]
        public void CustomRow_SearchText_DefaultsToNameText_AndEmptyMeansAlwaysVisible()
        {
            var (reg, cls, doc) = Setup();
            var (_, rows) = BuildWith(reg, cls, doc, b =>
            {
                IDetailCategoryBuilder cat = b.EditCategory("Utilities");
                cat.AddCustomRow("A").NameText("Reset Transform");
                cat.AddCustomRow("B").NameText("Reset Transform").FilterString("teleport");
                cat.AddCustomRow("C").ValueContent(new Button()); // 名前なし → 検索キー空 = 常に表示
            });

            List<DetailRow> custom = rows.First(c => c.Header == "Utilities").Children;
            Assert.Equal("Reset Transform", custom[0].SearchText);
            Assert.Equal("teleport", custom[1].SearchText);
            Assert.Equal(string.Empty, custom[2].SearchText);
        }

        [Fact]
        public void CustomRow_WithoutHandle_ShowValueMenuIsFalse()
        {
            var (reg, cls, doc) = Setup();
            var (_, rows) = BuildWith(reg, cls, doc, b =>
                b.EditCategory("Utilities").AddCustomRow("NoHandle").ValueContent(new Button()));

            Assert.False(rows.First(c => c.Header == "Utilities").Children.Single().ShowValueMenu);
        }

        [Fact]
        public void CustomRow_BoundTo_EnablesValueMenuAndCopy()
        {
            var (reg, cls, doc) = Setup();
            var (_, rows) = BuildWith(reg, cls, doc, b =>
                b.EditCategory("Utilities").AddCustomRow("Bound")
                    .ValueContent(new Button())
                    .BoundTo(b.GetProperty("BoundsScale")!));

            DetailRow row = rows.First(c => c.Header == "Utilities").Children.Single();
            Assert.True(row.ShowValueMenu);
            Assert.True(row.CanCopy);
        }

        // ===== 複数選択(最重要) =====

        private static (TypeRegistry reg, DetailRowContext ctx, DetailLayoutBuilder builder,
            List<DetailRow> rows, StructValue a, StructValue b) SetupMulti()
        {
            TypeRegistry reg = MockSchemaProvider.Build();
            ZnClass cls = reg.FindClass("StaticMeshComponent")!;
            StructValue a = DefaultValues.ForClass(reg, cls);
            StructValue b = DefaultValues.ForClass(reg, cls);
            DetailRowContext ctx = Ctx(reg);
            var targets = new IPropertyTarget[] { new DocumentTarget(a), new DocumentTarget(b) };
            var builder = new DetailLayoutBuilder(ctx, new[] { cls, cls }, reg.GetAllFields(cls), targets);
            DetailLayout layout = builder.Freeze();
            return (reg, ctx, builder, DetailRowBuilder.Build(ctx, layout), a, b);
        }

        [Fact]
        public void MultiSelect_LayoutBuilder_ExposesAllSelectedTargets()
        {
            var (_, _, builder, _, _, _) = SetupMulti();
            Assert.Equal(2, ((IDetailLayoutBuilder)builder).SelectedTargets.Count);
            Assert.Equal(2, ((IDetailLayoutBuilder)builder).SelectedClasses.Count);
        }

        [Fact]
        public void MultiSelect_GetProperty_ReturnsSameHandleInstanceAsRow()
        {
            // ハンドル同一性の契約(トップレベル)。別インスタンスだと custom 行から書いても
            // 行の変更マーク再計算・ValueChanged 通知が飛ばない。
            var (_, _, builder, rows, _, _) = SetupMulti();
            DetailRow bounds = rows.First(c => c.Header == "Rendering")
                .Children.First(r => r.Header == "BoundsScale");

            Assert.Same(((IDetailLayoutBuilder)builder).GetProperty("BoundsScale"), bounds.Handle);
        }

        [Fact]
        public void MultiSelect_HandleSet_AppliesToAllTargets()
        {
            // customization の GetProperty 経由の Set が全対象へ届く(カスタムボタンの経路)。
            var (_, _, builder, _, a, b) = SetupMulti();
            ((IDetailLayoutBuilder)builder).GetProperty("BoundsScale")!.SetDouble(5.0);

            Assert.Equal(5.0, ((ScalarValue)a.Fields["BoundsScale"]).AsDouble());
            Assert.Equal(5.0, ((ScalarValue)b.Fields["BoundsScale"]).AsDouble());
        }

        [Fact]
        public void MultiSelect_SharedHandle_FiresRowRecompute()
        {
            // 共有の証明: customization 側ハンドルで Set → 行の IsModified が動く。
            var (_, _, builder, rows, _, _) = SetupMulti();
            DetailRow bounds = rows.First(c => c.Header == "Rendering")
                .Children.First(r => r.Header == "BoundsScale");

            Assert.False(bounds.IsModified);
            ((IDetailLayoutBuilder)builder).GetProperty("BoundsScale")!.SetDouble(7.5);
            Assert.True(bounds.IsModified);
        }

        // ===== 破棄契約 =====

        [Fact]
        public void Layout_Dispose_ReleasesOwnedDisposables_InReverseOrder()
        {
            var (reg, cls, doc) = Setup();
            var released = new List<string>();
            var (layout, _) = BuildWith(reg, cls, doc, b =>
            {
                b.OwnDisposable(new Releaser("first", released));
                b.OwnDisposable(new Releaser("second", released));
            });

            layout.Dispose();
            layout.Dispose(); // 二重 Dispose は無害

            Assert.Equal(new[] { "second", "first" }, released);
        }

        private sealed class Releaser : IDisposable
        {
            private readonly string _name;
            private readonly List<string> _log;
            public Releaser(string name, List<string> log) { _name = name; _log = log; }
            public void Dispose() => _log.Add(_name);
        }
    }
}
