
using ZenEditor.Platform.Windows;

namespace ZenEditor.Core.Assets
{
    /// <summary>
    /// 特定のディレクトリ以下のデータをバックグランドスレッドでスキャンします。
    /// </summary>
    internal sealed class AssetDataDiscovery
    {
        private const int ThreadStatus_Stopped = 0;
        private const int ThreadStatus_Running = 1;
        
        private const int MaxFilesToDiscoverBeforeFlush = 2500;

        private readonly List<string> _directoriesToSearch;
        private readonly List<string> _discoveredPaths = new ();
        private readonly List<string> _priorityDiscoveredFiles = new();
        private bool _isDiscoveringFiles = true;
        private Thread _thread;
        private int _stopTaskCounter = ThreadStatus_Running;
        private object _workerThreadCriticalSection = new object();

        public AssetDataDiscovery(string[] paths)
        {
            _directoriesToSearch = new(paths);
            _thread = new Thread(Run)
            {
                Name = nameof(AssetDataDiscovery),
                IsBackground = true,
                Priority = ThreadPriority.BelowNormal
            };
            _thread.Start();
        }

        public void Run()
        {
            HashSet<string> localDiscoveredPathsSet = new();
            List<string> localDiscoveredDirectories = new();

            List<string> localPriorityFilesToSearch = new ();

            void FlushLocalResultsIfRequired()
            {
                if (localDiscoveredPathsSet.Count() > 0)
                {
                    lock (_workerThreadCriticalSection)
                    {
                        _discoveredPaths.AddRange(localDiscoveredPathsSet);
                        _priorityDiscoveredFiles.AddRange(localPriorityFilesToSearch);
                    }
                }

                localDiscoveredPathsSet.Clear();
                localPriorityFilesToSearch.Clear();
            }

            bool OnVisitDirectoryItem(string path, FileInfoSlim fileInfo)
            {
                if (Volatile.Read(ref _stopTaskCounter) != ThreadStatus_Running)
                {
                    return false;
                }

                if (fileInfo.IsDirectory)
                {
                    localDiscoveredDirectories.Add(path);
                    localDiscoveredPathsSet.Add(path);
                }
                else
                {
                    localPriorityFilesToSearch.Add(path);
                    //localDiscoveredPathsSet.Add(file.Item1);
                }

                if (localPriorityFilesToSearch.Count() >= MaxFilesToDiscoverBeforeFlush)
                {
                    FlushLocalResultsIfRequired();
                }

                return true;
            }

            bool isIdle = true;
            while (true)
            {
                if (Volatile.Read(ref _stopTaskCounter) != ThreadStatus_Running)
                {
                    break;
                }

                string localDirectoryToSearch = string.Empty;
                lock (_workerThreadCriticalSection)
                {
                    if (_directoriesToSearch.Count > 0)
                    {
                        _isDiscoveringFiles = true;
                        localDirectoryToSearch = _directoriesToSearch[0];
                        _directoriesToSearch.RemoveAt(0);
                    }
                }


                if (!string.IsNullOrEmpty(localDirectoryToSearch))
                {
                    if (isIdle)
                    {
                        isIdle = false;
                    }

                    Platform.Windows.FileSystem.VisitDirectoriesStat(localDirectoryToSearch, OnVisitDirectoryItem);

                    lock (_workerThreadCriticalSection)
                    {
                        if (localDiscoveredDirectories.Count() > 0)
                        {
                            _directoriesToSearch.InsertRange(0, localDiscoveredDirectories);
                            localDiscoveredDirectories.Clear();
                        }
                    }

                    FlushLocalResultsIfRequired();
                }
                else
                {
                    if (!isIdle)
                    {
                        isIdle = true;
                        lock (_workerThreadCriticalSection)
                        {
                            _isDiscoveringFiles = false;
                        }
                    }
                    Thread.Sleep(100);
                }
            }
        }

        public void Stop()
        {
            Interlocked.Exchange(ref _stopTaskCounter, ThreadStatus_Stopped);
            _thread.Join();
        }

        public bool GetAndTrimSearchResults(ref List<string> outDiscoveredPaths, ref List<string> outDiscoveredFiles)
        {
            lock(_workerThreadCriticalSection)
            {
                outDiscoveredPaths.AddRange(_discoveredPaths);
                _discoveredPaths.Clear();

                outDiscoveredFiles.AddRange(_priorityDiscoveredFiles);
                _priorityDiscoveredFiles.Clear();

                return _isDiscoveringFiles;
            }
        }
    }
}
