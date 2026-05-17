using System.Net.Http.Headers;
using System.Net.Http.Json;
using ImageTest.WebApp.Services.Vcs.Abstractions;

namespace ImageTest.WebApp.Services.Vcs.GitHub;

public sealed class GitHubVcsProvider(
    IHttpClientFactory httpClientFactory,
    ILogger<GitHubVcsProvider> logger) : IVcsProvider
{
    private const string ApiBase = "https://api.github.com";

    public string ProviderName => VcsProviderType.GitHub;

    public async Task UpdateDeploymentStatusAsync(
        VcsContext context,
        string state,
        string description,
        string? environmentUrl,
        CancellationToken cancellationToken = default)
    {
        try
        {
            using var client = CreateClient();
            var deploymentsUrl =
                $"{ApiBase}/repos/{context.Repository}/deployments?ref={Uri.EscapeDataString(context.RunId)}&environment={Uri.EscapeDataString(context.EnvironmentName)}";

            var deploymentsResp = await client.GetAsync(deploymentsUrl, cancellationToken);
            if (!deploymentsResp.IsSuccessStatusCode)
            {
                logger.LogWarning("[GitHub] Deployment 一覧の取得に失敗しました: {Status}", deploymentsResp.StatusCode);
                return;
            }

            var deployments = await deploymentsResp.Content.ReadFromJsonAsync<List<GitHubDeployment>>(cancellationToken: cancellationToken);
            if (deployments == null || deployments.Count == 0)
            {
                logger.LogWarning("[GitHub] Deployment が見つかりませんでした (ref={RunId})", context.RunId);
                return;
            }

            var deploymentId = deployments[0].Id;
            var body = new
            {
                state,
                description,
                auto_inactive = false,
                environment_url = environmentUrl ?? string.Empty,
            };

            var postUrl = $"{ApiBase}/repos/{context.Repository}/deployments/{deploymentId}/statuses";
            var resp = await client.PostAsJsonAsync(postUrl, body, cancellationToken);
            if (!resp.IsSuccessStatusCode)
            {
                logger.LogWarning("[GitHub] Deployment ステータス更新に失敗しました: {Status}", resp.StatusCode);
            }
        }
        catch (Exception ex)
        {
            logger.LogWarning(ex, "[GitHub] Deployment ステータス更新をスキップしました");
        }
    }

    public async Task PostPullRequestCommentAsync(
        VcsContext context,
        string body,
        CancellationToken cancellationToken = default)
    {
        if (string.IsNullOrWhiteSpace(context.PullRequestNumber))
        {
            return;
        }

        try
        {
            using var client = CreateClient();
            var url = $"{ApiBase}/repos/{context.Repository}/issues/{context.PullRequestNumber}/comments";
            var resp = await client.PostAsJsonAsync(url, new { body }, cancellationToken);
            if (!resp.IsSuccessStatusCode)
            {
                logger.LogWarning("[GitHub] PR コメント投稿に失敗しました: {Status}", resp.StatusCode);
            }
        }
        catch (Exception ex)
        {
            logger.LogWarning(ex, "[GitHub] PR コメント投稿をスキップしました");
        }
    }

    private HttpClient CreateClient()
    {
        var client = httpClientFactory.CreateClient(VcsProviderType.GitHub);
        var token = Environment.GetEnvironmentVariable("GITHUB_TOKEN") ?? string.Empty;
        if (!string.IsNullOrEmpty(token))
        {
            client.DefaultRequestHeaders.Authorization = new AuthenticationHeaderValue("token", token);
        }

        client.DefaultRequestHeaders.UserAgent.TryParseAdd("ZenEngine-ImageTest/1.0");
        client.DefaultRequestHeaders.Accept.TryParseAdd("application/vnd.github+json");
        return client;
    }

    private sealed class GitHubDeployment
    {
        public long Id { get; set; }
    }
}
