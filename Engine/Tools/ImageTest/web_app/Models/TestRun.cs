using System.ComponentModel.DataAnnotations;
using ImageTest.WebApp.Services.Vcs.Abstractions;

namespace ImageTest.WebApp.Models;

/// <summary>CIランの結果を管理するエンティティ。</summary>
public sealed class TestRun
{
    [Key]
    public string RunId { get; set; } = string.Empty;
    public string PrNumber { get; set; } = string.Empty;
    public string CommitSha { get; set; } = string.Empty;
    public string Branch { get; set; } = string.Empty;
    public string Repo { get; set; } = string.Empty;
    public string VcsProvider { get; set; } = VcsProviderType.GitHub;
    public int Total { get; set; }
    public int Passed { get; set; }
    public int Failed { get; set; }
    public bool AllPassed { get; set; }
    public RunStatus Status { get; set; } = RunStatus.Pending;
    public DateTime CreatedAt { get; set; } = DateTime.UtcNow;

    public ICollection<TestResult> Results { get; set; } = [];
}

public enum RunStatus
{
    Pending,
    Approved,
    Rejected,
}
