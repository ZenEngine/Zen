using System;
using System.Collections.Generic;
using System.Linq;
using System.Security.Cryptography;
using System.Text;
using System.Threading.Tasks;

namespace ZenDependencies
{
    internal class PackageEntry
    {
        public string Url { get; set; } = string.Empty;

        public string SHA512 { get; set; } = string.Empty;

        public string ExtractTo { get; set; } = string.Empty;

        // 抽出するエントリのglobパターン(例: "*/bin/clang-tidy.exe")。未指定なら全て抽出する。
        // 巨大な書庫(LLVM等)から必要なファイルだけ取り出すために使う。* は '/' を跨がない、** は跨ぐ。
        public string[]? Filter { get; set; }

        // 抽出時に先頭から取り除くパスセグメント数(tar の --strip-components 相当)。
        // 例: "clang+llvm-20/bin/clang-tidy.exe" を StripComponents=1 で "bin/clang-tidy.exe" にする。
        public int StripComponents { get; set; } = 0;
    }

    internal class Package
    {
        public string Name { get; set; } = string.Empty;

        public Dictionary<string, PackageEntry> Entries { get; set; } = new ();   

        public bool IsValid()
        {
            return true;
        }
    }

    internal class PackageManifest
    {
        public int FileVersion { get; set; } = 0;
        public List<Package> Packages { get; set; } = new ();
    }
}
