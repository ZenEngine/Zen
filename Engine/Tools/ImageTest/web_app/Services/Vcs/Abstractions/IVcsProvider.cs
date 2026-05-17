namespace ImageTest.WebApp.Services.Vcs.Abstractions;

public interface IVcsProvider
{
    string ProviderName { get; }

    Task UpdateDeploymentStatusAsync(
        VcsContext context,
        string state,
        string description,
        string? environmentUrl,
        CancellationToken cancellationToken = default);

    Task PostPullRequestCommentAsync(
        VcsContext context,
        string body,
        CancellationToken cancellationToken = default);
}
