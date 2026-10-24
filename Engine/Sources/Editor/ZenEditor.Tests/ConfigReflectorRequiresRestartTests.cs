using System.Linq;
using Xunit;
using ZenEditor.App.Config;
using ZenEditor.Reflection;
using ZenEditor.Reflection.Config;

namespace ZenEditor.Tests
{
    /// <summary>
    /// [RequiresRestart] は値の型を変えず、UI 用メタ(RequiresRestart)だけを足す。
    /// 「変更しても即座には効かない設定」を、説明文ではなく機械的に引ける形にするためのもの。
    /// </summary>
    public class ConfigReflectorRequiresRestartTests
    {
        private sealed class Holder
        {
            [RequiresRestart(RestartScope.Runtime)]
            public string Arguments { get; set; } = string.Empty;

            [RequiresRestart(RestartScope.RuntimeAndEditor)]
            public bool Experimental { get; set; }

            public float Immediate { get; set; }
        }

        [Fact]
        public void RequiresRestartAttribute_BecomesMeta()
        {
            ZnClass root = ConfigReflector.BuildSchema(typeof(Holder)).Root;

            Property arguments = Assert.Single(root.Fields, f => f.Name == "Arguments");
            Assert.Equal("Runtime", arguments.GetMeta("RequiresRestart"));
            Assert.Equal(TypeKind.String, arguments.Type.Kind); // 値の型は変わらない

            // 範囲は必須引数。エディタごと上げ直す必要があるものは別の値になる。
            Assert.Equal("RuntimeAndEditor",
                Assert.Single(root.Fields, f => f.Name == "Experimental").GetMeta("RequiresRestart"));

            // 付けていない設定には出ない(= 変更が即座に効く、が既定)。
            Assert.Null(Assert.Single(root.Fields, f => f.Name == "Immediate").GetMeta("RequiresRestart"));
        }

        [Fact]
        public void RuntimeSettings_MarksTheStartupOnlyValues()
        {
            // 起動時にしか読まれない値(exe パス・起動引数)は全部印が付いている。
            // 説明文に「次回起動から有効」と書く運用の置き換えなので、文章側には残さない。
            ZnClass root = ConfigReflector.BuildSchema(typeof(RuntimeSettings)).Root;

            foreach (string name in new[] { "DebugRuntimeExe", "ReleaseRuntimeExe", "RuntimeArguments" })
            {
                Property property = Assert.Single(root.Fields, f => f.Name == name);
                Assert.Equal("Runtime", property.GetMeta("RequiresRestart"));
                Assert.DoesNotContain("次回", property.GetMeta("ToolTip") ?? string.Empty);
            }
        }

        [Fact]
        public void RestartAwareSettings_CanBeEnumerated()
        {
            // 「どの設定が再起動を要するか」を機械的に列挙できる(再起動を促す導線を後から足すための前提)。
            ZnClass root = ConfigReflector.BuildSchema(typeof(Holder)).Root;
            string[] needRestart = root.Fields
                .Where(f => f.GetMeta("RequiresRestart") != null)
                .Select(f => f.Name)
                .OrderBy(n => n, System.StringComparer.Ordinal)
                .ToArray();

            Assert.Equal(new[] { "Arguments", "Experimental" }, needRestart);
        }
    }
}
