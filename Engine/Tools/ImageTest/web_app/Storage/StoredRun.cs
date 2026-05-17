namespace ImageTest.WebApp.Storage;

public sealed class StoredRun
{
    public string RunId { get; set; } = string.Empty;
    public string PrNumber { get; set; } = string.Empty;
    public string CommitSha { get; set; } = string.Empty;
    public string Branch { get; set; } = string.Empty;
    public string Repo { get; set; } = string.Empty;
    public string VcsProvider { get; set; } = "github";
    public int Total { get; set; }
    public int Passed { get; set; }
    public int Failed { get; set; }
    public bool AllPassed { get; set; }
    public string Status { get; set; } = "pending";
    public DateTime CreatedAt { get; set; } = DateTime.UtcNow;
    public List<StoredTestResult> Results { get; set; } = [];
}

public sealed class StoredTestResult
{
    public string TestName { get; set; } = string.Empty;
    public float MeanError { get; set; }
    public float MaxError { get; set; }
    public float PercentileP95 { get; set; }
    public float Threshold { get; set; }
    public bool Passed { get; set; }
    public int Width { get; set; }
    public int Height { get; set; }
}
