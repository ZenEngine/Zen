namespace ImageTest.WebApp.Services.Vcs.Abstractions;

public sealed record VcsContext(
    string Provider,
    string Repository,
    string RunId,
    string PullRequestNumber,
    string EnvironmentName = "image-review");
