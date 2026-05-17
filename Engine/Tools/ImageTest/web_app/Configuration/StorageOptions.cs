namespace ImageTest.WebApp.Configuration;

public sealed class StorageOptions
{
    public const string SectionName = "Storage";

    public string ResultsDirectoryName { get; set; } = "results";
    public string DatabaseFileName { get; set; } = "imagetest.db";
}
