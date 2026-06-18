

using System.Xml.Linq;

namespace ZenEditor.Core.Assets
{
    internal class DirectoryTree
    {
        private Dictionary<string, HashSet<string>> _parentToChildren = new();
        private Dictionary<string, string> _childToParent = new();

        public bool TryCachePath(string path)
        {
            path = path.Normalize();
            if (_parentToChildren.ContainsKey(path))
            {
                return false;
            }

            if (path.Length <= 2)
            {
                throw new InvalidOperationException();
            }

            if (path[0] == '/')
            {
                throw new InvalidOperationException();
            }

            // Root
            string lastPath = string.Empty;
            {
                const string pathRoot = "/";
                if (!_parentToChildren.ContainsKey("/"))
                {
                    _parentToChildren.Add("/", new());
                    lastPath = pathRoot;
                }
            }
           

            AssetPathHelper.TryGetFilePathToAssetPath(path, out var result);

            for (int i = 1; i < result.Length; ++i)
            {
                char pathChar = result[i];
                if (pathChar == '/')
                {
                    string currentPath = result.Substring(0, i);
                    if (_parentToChildren.TryAdd(currentPath, new()))
                    {

                    }

                    if (!string.IsNullOrEmpty(lastPath))
                    {
                        _parentToChildren.TryGetValue(lastPath, out var childPaths);
                        childPaths?.Add(currentPath);
                    }

                    lastPath = currentPath;
                }
            }

            return true;
        }

        public IEnumerable<string> EnumerateSubPaths(string path, System.IO.SearchOption searchOption = SearchOption.TopDirectoryOnly)
        {
            if (!_parentToChildren.TryGetValue(path, out var children))
            {
                yield break;
            }

            foreach (string child in children)
            {
                yield return child;

                if (searchOption == SearchOption.AllDirectories)
                {
                    foreach (string sub in EnumerateSubPaths(child, SearchOption.AllDirectories))
                    {
                        yield return sub;
                    }
                }
            }
        }
    }
}
