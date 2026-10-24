using System;
using System.Collections.Generic;
using System.ComponentModel;
using System.IO;
using System.Linq;
using Xunit;
using ZenEditor.Reflection;
using ZenEditor.Reflection.Config;
using ZenEditor.Settings;

namespace ZenEditor.Tests
{
    public enum TestGizmo { Translate, Rotate, Scale }

    public sealed class TestGridConfig
    {
        public double Size { get; set; } = 1.0;
        public bool Snap { get; set; } = false;
    }

    [SettingsFile(SettingsFileType.PerUser)]
    public sealed class TestConfig
    {
        public bool ShowGrid { get; set; } = true;
        [Min(10)][Max(170)][Category("View")] public float Fov { get; set; } = 90f;
        public int MaxItems { get; set; } = 100;
        public string Title { get; set; } = "Zen";
        public TestGizmo Gizmo { get; set; } = TestGizmo.Translate;
        public TestGridConfig Grid { get; set; } = new();
        public List<int> Recent { get; set; } = new();

        // [Browsable(false)] は対象外。
        [Browsable(false)] public int Ignored { get; set; } = 7;
    }

    public class ConfigSystemTests : IDisposable
    {
        private readonly string _dir;
        private readonly string _userFile;

        public ConfigSystemTests()
        {
            _dir = Path.Combine(Path.GetTempPath(), "zen-config-tests-" + Guid.NewGuid().ToString("N"));
            Directory.CreateDirectory(_dir);
            _userFile = Path.Combine(_dir, "UserEditor.toml");
        }

        public void Dispose()
        {
            try { Directory.Delete(_dir, recursive: true); } catch { /* best effort */ }
        }

        // ===== ConfigReflector: schema =====

        [Fact]
        public void Schema_MapsClrTypesToKinds()
        {
            ConfigSchema schema = ConfigReflector.BuildSchema(typeof(TestConfig));

            Assert.Equal("TestConfig", schema.Section); // セクション名 = クラス名
            Property Field(string n) => schema.Root.Fields.First(f => f.Name == n);

            Assert.Equal(TypeKind.Bool, Field("ShowGrid").Type.Kind);
            Assert.Equal(TypeKind.Float, Field("Fov").Type.Kind);
            Assert.Equal(TypeKind.Int, Field("MaxItems").Type.Kind);
            Assert.Equal(TypeKind.String, Field("Title").Type.Kind);
            Assert.Equal(TypeKind.Enum, Field("Gizmo").Type.Kind);
            Assert.Equal(TypeKind.Struct, Field("Grid").Type.Kind);
            Assert.Equal(TypeKind.Array, Field("Recent").Type.Kind);

            // 範囲メタが Property.Meta に載る。
            Assert.Equal("10", Field("Fov").GetMeta("ClampMin"));
            // [Browsable(false)] は除外。
            Assert.DoesNotContain(schema.Root.Fields, f => f.Name == "Ignored");
            // enum/struct 定義が registry に登録される。
            Assert.NotNull(schema.Registry.Find(ConfigReflector.TypeIdOf(typeof(TestGizmo))));
            Assert.NotNull(schema.Registry.Find(ConfigReflector.TypeIdOf(typeof(TestGridConfig))));
        }

        // ===== ConfigReflector: value round-trip =====

        [Fact]
        public void Values_RoundTrip_CSharpToStructValueAndBack()
        {
            var src = new TestConfig { Fov = 120f, Title = "Hi", Gizmo = TestGizmo.Rotate };
            src.Grid.Size = 5.0;
            src.Recent.AddRange(new[] { 1, 2, 3 });

            StructValue sv = ConfigReflector.ReadValues(src);
            var dst = new TestConfig();
            ConfigReflector.WriteValues(dst, sv);

            Assert.Equal(120f, dst.Fov);
            Assert.Equal("Hi", dst.Title);
            Assert.Equal(TestGizmo.Rotate, dst.Gizmo);
            Assert.Equal(5.0, dst.Grid.Size);
            Assert.Equal(new[] { 1, 2, 3 }, dst.Recent);
        }

        // ===== Service: sparse save / load =====

        [Fact]
        public void Save_WritesOnlyChangedFields_AndLoadApplies()
        {
            var svc = new ConfigService(_userFile);
            var cfg = svc.Load<TestConfig>();
            cfg.Fov = 60f; // 既定 90 から変更
            svc.Save(cfg);

            string toml = File.ReadAllText(_userFile);
            Assert.Contains("Fov", toml);
            Assert.DoesNotContain("Title", toml);   // 既定のまま → 書かれない(スパース)
            Assert.DoesNotContain("ShowGrid", toml);

            var reloaded = new ConfigService(_userFile).Load<TestConfig>();
            Assert.Equal(60f, reloaded.Fov);
            Assert.Equal("Zen", reloaded.Title); // 既定が効く
        }

        [Fact]
        public void Save_ResetToDefault_RemovesSection()
        {
            var svc = new ConfigService(_userFile);
            var cfg = svc.Load<TestConfig>();
            cfg.Fov = 60f;
            svc.Save(cfg);

            cfg.Fov = 90f; // 既定へ戻す
            svc.Save(cfg);

            string toml = File.ReadAllText(_userFile);
            Assert.DoesNotContain("Fov", toml); // 節ごと消えている
        }

        [Fact]
        public void Layering_BaseThenUser_Overrides()
        {
            string baseFile = Path.Combine(_dir, "ProjectEditor.toml");
            File.WriteAllText(baseFile, "[TestConfig]\nMaxItems = 5\nFov = 30.0\n");
            File.WriteAllText(_userFile, "[TestConfig]\nFov = 60.0\n");

            var svc = new ConfigService(_userFile, new[] { baseFile });
            var cfg = svc.Load<TestConfig>();

            Assert.Equal(5, cfg.MaxItems);  // base 層
            Assert.Equal(60f, cfg.Fov);     // user が base を上書き
            Assert.True(cfg.ShowGrid);      // どの層にも無い → C# 既定
        }

        // ===== Edit session (PropertyGrid 経路) =====

        [Fact]
        public void Open_EditValues_Save_Persists()
        {
            var svc = new ConfigService(_userFile);
            ConfigEditSession session = svc.Open<TestConfig>();

            // PropertyGrid が NativeTarget 経由でインスタンスを write-through 編集する想定。
            IValueSlot fov = session.Target.Slot(session.Schema.Root.Fields.First(f => f.Name == "Fov"));
            fov.Set(new ScalarValue(45.0));
            session.Save();

            var reloaded = new ConfigService(_userFile).Load<TestConfig>();
            Assert.Equal(45f, reloaded.Fov);
        }
    }
}
