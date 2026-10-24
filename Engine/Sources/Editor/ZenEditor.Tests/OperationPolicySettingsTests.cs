using System;
using System.Collections.Generic;
using System.IO;
using Xunit;
using ZenEditor.App.Operations;
using ZenEditor.Operations;
using ZenEditor.Operations.Headless;
using ZenEditor.Settings;

namespace ZenEditor.Tests
{
    /// <summary>
    /// 実行方針の結線(Docs/Design/AgentOperations.md §8): プロジェクト設定(Config/Operations.toml)が両ホストの方針になり、
    /// 起動引数は厳しくする方向にしか効かず、設定の変更に再起動なしで追従し、壊れた設定で「全部許可」にならないこと。
    /// </summary>
    public sealed class OperationPolicySettingsTests : IDisposable
    {
        private readonly string _configDir = Path.Combine(Path.GetTempPath(), "ZenOpsPolicy_" + Guid.NewGuid().ToString("N"), "Config");

        public OperationPolicySettingsTests() => Directory.CreateDirectory(_configDir);

        public void Dispose()
        {
            try
            {
                Directory.Delete(Path.GetDirectoryName(_configDir)!, recursive: true);
            }
            catch (IOException)
            {
            }
        }

        private static readonly OperationDescriptor Write = OperationDescriptor.FromRequestType(typeof(OperationRoutingTests.WriteRequest))!;
        private static readonly OperationDescriptor Read = OperationDescriptor.FromRequestType(typeof(OperationRoutingTests.ReadRequest))!;
        private static readonly OperationDescriptor Bulk = OperationDescriptor.FromRequestType(typeof(OperationRoutingTests.BulkRequest))!;

        private string SettingsFile => ConfigService.ProjectFileOf(_configDir, typeof(OperationsProjectSettings));

        private void Save(OperationsProjectSettings settings)
        {
            new ConfigService(SettingsFile, projectConfigDir: _configDir).Save(settings);
            // 読み直しの判定は更新時刻。同じ時刻の刻みに 2 回書いても読み直すよう、テストでは時刻を進める。
            File.SetLastWriteTimeUtc(SettingsFile, File.GetLastWriteTimeUtc(SettingsFile).AddSeconds(_saves++ + 1));
        }

        private int _saves;

        [Fact]
        public void Builder_ArgumentsOnlyTighten()
        {
            OperationPolicy open = OperationPolicyBuilder.Build(new OperationsProjectSettings(), readOnlyArgument: false, denyArguments: null);
            Assert.Null(open.Check(Write));

            // 設定の禁止は引数が何であっても残る。引数は足すだけ。
            var settings = new OperationsProjectSettings { Deny = { "route.write" } };
            OperationPolicy fromSettings = OperationPolicyBuilder.Build(settings, false, Array.Empty<string>());
            Assert.Equal(OperationErrorKind.PolicyDenied, fromSettings.Check(Write)!.Kind);
            Assert.Null(fromSettings.Check(Bulk));
            OperationPolicy plusArgument = OperationPolicyBuilder.Build(settings, false, new[] { "route.bulk" });
            Assert.NotNull(plusArgument.Check(Write));
            Assert.NotNull(plusArgument.Check(Bulk));

            OperationPolicy readOnly = OperationPolicyBuilder.Build(new OperationsProjectSettings(), readOnlyArgument: true, null);
            Assert.NotNull(readOnly.Check(Write));
            Assert.Null(readOnly.Check(Read));

            Assert.Equal(new[] { "a.b", "game", "capability:eval" }, OperationPolicyBuilder.SplitArgument("a.b, game capability:eval"));
            Assert.Empty(OperationPolicyBuilder.SplitArgument(null));
        }

        [Fact]
        public void ProjectPolicy_NoSettingsFile_AllowsEverything()
        {
            var policy = new ProjectOperationPolicy(_configDir);
            Assert.Null(policy.Check(Write));
            Assert.Equal(string.Empty, policy.LoadError);

            var noProject = new ProjectOperationPolicy(projectConfigDir: null, readOnlyArgument: true);
            Assert.NotNull(noProject.Check(Write)); // プロジェクト無しでも引数は効く
            Assert.Null(noProject.SourceFilePath);
        }

        [Fact]
        public void ProjectPolicy_ReadsTheProjectSettings_AndFollowsChanges()
        {
            Save(new OperationsProjectSettings { Deny = { "route" } }); // group
            var policy = new ProjectOperationPolicy(_configDir);
            Assert.Equal(OperationErrorKind.PolicyDenied, policy.Check(Write)!.Kind);
            Assert.Equal(OperationErrorKind.PolicyDenied, policy.Check(Read)!.Kind);

            // 常駐ホスト(エディタ / zen mcp)は再起動なしで設定の変更に追従する。
            Save(new OperationsProjectSettings { ReadOnly = true });
            Assert.NotNull(policy.Check(Write));
            Assert.Null(policy.Check(Read));

            Save(new OperationsProjectSettings());
            Assert.Null(policy.Check(Write));
        }

        // 壊れた設定で「全部許可」に落ちない: 直前の方針を使い続け、一度も読めていなければ読み取り専用。理由は LoadError に残る。
        [Fact]
        public void ProjectPolicy_BrokenSettings_FailClosed()
        {
            File.WriteAllText(SettingsFile, "[OperationsProjectSettings\nDeny = [[[");
            var neverLoaded = new ProjectOperationPolicy(_configDir);
            Assert.NotNull(neverLoaded.Check(Write));
            Assert.Null(neverLoaded.Check(Read));
            Assert.NotEqual(string.Empty, neverLoaded.LoadError);

            File.Delete(SettingsFile); // 壊れたファイルの上へは設定サービスも保存できない
            Save(new OperationsProjectSettings { Deny = { "route.write" } });
            var policy = new ProjectOperationPolicy(_configDir);
            Assert.NotNull(policy.Check(Write));
            Assert.Null(policy.Check(Bulk));
            File.WriteAllText(SettingsFile, "[OperationsProjectSettings\nDeny = [[[");
            File.SetLastWriteTimeUtc(SettingsFile, DateTime.UtcNow.AddMinutes(5));
            Assert.NotNull(policy.Check(Write));    // 直前の方針のまま
            Assert.Null(policy.Check(Bulk));
            Assert.NotEqual(string.Empty, policy.LoadError);
        }

        // 設定サービスは型の合わない値を黙って既定値にする(Deny = "x" → 空の禁止リスト)。方針ではそれを「読めなかった」として扱う。
        [Theory]
        [InlineData("[OperationsProjectSettings]\nDeny = \"route.write\"\n")]
        [InlineData("[OperationsProjectSettings]\nDeny = [1, 2]\n")]
        [InlineData("[OperationsProjectSettings]\nReadOnly = \"yes\"\n")]
        [InlineData("[OperationsProjectSettings]\nDenny = [\"route.write\"]\n")]
        public void ProjectPolicy_WrongShape_FailsClosed(string toml)
        {
            File.WriteAllText(SettingsFile, toml);
            var neverLoaded = new ProjectOperationPolicy(_configDir);
            Assert.NotNull(neverLoaded.Check(Write)); // 読み取り専用へ倒れる
            Assert.Null(neverLoaded.Check(Read));
            Assert.NotEqual(string.Empty, neverLoaded.LoadError);

            // 直前に読めていた禁止は、型の合わない書き換えで失われない。
            File.Delete(SettingsFile);
            Save(new OperationsProjectSettings { Deny = { "route.bulk" } });
            var policy = new ProjectOperationPolicy(_configDir);
            Assert.NotNull(policy.Check(Bulk));
            Assert.Null(policy.Check(Write));
            File.WriteAllText(SettingsFile, toml);
            File.SetLastWriteTimeUtc(SettingsFile, DateTime.UtcNow.AddMinutes(5));
            Assert.NotNull(policy.Check(Bulk));
            Assert.Null(policy.Check(Write));
            Assert.NotEqual(string.Empty, policy.LoadError);
        }

        [Fact]
        public void ProjectPolicy_WellFormedFile_IsAccepted()
        {
            File.WriteAllText(SettingsFile, "[OperationsProjectSettings]\nReadOnly = false\nDeny = [\"route.write\", \"capability:eval\"]\n");
            var policy = new ProjectOperationPolicy(_configDir);
            Assert.NotNull(policy.Check(Write));
            Assert.Null(policy.Check(Bulk));
            Assert.Equal(string.Empty, policy.LoadError);
        }

        [Fact]
        public void EditorArguments_AreParsed()
        {
            ProjectOperationPolicy none = EditorOperationPolicy.Create(new[] { "ZenEditor.App.exe", "--project", "x.znproj" });
            Assert.Null(none.Check(Write));

            ProjectOperationPolicy readOnly = EditorOperationPolicy.Create(new[] { "exe", EditorOperationPolicy.ReadOnlyArgument });
            Assert.NotNull(readOnly.Check(Write));
            Assert.Null(readOnly.Check(Read));

            ProjectOperationPolicy denyEquals = EditorOperationPolicy.Create(new[] { "exe", "--ops-deny=route.write,route.bulk" });
            Assert.NotNull(denyEquals.Check(Write));
            Assert.NotNull(denyEquals.Check(Bulk));
            Assert.Null(denyEquals.Check(Read));

            ProjectOperationPolicy denySeparate = EditorOperationPolicy.Create(new List<string> { "exe", "--ops-deny", "route.bulk" });
            Assert.Null(denySeparate.Check(Write));
            Assert.NotNull(denySeparate.Check(Bulk));
        }
    }
}
