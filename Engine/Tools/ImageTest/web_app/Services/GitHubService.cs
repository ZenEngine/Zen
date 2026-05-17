namespace ImageTest.WebApp.Services;

/// <summary>GitHub REST API との通信を担うサービス。</summary>
public sealed class GitHubService(IHttpClientFactory httpClientFactory, ILogger<GitHubService> logger)
{
    private const string ApiBase = "https://api.github.com";

    private HttpClient CreateClient()
    {
        var client = httpClientFactory.CreateClient("GitHub");
        var token = Environment.GetEnvironmentVariable("GITHUB_TOKEN") ?? string.Empty;
        if (!string.IsNullOrEmpty(token))
        {
            client.DefaultRequestHeaders.Authorization =
                new System.Net.Http.Headers.AuthenticationHeaderValue("token", token);
        }
        client.DefaultRequestHeaders.UserAgent.TryParseAdd("ZenEngine-ImageTest/1.0");
        client.DefaultRequestHeaders.Accept.TryParseAdd("application/vnd.github+json");
        return client;
    }

    /// <summary>Deployment のステータスを更新する。</summary>
    public async Task UpdateDeploymentStatusAsync(
        string repo, string runId, string state, string description, string? environmentUrl = null)
    {
        try
        {
            using var client = CreateClient();
            // まず deployment_id を取得する
            var deploymentsUrl = $"{ApiBase}/repos/{repo}/deployments?ref={Uri.EscapeDataString(runId)}&environment=image-review";
            var deploymentsResp = await client.GetAsync(deploymentsUrl);
            if (!deploymentsResp.IsSuccessStatusCode)
            {
                logger.LogWarning("Deployment 一覧の取得に失敗しました: {Status}", deploymentsResp.StatusCode);
                return;
            }

            var deployments = await deploymentsResp.Content.ReadFromJsonAsync<List<GitHubDeployment>>();
            if (deployments == null || deployments.Count == 0)
            {
                logger.LogWarning("Deployment が見つかりませんでした (ref={RunId})", runId);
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

            var postUrl = $"{ApiBase}/repos/{repo}/deployments/{deploymentId}/statuses";
            var resp = await client.PostAsJsonAsync(postUrl, body);
            if (!resp.IsSuccessStatusCode)
            {
                logger.LogWarning("Deployment ステータス更新に失敗しました: {Status}", resp.StatusCode);
            }
        }
        catch (Exception ex)
        {
            logger.LogWarning(ex, "GitHub Deployment ステータス更新をスキップしました");
        }
    }

    /// <summary>PR にコメントを投稿する。</summary>
    public async Task PostPrCommentAsync(string repo, string prNumber, string body)
    {
        try
        {
            using var client = CreateClient();
            var url = $"{ApiBase}/repos/{repo}/issues/{prNumber}/comments";
            var resp = await client.PostAsJsonAsync(url, new { body });
            if (!resp.IsSuccessStatusCode)
            {
                logger.LogWarning("PR コメント投稿に失敗しました: {Status}", resp.StatusCode);
            }
        }
        catch (Exception ex)
        {
            logger.LogWarning(ex, "PR コメント投稿をスキップしました");
        }
    }

    private sealed class GitHubDeployment
    {
        public long Id { get; set; }
    }
}
