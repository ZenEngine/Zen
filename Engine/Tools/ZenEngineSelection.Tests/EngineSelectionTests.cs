using System.Text.Json.Nodes;
using Xunit;
using ZenEngineSelection;

namespace ZenEngineSelection.Tests
{
    /// <summary>一時フォルダにエンジン・プロジェクト・Engines.json を作る(各自の PC の登録には触らない)。</summary>
    internal sealed class Sandbox : IDisposable
    {
        public Sandbox()
        {
            Root = Path.Combine(Path.GetTempPath(), "ZenEngineSelectionTests", Guid.NewGuid().ToString("N"));
            Directory.CreateDirectory(Root);
            Registry = new EngineRegistry(Path.Combine(Root, "LocalAppData"));
        }

        public string Root { get; }

        public EngineRegistry Registry { get; }

        /// <summary>エンジンを作る(Engine.json + 同梱プロジェクト一覧)。戻り値 = ルート。</summary>
        public string MakeEngine(string relative, string version, params string[] projects)
        {
            string root = Path.Combine(Root, relative);
            Directory.CreateDirectory(root);
            var json = new JsonObject
            {
                ["fileVersion"] = 1,
                ["name"] = "zen",
                ["version"] = version,
                ["projects"] = new JsonArray(projects.Select(p => (JsonNode)JsonValue.Create(p)!).ToArray()),
                ["editor"] = new JsonArray(JsonValue.Create("Bin/Release/Editor.exe"), JsonValue.Create("Bin/Debug/Editor.exe")),
                ["generateProjectFiles"] = "Generate.bat",
            };
            File.WriteAllText(Path.Combine(root, EngineDescriptor.FileName), json.ToJsonString());
            return root;
        }

        public ProjectFile MakeProject(string relativeFile, string engineVersion)
        {
            string file = Path.Combine(Root, relativeFile);
            Directory.CreateDirectory(Path.GetDirectoryName(file)!);
            File.WriteAllText(file, $"# Zen project file (TOML)\nFileVersion = 1\nEngineVersion = \"{engineVersion}\"\n");
            return ProjectFile.Load(file);
        }

        public void Dispose()
        {
            try
            {
                Directory.Delete(Root, recursive: true);
            }
            catch (IOException)
            {
                // 後片付けの失敗はテストの結果にしない(一時フォルダ)。
            }
        }
    }

    public sealed class EngineResolverTests
    {
        [Fact]
        public void OverrideWinsOverAncestorAndRegistry()
        {
            using var s = new Sandbox();
            string ancestor = s.MakeEngine("Repo", "0.1.0", "Game/Game.znproj");
            string other = s.MakeEngine("Other", "0.2.0");
            s.Registry.Register(ancestor);
            ProjectFile project = s.MakeProject("Repo/Game/Game.znproj", "0.1.0");
            EngineSelectionOverride.Write(project, other);

            EngineResolution r = EngineResolver.Resolve(project, s.Registry);

            Assert.Equal(EngineSource.Override, r.Source);
            Assert.Equal(Path.GetFullPath(other), r.Engine!.Root);
            Assert.Equal("0.2.0", r.Engine.Version); // 版が違っても個人が選んだものを使う
        }

        [Fact]
        public void OverridePointingToMissingEngineStopsInsteadOfFallingBack()
        {
            using var s = new Sandbox();
            string ancestor = s.MakeEngine("Repo", "0.1.0", "Game/Game.znproj");
            ProjectFile project = s.MakeProject("Repo/Game/Game.znproj", "0.1.0");
            EngineSelectionOverride.Write(project, Path.Combine(s.Root, "Deleted"));

            var ex = Assert.Throws<EngineSelectionException>(() => EngineResolver.Resolve(project, s.Registry));
            Assert.Contains("個人の上書き", ex.Message); // 何が原因か(上書きの指す先)を言う
            Assert.Contains("Deleted", ex.Message);
            Assert.True(EngineDescriptor.Exists(ancestor)); // 親のエンジンがあっても黙ってそちらへ行かない
        }

        [Fact]
        public void AncestorEngineIsUsedWhenItListsTheProject()
        {
            using var s = new Sandbox();
            string repo = s.MakeEngine("Repo", "0.1.0", "Samples/Game/Game.znproj");
            ProjectFile project = s.MakeProject("Repo/Samples/Game/Game.znproj", "9.9.9"); // 版は見ない(同じリポジトリ)

            EngineResolution r = EngineResolver.Resolve(project, s.Registry);

            Assert.Equal(EngineSource.Ancestor, r.Source);
            Assert.Equal(Path.GetFullPath(repo), r.Engine!.Root);
        }

        [Fact]
        public void AncestorThatDoesNotListTheProjectIsSkipped()
        {
            using var s = new Sandbox();
            s.MakeEngine("Repo", "0.1.0", "Samples/Listed/Listed.znproj");
            string registered = s.MakeEngine("Installed", "0.3.0");
            s.Registry.Register(registered);
            ProjectFile project = s.MakeProject("Repo/Scratch/Mine.znproj", "0.3.0");

            EngineResolution r = EngineResolver.Resolve(project, s.Registry);

            Assert.Equal(EngineSource.Registry, r.Source);
            Assert.Equal(Path.GetFullPath(registered), r.Engine!.Root);
        }

        [Fact]
        public void RegistryRequiresExactVersionAndListsWhatIsRegistered()
        {
            using var s = new Sandbox();
            string a = s.MakeEngine("A", "0.1.0");
            string b = s.MakeEngine("B", "0.2.0");
            s.Registry.Register(a);
            s.Registry.Register(b);

            Assert.Equal(Path.GetFullPath(b), EngineResolver.Resolve(s.MakeProject("P1/P.znproj", "0.2.0"), s.Registry).Engine!.Root);

            // 0.1 と 0.1.0 は別(範囲や前方一致で拾わない)。
            var ex = Assert.Throws<EngineSelectionException>(
                () => EngineResolver.Resolve(s.MakeProject("P2/P.znproj", "0.1"), s.Registry));
            Assert.Contains("0.1", ex.Message);
            Assert.Contains("zen 0.1.0", ex.Message);
            Assert.Contains("zen 0.2.0", ex.Message);
        }

        [Fact]
        public void SameVersionRegisteredTwiceIsAmbiguous()
        {
            using var s = new Sandbox();
            string a = s.MakeEngine("CloneA", "0.1.0");
            string b = s.MakeEngine("CloneB", "0.1.0");
            s.Registry.Register(a);
            s.Registry.Register(b);
            ProjectFile project = s.MakeProject("P/P.znproj", "0.1.0");

            EngineResolution r = EngineResolver.Resolve(project, s.Registry);

            Assert.True(r.IsAmbiguous);
            Assert.Equal(2, r.Candidates.Count);

            // 選んだ結果を個人の上書きへ保存すると、次からは聞かれない。
            EngineSelectionOverride.Write(project, b);
            EngineResolution again = EngineResolver.Resolve(project, s.Registry);
            Assert.False(again.IsAmbiguous);
            Assert.Equal(Path.GetFullPath(b), again.Engine!.Root);
        }

        [Fact]
        public void MissingRegisteredEngineIsReportedNotUsed()
        {
            using var s = new Sandbox();
            string gone = s.MakeEngine("Gone", "0.1.0");
            s.Registry.Register(gone);
            Directory.Delete(gone, recursive: true);

            IReadOnlyList<RegisteredEngine> engines = s.Registry.ReadEngines();
            Assert.Single(engines);
            Assert.False(engines[0].IsAvailable);
            Assert.Contains("見つからない", engines[0].Describe());

            var ex = Assert.Throws<EngineSelectionException>(
                () => EngineResolver.Resolve(s.MakeProject("P/P.znproj", "0.1.0"), s.Registry));
            Assert.Contains("見つからない", ex.Message);
        }

        [Fact]
        public void ExplicitSwitchDoesNotOverwriteANewerOverrideFile()
        {
            using var s = new Sandbox();
            string engine = s.MakeEngine("Engine", "0.1.0");
            ProjectFile project = s.MakeProject("P/P.znproj", "0.1.0");
            string file = EngineSelectionOverride.FilePathFor(project);
            Directory.CreateDirectory(Path.GetDirectoryName(file)!);
            const string future = "{ \"fileVersion\": 99, \"enginePath\": \"X:/Future\", \"extra\": 1 }";
            File.WriteAllText(file, future);

            var ex = Assert.Throws<EngineSelectionException>(() => EngineSelectionOverride.Write(project, engine));
            Assert.Contains("新しい形式", ex.Message);
            Assert.Equal(future, File.ReadAllText(file));

            // 壊れているだけなら書き直せる(選択ツールだけが書くファイル)。
            foreach (string broken in new[] { "{ broken", "[]", "{ \"fileVersion\": \"broken\" }", "{ \"fileVersion\": 1.5 }" })
            {
                File.WriteAllText(file, broken);
                Assert.Throws<EngineSelectionException>(() => EngineResolver.Resolve(project, s.Registry)); // 読む側は理由付きで止まる
                EngineSelectionOverride.Write(project, engine);
                Assert.Equal(Path.GetFullPath(engine), Path.GetFullPath(EngineSelectionOverride.Read(project)!));
            }
        }

        [Fact]
        public void ProjectWithoutEngineVersionIsRejected()
        {
            using var s = new Sandbox();
            string file = Path.Combine(s.Root, "NoVersion.znproj");
            File.WriteAllText(file, "FileVersion = 1\n");
            var ex = Assert.Throws<EngineSelectionException>(() => ProjectFile.Load(file));
            Assert.Contains("EngineVersion", ex.Message);
        }
    }

    public sealed class EngineRegistryTests
    {
        [Fact]
        public void RegisterIsIdempotentAcrossPathSpellings()
        {
            using var s = new Sandbox();
            string root = s.MakeEngine("Engine", "0.1.0");

            Assert.True(s.Registry.Register(root));
            Assert.False(s.Registry.Register(root.Replace('\\', '/') + "/"));
            Assert.Single(s.Registry.ReadPaths());

            Assert.True(s.Registry.Unregister(root + "\\"));
            Assert.Empty(s.Registry.ReadPaths());
            Assert.False(s.Registry.Unregister(root));
        }

        [Fact]
        public void RegisteringAFolderWithoutEngineJsonFails()
        {
            using var s = new Sandbox();
            string empty = Path.Combine(s.Root, "NotAnEngine");
            Directory.CreateDirectory(empty);
            Assert.Throws<EngineSelectionException>(() => s.Registry.Register(empty));
            Assert.False(File.Exists(s.Registry.FilePath));
        }

        [Fact]
        public void NewerFileVersionIsNotReadNorOverwritten()
        {
            using var s = new Sandbox();
            Directory.CreateDirectory(Path.GetDirectoryName(s.Registry.FilePath)!);
            const string future = "{ \"fileVersion\": 99, \"engines\": [ { \"path\": \"X:/Future\", \"extra\": 1 } ] }";
            File.WriteAllText(s.Registry.FilePath, future);
            string root = s.MakeEngine("Engine", "0.1.0");

            var ex = Assert.Throws<EngineSelectionException>(() => s.Registry.Register(root));
            Assert.Contains("新しい形式", ex.Message);
            Assert.Equal(future, File.ReadAllText(s.Registry.FilePath));
            Assert.Throws<EngineSelectionException>(() => s.Registry.ReadPaths());
        }

        [Fact]
        public void ConcurrentRegistrationsAreAllKept()
        {
            using var s = new Sandbox();
            string[] roots = Enumerable.Range(0, 12).Select(i => s.MakeEngine($"E{i}", $"0.{i}.0")).ToArray();

            Parallel.ForEach(roots, new ParallelOptions { MaxDegreeOfParallelism = roots.Length }, root =>
                new EngineRegistry(Path.GetDirectoryName(s.Registry.FilePath)!).Register(root));

            IReadOnlyList<string> paths = s.Registry.ReadPaths();
            Assert.Equal(roots.Length, paths.Count);
            foreach (string root in roots)
            {
                Assert.Contains(paths, p => string.Equals(Path.GetFullPath(p), Path.GetFullPath(root), StringComparison.OrdinalIgnoreCase));
            }
            Assert.False(File.Exists(s.Registry.FilePath + ".lock"));
        }
    }

    public sealed class EngineDescriptorTests
    {
        [Fact]
        public void FindEditorPicksTheNewestBuildAndReportsWhenNoneExists()
        {
            using var s = new Sandbox();
            string root = s.MakeEngine("Engine", "0.1.0");
            EngineDescriptor engine = EngineDescriptor.Load(root);

            var ex = Assert.Throws<EngineSelectionException>(() => engine.FindEditor());
            Assert.Contains(Path.Combine("Bin", "Release", "Editor.exe"), ex.Message);
            Assert.Contains(Path.Combine("Bin", "Debug", "Editor.exe"), ex.Message);

            string release = Path.Combine(root, "Bin", "Release", "Editor.exe");
            string debug = Path.Combine(root, "Bin", "Debug", "Editor.exe");
            Directory.CreateDirectory(Path.GetDirectoryName(release)!);
            Directory.CreateDirectory(Path.GetDirectoryName(debug)!);
            File.WriteAllText(release, "");
            File.WriteAllText(debug, "");
            File.SetLastWriteTimeUtc(release, DateTime.UtcNow.AddHours(-1));
            File.SetLastWriteTimeUtc(debug, DateTime.UtcNow);
            Assert.Equal(Path.GetFullPath(debug), engine.FindEditor()); // 古い Release より新しい Debug

            File.SetLastWriteTimeUtc(release, DateTime.UtcNow.AddHours(1));
            Assert.Equal(Path.GetFullPath(release), engine.FindEditor());
        }

        [Fact]
        public void CommentsInEngineJsonAreRejected()
        {
            // エディタのビルドは同じファイルから正規表現で版を取り出すので、コメント内の "version" で食い違わないよう拒否する。
            using var s = new Sandbox();
            string root = Path.Combine(s.Root, "Commented");
            Directory.CreateDirectory(root);
            File.WriteAllText(Path.Combine(root, EngineDescriptor.FileName),
                "{ /* \"version\": \"0.0.0\" */ \"fileVersion\": 1, \"name\": \"zen\", \"version\": \"0.1.0\" }");
            Assert.Throws<EngineSelectionException>(() => EngineDescriptor.Load(root));
        }

        [Fact]
        public void NewerEngineJsonIsRejected()
        {
            using var s = new Sandbox();
            string root = Path.Combine(s.Root, "Future");
            Directory.CreateDirectory(root);
            File.WriteAllText(Path.Combine(root, EngineDescriptor.FileName), "{ \"fileVersion\": 2, \"name\": \"zen\", \"version\": \"9.0.0\" }");
            var ex = Assert.Throws<EngineSelectionException>(() => EngineDescriptor.Load(root));
            Assert.Contains("新しい形式", ex.Message);
        }
    }

    /// <summary>関連付けの往復(一時キーを Classes の代わりに使う。本物の HKCU\Software\Classes には触らない)。</summary>
    [System.Runtime.Versioning.SupportedOSPlatform("windows")]
    public sealed class FileAssociationTests : IDisposable
    {
        private readonly string _keyPath = @"Software\ZenEngineSelectionTests\" + Guid.NewGuid().ToString("N");
        private readonly Microsoft.Win32.RegistryKey _classes;

        public FileAssociationTests()
        {
            _classes = Microsoft.Win32.Registry.CurrentUser.CreateSubKey(_keyPath);
        }

        public void Dispose()
        {
            _classes.Dispose();
            Microsoft.Win32.Registry.CurrentUser.DeleteSubKeyTree(_keyPath, throwOnMissingSubKey: false);
        }

        private string? ExtDefault()
        {
            using Microsoft.Win32.RegistryKey? ext = _classes.OpenSubKey(ProjectFile.Extension);
            return ext?.GetValue(string.Empty) as string;
        }

        [Fact]
        public void UninstallRestoresThePreviousAssociationEvenAfterReinstall()
        {
            using (Microsoft.Win32.RegistryKey ext = _classes.CreateSubKey(ProjectFile.Extension))
            {
                ext.SetValue(string.Empty, "Other.Tool");
            }
            FileAssociation.Associate(_classes, @"X:\Zen\ZenVersionSelector.exe");
            Assert.Equal(FileAssociation.ProgId, ExtDefault());
            FileAssociation.Associate(_classes, @"X:\Zen\ZenVersionSelector.exe"); // 再 install で元の値を自分で上書きしない
            using (Microsoft.Win32.RegistryKey? cmd = _classes.OpenSubKey(FileAssociation.ProgId + @"\shell\open\command"))
            {
                Assert.Equal("\"X:\\Zen\\ZenVersionSelector.exe\" open \"%1\"", cmd!.GetValue(string.Empty));
            }

            FileAssociation.Unassociate(_classes);

            Assert.Equal("Other.Tool", ExtDefault());
            Assert.Null(_classes.OpenSubKey(FileAssociation.ProgId));
        }

        [Fact]
        public void UninstallRemovesTheDefaultWhenThereWasNoneBefore()
        {
            FileAssociation.Associate(_classes, @"X:\ZenVersionSelector.exe");
            FileAssociation.Unassociate(_classes);
            Assert.Null(ExtDefault());
        }

        [Fact]
        public void UninstallLeavesAnotherToolThatTookOverAlone()
        {
            FileAssociation.Associate(_classes, @"X:\ZenVersionSelector.exe");
            using (Microsoft.Win32.RegistryKey ext = _classes.CreateSubKey(ProjectFile.Extension))
            {
                ext.SetValue(string.Empty, "Later.Tool");
            }
            FileAssociation.Unassociate(_classes);
            Assert.Equal("Later.Tool", ExtDefault());
        }
    }

    /// <summary>リポジトリの Engine.json(エディタの版の真実でもある)と同梱プロジェクトの整合。</summary>
    public sealed class RepositoryEngineJsonTests
    {
        private static string RepoRoot()
        {
            for (DirectoryInfo? dir = new DirectoryInfo(AppContext.BaseDirectory); dir is not null; dir = dir.Parent)
            {
                if (EngineDescriptor.Exists(dir.FullName) && Directory.Exists(Path.Combine(dir.FullName, "Engine")))
                {
                    return dir.FullName;
                }
            }
            throw new InvalidOperationException($"{AppContext.BaseDirectory} から上に Engine.json が見つかりません。");
        }

        [Fact]
        public void ListedProjectsExistAndTargetThisEngineVersion()
        {
            EngineDescriptor engine = EngineDescriptor.Load(RepoRoot());
            Assert.NotEmpty(engine.Projects);
            foreach (string relative in engine.Projects)
            {
                ProjectFile project = ProjectFile.Load(Path.Combine(engine.Root, relative));
                Assert.Equal(engine.Version, project.EngineVersion);
                Assert.True(engine.ListsProject(project.Path));
            }
            Assert.True(File.Exists(Path.Combine(engine.Root, engine.GenerateProjectFiles)), engine.GenerateProjectFiles);
            Assert.NotEmpty(engine.Editor);
        }
    }
}
