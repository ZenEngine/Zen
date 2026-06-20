using System;
using System.Collections.Generic;
using System.IO;
using System.Linq;
using Xunit;
using ZenEditor.Reflection;
using ZenEditor.Reflection.Config;

namespace ZenEditor.Tests
{
    public enum TestGizmo { Translate, Rotate, Scale }

    public sealed class TestGridConfig
    {
        [Config] public double Size { get; set; } = 1.0;
        [Config] public bool Snap { get; set; } = false;
    }

    [ConfigSection("Editor.Test")]
    public sealed class TestConfig
    {
        [Config] public bool ShowGrid { get; set; } = true;
        [Config(Min = 10, Max = 170, Category = "View")] public float Fov { get; set; } = 90f;
        [Config] public int MaxItems { get; set; } = 100;
        [Config] public string Title { get; set; } = "Zen";
        [Config] public TestGizmo Gizmo { get; set; } = TestGizmo.Translate;
        [Config] public TestGridConfig Grid { get; set; } = new();
        [Config] public List<int> Recent { get; set; } = new();

        // 非 [Config] は対象外。
        public int Ignored { get; set; } = 7;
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

            Assert.Equal("Editor.Test", schema.Section);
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
            // 非 [Config] は除外。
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
            File.WriteAllText(baseFile, "[Editor.Test]\nMaxItems = 5\nFov = 30.0\n");
            File.WriteAllText(_userFile, "[Editor.Test]\nFov = 60.0\n");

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

            // PropertyGrid が StructValue を編集する想定。
            ((ScalarValue)session.Values.Fields["Fov"]).Boxed = 45.0;
            session.Save();

            var reloaded = new ConfigService(_userFile).Load<TestConfig>();
            Assert.Equal(45f, reloaded.Fov);
        }
    }
}
