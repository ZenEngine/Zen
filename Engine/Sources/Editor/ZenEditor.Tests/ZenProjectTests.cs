using System;
using System.IO;
using Xunit;
using ZenEditor.Core;

namespace ZenEditor.Tests
{
    public class ZenProjectTests
    {
        private static string WriteTemp(string fileName, string toml)
        {
            string dir = Path.Combine(Path.GetTempPath(), "ZenProj_" + Guid.NewGuid().ToString("N"));
            Directory.CreateDirectory(dir);
            string file = Path.Combine(dir, fileName);
            File.WriteAllText(file, toml);
            return file;
        }

        [Fact]
        public void TryLoad_ParsesVersions()
        {
            string file = WriteTemp("Sandbox.znproj", "FileVersion = 1\nEngineVersion = \"0.1.0\"\n");

            Assert.True(ZenProject.TryLoad(file, out ZenProject p));
            Assert.Equal(1, p.FileVersion);
            Assert.Equal("0.1.0", p.EngineVersion);

            Directory.Delete(Path.GetDirectoryName(file)!, recursive: true);
        }

        [Fact]
        public void TryLoad_MissingFile_ReturnsFalse()
        {
            Assert.False(ZenProject.TryLoad("/no/such/file.znproj", out _));
        }

        [Fact]
        public void TryLoad_Defaults_WhenKeysMissing()
        {
            string file = WriteTemp("Empty.znproj", "# no keys\n");

            Assert.True(ZenProject.TryLoad(file, out ZenProject p));
            Assert.Equal(0, p.FileVersion);            // 既定
            Assert.Equal(string.Empty, p.EngineVersion); // 既定

            Directory.Delete(Path.GetDirectoryName(file)!, recursive: true);
        }
    }
}
