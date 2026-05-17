namespace ImageTest.WebApp.Configuration;

public sealed class StorageOptions
{
    public const string SectionName = "Storage";

    public string ResultsRootPath { get; set; } = string.Empty;
    public string ResultsDirectoryName { get; set; } = "results";
    public string RunMetadataFileName { get; set; } = "run.json";
}
