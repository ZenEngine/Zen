using System;
using System.IO;
using System.Linq;
using Xunit;
using ZenEditor.Core;

namespace ZenEditor.Tests
{
    // EditorPaths は static(UE FPaths 相当)。クラス内テストは逐次実行なので Configure の上書きは安全。
    [Collection("EditorPaths")]
    public class EditorPathsTests
    {
        [Fact]
        public void ConfigureForProject_DerivesProjectRelativeLayout()
        {
            string dir = Path.Combine(Path.GetTempPath(), "ZenEP_" + Guid.NewGuid().ToString("N"));
            Directory.CreateDirectory(dir);
            string file = Path.Combine(dir, "Sandbox.znproj");
            File.WriteAllText(file, "FileVersion = 1\n");

            EditorPaths.ConfigureForProject("C:/Engine/Bin", file);
            string ndir = PathHelper.Normalize(dir);

            Assert.True(EditorPaths.HasProject);
            Assert.Equal(ndir, EditorPaths.ProjectDir);
            Assert.Equal(PathHelper.Combine(ndir, "Assets"), EditorPaths.ProjectContentDir);
            Assert.Equal(PathHelper.Combine(ndir, "Plugins"), EditorPaths.ProjectPluginsDir);
            Assert.Equal(PathHelper.Combine(ndir, "Saved"), EditorPaths.SavedDir);
            Assert.Equal(PathHelper.Combine(ndir, "Config"), EditorPaths.ConfigDir);

            // コンテンツマウント根は /Game → Project/Assets と /Scripts → Project/Scripts の 2 本
            // (/Scripts は C# スクリプトの生 .cs=非 znasset。2026-07 追加)。
            Assert.Equal(2, EditorPaths.ContentRoots.Count);
            Assert.Equal("/Game", EditorPaths.ContentRoots[0].RootPath);
            Assert.Equal(EditorPaths.ProjectContentDir, EditorPaths.ContentRoots[0].ContentPath);
            Assert.Equal("/Scripts", EditorPaths.ContentRoots[1].RootPath);
            Assert.Equal(EditorPaths.ProjectScriptsDir, EditorPaths.ContentRoots[1].ContentPath);

            Directory.Delete(dir, recursive: true);
        }

        [Fact]
        public void PluginSearchDirs_AreEngineThenProject()
        {
            string dir = Path.Combine(Path.GetTempPath(), "ZenEP_" + Guid.NewGuid().ToString("N"));
            Directory.CreateDirectory(dir);
            string file = Path.Combine(dir, "P.znproj");
            File.WriteAllText(file, "FileVersion = 1\n");

            EditorPaths.ConfigureForProject("C:/Engine/Bin", file);
            string[] search = EditorPaths.PluginSearchDirs.ToArray();

            Assert.Equal(2, search.Length);
            Assert.Equal(EditorPaths.EnginePluginsDir, search[0]);  // エンジン同梱が先
            Assert.Equal(EditorPaths.ProjectPluginsDir, search[1]); // プロジェクト固有が後

            Directory.Delete(dir, recursive: true);
        }

        [Fact]
        public void NoProject_FallsBackToEngine_ForWritablesAndNoContentRoots()
        {
            EditorPaths.Configure("C:/Engine/Bin", string.Empty);

            Assert.False(EditorPaths.HasProject);
            Assert.Empty(EditorPaths.ContentRoots);                          // マウント無し
            Assert.Single(EditorPaths.PluginSearchDirs);                     // エンジンのみ
            Assert.Equal(PathHelper.Combine("C:/Engine/Bin", "Saved"), EditorPaths.SavedDir); // 書込みはエンジン直下へ
        }
    }
}
