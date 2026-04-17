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
