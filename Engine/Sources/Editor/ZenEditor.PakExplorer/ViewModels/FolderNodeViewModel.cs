using System.Collections.ObjectModel;
using CommunityToolkit.Mvvm.ComponentModel;
using ZenEditor.PakExplorer.Archive;

namespace ZenEditor.PakExplorer.ViewModels;

/// <summary>左ペインのフォルダツリー 1 ノード。<see cref="ArchiveFolder"/>(純モデル)を包む。</summary>
public sealed partial class FolderNodeViewModel : ObservableObject
{
    public FolderNodeViewModel(ArchiveFolder folder, FolderNodeViewModel? parent)
    {
        Folder = folder;
        Parent = parent;
        Children = new ObservableCollection<FolderNodeViewModel>(
            folder.Folders.Select(child => new FolderNodeViewModel(child, this)));
    }

    public ArchiveFolder Folder { get; }
    public FolderNodeViewModel? Parent { get; }
    public ObservableCollection<FolderNodeViewModel> Children { get; }

    public string Name => Parent is null ? "/" : Folder.Name;
    public string Path => Folder.Path;
    public int FileCount => Folder.TotalFileCount;
    public string CountText => Folder.TotalFileCount.ToString("N0");

    [ObservableProperty]
    public partial bool IsExpanded { get; set; }

    public IEnumerable<FolderNodeViewModel> AncestorsAndSelf()
    {
        var chain = new List<FolderNodeViewModel>();
        for (FolderNodeViewModel? node = this; node is not null; node = node.Parent)
        {
            chain.Add(node);
        }
        chain.Reverse();
        return chain;
    }

    public FolderNodeViewModel? FindChild(ArchiveFolder folder)
        => Children.FirstOrDefault(c => ReferenceEquals(c.Folder, folder));

    public IEnumerable<FolderNodeViewModel> Descendants()
    {
        foreach (FolderNodeViewModel child in Children)
        {
            yield return child;
            foreach (FolderNodeViewModel grand in child.Descendants())
            {
                yield return grand;
            }
        }
    }
}
