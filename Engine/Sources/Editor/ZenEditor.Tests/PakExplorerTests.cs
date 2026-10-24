using System;
using System.Collections.Generic;
using System.IO;
using System.Linq;
using System.Text;
using System.Threading.Tasks;
using Xunit;
using ZenEditor.Mvvm;
using ZenEditor.PakExplorer.Archive;
using ZenEditor.PakExplorer.UnrealPak;
using ZenEditor.PakExplorer.ViewModels;

namespace ZenEditor.Tests
{
    /// <summary>
    /// PakExplorer: UE .pak リーダ/ライタの round-trip(v8 旧 index / v11 ビット詰め+完全形 / Zlib 分割ブロック)、
    /// 形式判定(registry)、フォルダツリー構築、VM のナビゲーション/検索。UnrealPak は無いので
    /// 書き手は自前(PakWriter)。実機 pak の互換は別途目視。
    /// </summary>
    [Collection("AvaloniaStatics")] // TreeDataGrid の source = Avalonia の静的な弱イベント表を触る
    public class PakExplorerTests : IDisposable
    {
        private readonly string _dir;

        public PakExplorerTests()
        {
            _dir = Path.Combine(Path.GetTempPath(), "ZenPakExplorer_" + Guid.NewGuid().ToString("N"));
            Directory.CreateDirectory(_dir);
        }

        public void Dispose()
        {
            try { Directory.Delete(_dir, recursive: true); } catch { }
        }

        private static List<(string, byte[])> SampleFiles()
        {
            var random = new Random(1234);
            byte[] big = new byte[200_000];
            // 圧縮が効くよう周期パターン + 少しノイズ。
            for (int i = 0; i < big.Length; ++i)
            {
                big[i] = (byte)((i % 251) ^ (random.Next(8) == 0 ? 1 : 0));
            }
            return
            [
                ("Engine/Config/Base.ini", Encoding.ASCII.GetBytes("[Core]\nA=1\n")),
                ("Engine/Content/Foo.uasset", big),
                ("Game/Content/Maps/Level.umap", Encoding.ASCII.GetBytes("umap")),
                ("Game/Content/Maps/Sub/Deep.uexp", new byte[0]),
                ("Root.txt", Encoding.UTF8.GetBytes("日本語 root")),
            ];
        }

        private string WritePak(string name, PakWriterOptions options)
        {
            string path = Path.Combine(_dir, name);
            PakWriter.Write(path, SampleFiles(), options);
            return path;
        }

        [Theory]
        [InlineData(PakVersion.FNameBasedCompressionMethod, "None", true)]
        [InlineData(PakVersion.FNameBasedCompressionMethod, "Zlib", true)]
        [InlineData(PakVersion.Fnv64BugFix, "None", true)]
        [InlineData(PakVersion.Fnv64BugFix, "Zlib", true)]
        [InlineData(PakVersion.Fnv64BugFix, "Zlib", false)]
        [InlineData(PakVersion.PathHashIndex, "None", true)]
        public void Reader_RoundTripsWriterOutput(PakVersion version, string compression, bool encode)
        {
            string path = WritePak($"rt_{(int)version}_{compression}_{encode}.pak", new PakWriterOptions
            {
                Version = version,
                Compression = compression,
                EncodeEntries = encode,
                CompressionBlockSize = 64 * 1024,
                MountPoint = "../../../",
            });

            using PakReader reader = PakReader.Open(path);
            Assert.Equal(version, reader.Info.Version);
            Assert.Equal("../../../", reader.Index.MountPoint);
            Assert.True(reader.Index.IndexHashMatches);
            Assert.Equal(PakFormat.MaxCompressionMethods, reader.Info.CompressionMethodSlots);

            List<(string, byte[])> expected = SampleFiles();
            Assert.Equal(expected.Count, reader.Index.Entries.Count);
            foreach ((string relative, byte[] data) in expected)
            {
                PakEntry entry = Assert.Single(reader.Index.Entries, e => e.RelativePath == relative);
                Assert.Equal(data.Length, entry.UncompressedSize);
                Assert.Equal(compression != "None" && data.Length > 0, entry.IsCompressed);
                if (version >= PakVersion.PathHashIndex)
                {
                    Assert.Equal(encode, entry.IsEncoded);
                }
                if (entry.IsCompressed)
                {
                    // 64KiB ブロック分割: 200000 バイト → 4 ブロック。
                    Assert.Equal((data.Length + 65535) / 65536, entry.Blocks.Count);
                    Assert.Equal("Zlib", reader.Info.GetCompressionMethodName(entry.CompressionMethodIndex));
                }
                Assert.Equal(data, reader.ReadEntryData(entry));
            }
        }

        [Fact]
        public void Footer_DetectsLegacyFourSlotVersion8()
        {
            // v8 初期形(圧縮メソッド 4 スロット)は footer が 32 バイト短い。手で作って判定を確認。
            string path = WritePak("v8.pak", new PakWriterOptions { Version = PakVersion.FNameBasedCompressionMethod });
            byte[] bytes = File.ReadAllBytes(path);
            byte[] trimmed = bytes[..^PakFormat.CompressionMethodNameLength];
            string legacy = Path.Combine(_dir, "v8a.pak");
            File.WriteAllBytes(legacy, trimmed);

            using PakReader reader = PakReader.Open(legacy);
            Assert.Equal(PakVersion.FNameBasedCompressionMethod, reader.Info.Version);
            Assert.Equal(PakFormat.LegacyMaxCompressionMethods, reader.Info.CompressionMethodSlots);
            Assert.Equal(SampleFiles().Count, reader.Index.Entries.Count);
        }

        [Fact]
        public void EncryptedIndex_IsReportedNotCrashed()
        {
            string path = WritePak("enc.pak", new PakWriterOptions());
            byte[] bytes = File.ReadAllBytes(path);
            // footer: [guid16][bEncryptedIndex][magic]... → bEncryptedIndex を立てる。
            int footer = PakFormat.GetFooterSize(PakVersion.Latest, PakFormat.MaxCompressionMethods);
            bytes[bytes.Length - footer + 16] = 1;
            File.WriteAllBytes(path, bytes);

            var ex = Assert.Throws<ArchiveReadException>(() => PakReader.Open(path));
            Assert.Contains("encrypted", ex.Message, StringComparison.OrdinalIgnoreCase);
        }

        [Fact]
        public void Registry_DetectsPakByMagic_AndRejectsOthers()
        {
            var registry = new ArchiveFormatRegistry().Register(new UePakFormat());
            string pak = WritePak("detect.pak", new PakWriterOptions());
            // 拡張子が違っても中身で判定する。
            string renamed = Path.Combine(_dir, "detect.bin");
            File.Copy(pak, renamed);
            Assert.IsType<UePakFormat>(registry.Detect(renamed));

            string junk = Path.Combine(_dir, "junk.pak");
            File.WriteAllBytes(junk, Encoding.ASCII.GetBytes("this is not a pak file at all, just some bytes......................."));
            Assert.Null(registry.Detect(junk));
            Assert.Throws<ArchiveFormatException>(() => registry.Open(junk));

            using IArchiveDocument doc = registry.Open(pak);
            Assert.Equal("UE Pak v11", doc.FormatLabel);
            Assert.Equal("../../../Root.txt", Assert.Single(doc.Entries, e => e.Name == "Root.txt").Path);
        }

        [Fact]
        public void ArchiveTree_BuildsFoldersAndAggregates()
        {
            ArchiveEntry Make(string path, long size) => new()
            {
                Path = path, Size = size, StoredSize = size / 2, Offset = 0, CompressionMethod = "None",
            };
            ArchiveFolder root = ArchiveTree.Build(
            [
                Make("../../../Game/Content/b.uasset", 10),
                Make("../../../Game/Content/A.uasset", 20),
                Make("../../../Engine/x.ini", 5),
                Make("top.txt", 1),
            ]);

            Assert.Equal(4, root.TotalFileCount);
            Assert.Equal(36, root.TotalSize);
            Assert.Single(root.Files);
            ArchiveFolder dots = Assert.Single(root.Folders);
            Assert.Equal("..", dots.Name);
            ArchiveFolder game = dots.Folders[0].Folders[0].Folders.Single(f => f.Name == "Game");
            ArchiveFolder content = Assert.Single(game.Folders);
            Assert.Equal("../../../Game/Content", content.Path);
            Assert.Equal(new[] { "A.uasset", "b.uasset" }, content.Files.Select(f => f.Name));
            Assert.Equal(30, content.TotalSize);
            Assert.Equal(15, content.TotalStoredSize);
        }

        [Fact]
        public async Task ViewModel_OpensNavigatesAndSearches()
        {
            string path = WritePak("vm.pak", new PakWriterOptions { Compression = "Zlib" });
            var registry = new ArchiveFormatRegistry().Register(new UePakFormat());
            var vm = new MainViewModel(registry, new NoDialogs());

            await vm.OpenPathAsync(path);
            Assert.Null(vm.ErrorText);
            Assert.True(vm.HasDocument);
            // "../../../" だけの 1 本道は自動で降りる: 最初の選択は Engine/Game/Root.txt を含む階層。
            Assert.NotNull(vm.SelectedFolder);
            Assert.Equal("../../..", vm.SelectedFolder!.Path);
            Assert.Equal(new[] { "Engine", "Game", "Root.txt" }, vm.Rows.Select(r => r.Name));
            Assert.Equal(4, vm.Breadcrumbs.Count);

            // フォルダ行のダブルクリック相当。
            vm.ActivateRowCommand.Execute(vm.Rows.First(r => r.Name == "Game"));
            Assert.Equal("../../../Game", vm.SelectedFolder.Path);
            Assert.Equal(new[] { "Content" }, vm.Rows.Select(r => r.Name));

            // 検索は配下を再帰し相対パスで見せる。
            vm.SearchText = "maps/";
            Assert.Equal(new[] { "Content/Maps/Level.umap", "Content/Maps/Sub/Deep.uexp" }, vm.Rows.Select(r => r.RelativePath));
            vm.SearchText = "umap";
            Assert.Equal(new[] { "Content/Maps/Level.umap" }, vm.Rows.Select(r => r.RelativePath));
            vm.SearchText = string.Empty;

            vm.NavigateUpCommand.Execute(null);
            Assert.Equal("../../..", vm.SelectedFolder.Path);

            // 行選択 → 詳細 + hex プレビュー(Zlib 展開経由)。プレビューは非同期なので少し待つ。
            int rootTxt = vm.Rows.ToList().FindIndex(r => r.Name == "Root.txt");
            vm.RowsSource.RowSelection!.Select(rootTxt);
            Assert.True(vm.HasSelectedEntry);
            Assert.Contains(vm.EntryDetails, d => d.Key == "Compression" && d.Value == "Zlib");
            for (int i = 0; i < 100 && vm.PreviewText.Length == 0; ++i)
            {
                await Task.Delay(20);
            }
            Assert.StartsWith("00000000  E6 97 A5", vm.PreviewText); // "日" の UTF-8 先頭

            vm.CloseArchiveCommand.Execute(null);
            Assert.False(vm.HasDocument);
            Assert.Empty(vm.Rows);
        }

        [Fact]
        public async Task ViewModel_UnpacksSelectionAndFolderKeepingRelativePaths()
        {
            string path = WritePak("unpack.pak", new PakWriterOptions { Compression = "Zlib" });
            string outDir = Path.Combine(_dir, "out");
            var dialogs = new FolderDialogs(outDir);
            var vm = new MainViewModel(new ArchiveFormatRegistry().Register(new UePakFormat()), dialogs);
            await vm.OpenPathAsync(path);

            // 現在フォルダ "../../.." で Game(フォルダ) と Root.txt(ファイル) を複数選択 → unpack。
            var rows = vm.Rows.ToList();
            vm.RowsSource.RowSelection!.Select(rows.FindIndex(r => r.Name == "Game"));
            vm.RowsSource.RowSelection.Select(rows.FindIndex(r => r.Name == "Root.txt"));
            Assert.Equal(2, vm.SelectedRows.Count);
            await vm.ExtractToFolderCommand.ExecuteAsync(null);
            Assert.Equal(3, vm.LastExtractCount);
            Assert.Equal("日本語 root", File.ReadAllText(Path.Combine(outDir, "Root.txt")));
            Assert.True(File.Exists(Path.Combine(outDir, "Game", "Content", "Maps", "Level.umap")));
            Assert.True(File.Exists(Path.Combine(outDir, "Game", "Content", "Maps", "Sub", "Deep.uexp")));
            Assert.False(File.Exists(Path.Combine(outDir, "Engine", "Config", "Base.ini")));

            // ツリーの右クリック相当: Engine ノードを丸ごと。
            string outDir2 = Path.Combine(_dir, "out2");
            dialogs.Folder = outDir2;
            FolderNodeViewModel engine = vm.SelectedFolder!.Children.Single(c => c.Name == "Engine");
            await vm.ExtractFolderCommand.ExecuteAsync(engine);
            Assert.Equal(2, vm.LastExtractCount);
            Assert.Equal("[Core]" + (char)10 + "A=1" + (char)10, File.ReadAllText(Path.Combine(outDir2, "Config", "Base.ini")));
            Assert.Equal(200_000, new FileInfo(Path.Combine(outDir2, "Content", "Foo.uasset")).Length);

            // ".." は出力先脱出になるので "__" へ。
            Assert.Equal(Path.Combine("x", "__", "a.txt"), MainViewModel.TargetPath("x", "../a.txt"));
        }

        [Fact]
        public async Task ViewModel_ReportsUnreadableFile()
        {
            string junk = Path.Combine(_dir, "junk.pak");
            File.WriteAllBytes(junk, new byte[300]);
            var vm = new MainViewModel(new ArchiveFormatRegistry().Register(new UePakFormat()), new NoDialogs());
            await vm.OpenPathAsync(junk);
            Assert.False(vm.HasDocument);
            Assert.NotNull(vm.ErrorText);
        }

        [Fact]
        public void HexDump_FormatsRows()
        {
            string dump = MainViewModel.HexDump(Encoding.ASCII.GetBytes("0123456789ABCDEFxyz"), 512);
            string[] lines = dump.TrimEnd('\n').Split('\n');
            Assert.Equal(2, lines.Length);
            Assert.StartsWith("00000000  30 31 32 33 34 35 36 37  38 39 41 42 43 44 45 46  |0123456789ABCDEF|", lines[0]);
            Assert.Contains("|xyz|", lines[1]);
        }

        [Fact]
        public void FileDialogFilter_BuildsPatterns()
        {
            Assert.Equal(new[] { "*.pak", "*.pac", "*" }, new FileTypeFilter("x", ".pak", "pac", "*").Patterns);
        }

        private sealed class FolderDialogs(string folder) : IFileDialogService
        {
            public string Folder { get; set; } = folder;
            public Task<IReadOnlyList<string>> PickOpenFilesAsync(FileDialogOptions options) => Task.FromResult<IReadOnlyList<string>>([]);
            public Task<string?> PickSaveFileAsync(FileDialogOptions options) => Task.FromResult<string?>(null);
            public Task<string?> PickFolderAsync(FileDialogOptions options) => Task.FromResult<string?>(Folder);
        }

        private sealed class NoDialogs : IFileDialogService
        {
            public Task<IReadOnlyList<string>> PickOpenFilesAsync(FileDialogOptions options) => Task.FromResult<IReadOnlyList<string>>([]);
            public Task<string?> PickSaveFileAsync(FileDialogOptions options) => Task.FromResult<string?>(null);
            public Task<string?> PickFolderAsync(FileDialogOptions options) => Task.FromResult<string?>(null);
        }
    }
}
