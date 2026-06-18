
namespace ZenEditor.Core.Assets
{
    /// <summary>
    /// 非同期でAssetのメタデータを収集するためのクラス。
    /// </summary>
    public sealed class AssetMetadataScanner
    {
        private const int MaxFilesToGatherBeforeFlush = 250;
        private readonly Thread _thread;
        private List<string> _filesToSearch = new();
        private List<string> _discoveredPaths = new();
        private bool _isDiscoveringFiles = false;
        private AssetDataDiscovery _backgroundPackageFileDiscovery;
        private object _workerThreadCriticalSection = new object();

        private struct ReadContext
        {
            public string Path { get; }
            public ReadContext(string path)
            {
                Path = path;
            }
        };

        public AssetMetadataScanner(string[] pathsToScan)
        {
            _thread = new Thread(Run)
            {
                Name = nameof(AssetMetadataScanner),
                IsBackground = true,
            };
            _backgroundPackageFileDiscovery = new (pathsToScan);
            _thread.Start();
        }

        public void Run()
        {
            List<string> localFilesToSearch = new List<string>();

            // Discoverの途中経過を横取りする。
            while (true)
            {
                lock(_workerThreadCriticalSection)
                {
                    _isDiscoveringFiles = _backgroundPackageFileDiscovery.GetAndTrimSearchResults(ref _discoveredPaths, ref _filesToSearch);

                    if (_filesToSearch.Count > 0)
                    {
                        int numFilesToProcess = Math.Min(MaxFilesToGatherBeforeFlush, _filesToSearch.Count);

                        for (int i = 0; i < numFilesToProcess; ++i)
                        {
                            localFilesToSearch.Add(_filesToSearch[i]);
                        }
                        _filesToSearch.RemoveRange(0, numFilesToProcess);
                    }
                }


                if (localFilesToSearch.Count > 0)
                {
                    List<ReadContext> readContexts = new List<ReadContext>();

                    foreach (var assetFileData in localFilesToSearch)
                    {
                        readContexts.Add(new ReadContext(assetFileData));
                    }

                    // Assetの依存関係をロードします。
                    Parallel.ForEach(readContexts, new ParallelOptions { MaxDegreeOfParallelism = 25 }, readContext =>
                    {
                        using var stream = new FileStream(readContext.Path, FileMode.Open, FileAccess.Read, FileShare.Read);
                        using var reader = new BinaryReader(stream);
                        int tag = reader.ReadInt32();
                        int legacyFileVersion = reader.ReadInt32();
                    });

                    localFilesToSearch.Clear();
                }
                else
                {
                    Thread.Sleep(100);
                }
            }
        }

        /// <summary>
        /// 収集が完了したアセットメタデータを取得する。
        /// </summary>
        public bool GetAndTrimSearchResults(ref List<string> outDiscoveredPaths, ref List<string> outDiscoveredFiles)
        {
            lock (_workerThreadCriticalSection)
            {
                outDiscoveredPaths.AddRange(_discoveredPaths);
                _discoveredPaths.Clear();

                return _isDiscoveringFiles;
            }
        }
    }
}
