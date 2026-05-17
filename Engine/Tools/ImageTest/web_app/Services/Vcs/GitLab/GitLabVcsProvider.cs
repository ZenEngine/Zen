using System.Net.Http.Headers;
using System.Net.Http.Json;
using ImageTest.WebApp.Services.Vcs.Abstractions;

namespace ImageTest.WebApp.Services.Vcs.GitLab;

/// <summary>
/// GitLab 連携プロバイダ。
/// 現在は Merge Request コメント投稿を実装し、Deployment Status は将来拡張ポイントとして保持する。
/// </summary>
public sealed class GitLabVcsProvider(
    IHttpClientFactory httpClientFactory,
    ILogger<GitLabVcsProvider> logger) : IVcsProvider
{
    private const string ApiBase = "https://gitlab.com/api/v4";

    public string ProviderName => VcsProviderType.GitLab;

    public Task UpdateDeploymentStatusAsync(
        VcsContext context,
        string state,
        string description,
        string? environmentUrl,
        CancellationToken cancellationToken = default)
    {
        logger.LogInformation("[GitLab] Deployment ステータス更新は未実装です。state={State}, runId={RunId}", state, context.RunId);
        return Task.CompletedTask;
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
            var encodedProject = Uri.EscapeDataString(context.Repository);
            var noteUrl = $"{ApiBase}/projects/{encodedProject}/merge_requests/{context.PullRequestNumber}/notes";
            var response = await client.PostAsJsonAsync(noteUrl, new { body }, cancellationToken);
            if (!response.IsSuccessStatusCode)
            {
                logger.LogWarning("[GitLab] MR コメント投稿に失敗しました: {Status}", response.StatusCode);
            }
        }
        catch (Exception ex)
        {
            logger.LogWarning(ex, "[GitLab] MR コメント投稿をスキップしました");
        }
    }

    private HttpClient CreateClient()
    {
        var client = httpClientFactory.CreateClient(VcsProviderType.GitLab);
        var token = Environment.GetEnvironmentVariable("GITLAB_TOKEN") ?? string.Empty;
        if (!string.IsNullOrEmpty(token))
        {
            client.DefaultRequestHeaders.Authorization = new AuthenticationHeaderValue("Bearer", token);
        }

        client.DefaultRequestHeaders.UserAgent.TryParseAdd("ZenEngine-ImageTest/1.0");
        client.DefaultRequestHeaders.Accept.TryParseAdd("application/json");
        return client;
    }
}
