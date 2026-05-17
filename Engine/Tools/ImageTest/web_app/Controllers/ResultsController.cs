using ImageTest.WebApp.Hubs;
using ImageTest.WebApp.Services.Vcs.Abstractions;
using ImageTest.WebApp.Services.Vcs.Resolver;
using ImageTest.WebApp.Storage;
using Microsoft.AspNetCore.Mvc;
using Microsoft.AspNetCore.SignalR;

namespace ImageTest.WebApp.Controllers;

[ApiController]
[Route("api/results")]
public sealed class ResultsController(
    IRunStore runStore,
    IVcsProviderResolver vcsProviderResolver,
    IHubContext<TestRunHub> hubContext,
    ILogger<ResultsController> logger) : ControllerBase
{
    [HttpPost("upload")]
    public async Task<IActionResult> UploadResults([FromBody] UploadResultsRequest request, CancellationToken cancellationToken)
    {
        if (string.IsNullOrWhiteSpace(request.RunId))
        {
            return BadRequest(new { error = "run_id が必要です。" });
        }

        var run = new StoredRun
        {
            RunId = request.RunId,
            PrNumber = request.PrNumber ?? string.Empty,
            CommitSha = request.CommitSha ?? string.Empty,
            Branch = request.Branch ?? string.Empty,
            Repo = request.Repo ?? string.Empty,
            VcsProvider = string.IsNullOrWhiteSpace(request.VcsProvider) ? VcsProviderType.GitHub : request.VcsProvider,
            Total = request.Total,
            Passed = request.Passed,
            Failed = request.Failed,
            AllPassed = request.AllPassed,
            Status = "pending",
            Results = request.Results.Select(result => new StoredTestResult
            {
                TestName = result.TestName,
                MeanError = result.MeanError,
                MaxError = result.MaxError,
                PercentileP95 = result.PercentileP95,
                Threshold = result.Threshold,
                Passed = result.Passed,
                Width = result.Width,
                Height = result.Height,
            }).ToList(),
        };

        var savedRun = await runStore.UpsertRunAsync(run, cancellationToken);

        await hubContext.Clients
            .Group(TestRunHub.RunGroupName(request.RunId))
            .SendAsync("RunUpdated", request.RunId, cancellationToken);

        logger.LogInformation("結果をアップロードしました: RunId={RunId}, Provider={Provider}", request.RunId, savedRun.VcsProvider);
        return Ok(new { status = "ok", run_id = request.RunId });
    }

    [HttpPost("{runId}/image")]
    public async Task<IActionResult> UploadImage(string runId, [FromQuery] string testName, [FromQuery] string kind, CancellationToken cancellationToken)
    {
        if (string.IsNullOrWhiteSpace(testName) || string.IsNullOrWhiteSpace(kind))
        {
            return BadRequest(new { error = "testName と kind は必須です。" });
        }

        var fileName = kind switch
        {
            "diff" => "diff.png",
            "reference" => "reference.png",
            "test" => "test.png",
            _ => null,
        };

        if (fileName is null)
        {
            return BadRequest(new { error = "kind は diff / reference / test のいずれかである必要があります。" });
        }

        await runStore.SaveImageAsync(runId, testName, fileName, Request.Body, cancellationToken);
        return Ok(new { status = "ok" });
    }

    [HttpGet]
    public async Task<IActionResult> ListRuns(CancellationToken cancellationToken)
    {
        var runs = await runStore.ListRunsAsync(100, cancellationToken);
        return Ok(runs.Select(run => new
        {
            run_id = run.RunId,
            pr_number = run.PrNumber,
            commit_sha = run.CommitSha,
            branch = run.Branch,
            repo = run.Repo,
            vcs_provider = run.VcsProvider,
            total = run.Total,
            passed = run.Passed,
            failed = run.Failed,
            all_passed = run.AllPassed,
            status = run.Status,
            created_at = run.CreatedAt,
        }));
    }

    [HttpGet("{runId}")]
    public async Task<IActionResult> GetRun(string runId, CancellationToken cancellationToken)
    {
        var run = await runStore.GetRunAsync(runId, cancellationToken);
        if (run is null)
        {
            return NotFound(new { error = "run が見つかりません。" });
        }

        return Ok(new
        {
            run_id = run.RunId,
            pr_number = run.PrNumber,
            commit_sha = run.CommitSha,
            branch = run.Branch,
            repo = run.Repo,
            vcs_provider = run.VcsProvider,
            total = run.Total,
            passed = run.Passed,
            failed = run.Failed,
            all_passed = run.AllPassed,
            status = run.Status,
            created_at = run.CreatedAt,
            results = run.Results.OrderBy(result => result.TestName).Select(result => new
            {
                test_name = result.TestName,
                mean_error = result.MeanError,
                max_error = result.MaxError,
                percentile_p95 = result.PercentileP95,
                threshold = result.Threshold,
                passed = result.Passed,
                width = result.Width,
                height = result.Height,
            }),
        });
    }

    [HttpGet("{runId}/images")]
    public IActionResult GetImageUrls(string runId, [FromQuery] string testName)
    {
        var encoded = Uri.EscapeDataString(testName);
        return Ok(new
        {
            reference = System.IO.File.Exists(runStore.GetImagePath(runId, testName, "reference.png"))
                ? $"/api/results/{Uri.EscapeDataString(runId)}/image/reference?testName={encoded}" : null,
            test = System.IO.File.Exists(runStore.GetImagePath(runId, testName, "test.png"))
                ? $"/api/results/{Uri.EscapeDataString(runId)}/image/test?testName={encoded}" : null,
            diff = System.IO.File.Exists(runStore.GetImagePath(runId, testName, "diff.png"))
                ? $"/api/results/{Uri.EscapeDataString(runId)}/image/diff?testName={encoded}" : null,
        });
    }

    [HttpGet("{runId}/image/reference")]
    public IActionResult GetReferenceImage(string runId, [FromQuery] string testName) => ServeImage(runId, testName, "reference.png");

    [HttpGet("{runId}/image/test")]
    public IActionResult GetTestImage(string runId, [FromQuery] string testName) => ServeImage(runId, testName, "test.png");

    [HttpGet("{runId}/image/diff")]
    public IActionResult GetDiffImage(string runId, [FromQuery] string testName) => ServeImage(runId, testName, "diff.png");

    [HttpPost("{runId}/approve")]
    public async Task<IActionResult> Approve(string runId, CancellationToken cancellationToken)
    {
        var run = await runStore.UpdateStatusAsync(runId, "approved", cancellationToken);
        if (run is null)
        {
            return NotFound(new { error = "run が見つかりません。" });
        }

        await hubContext.Clients
            .Group(TestRunHub.RunGroupName(runId))
            .SendAsync("RunStatusChanged", runId, "approved", cancellationToken);

        var context = BuildVcsContext(run);
        var provider = vcsProviderResolver.Resolve(run.VcsProvider);

        var serverUrl = Environment.GetEnvironmentVariable("FLIP_SERVER_URL") ?? string.Empty;
        var environmentUrl = string.IsNullOrEmpty(serverUrl) ? null : $"{serverUrl.TrimEnd('/')}/results/{runId}";

        if (!string.IsNullOrEmpty(run.Repo))
        {
            await provider.UpdateDeploymentStatusAsync(
                context,
                "success",
                $"画像テストがApproveされました (run_id: {runId})",
                environmentUrl);

            var reviewUrl = environmentUrl ?? string.Empty;
            await provider.PostPullRequestCommentAsync(
                context,
                $"✅ 画像テストがApproveされました。\n\nRun ID: `{runId}`\n[テスト結果を確認]({reviewUrl})");
        }

        logger.LogInformation("Approve: RunId={RunId}, Provider={Provider}", runId, run.VcsProvider);
        return Ok(new { status = "approved", run_id = runId });
    }

    [HttpPost("{runId}/reject")]
    public async Task<IActionResult> Reject(string runId, [FromBody] RejectRequest? request, CancellationToken cancellationToken)
    {
        var run = await runStore.UpdateStatusAsync(runId, "rejected", cancellationToken);
        if (run is null)
        {
            return NotFound(new { error = "run が見つかりません。" });
        }

        await hubContext.Clients
            .Group(TestRunHub.RunGroupName(runId))
            .SendAsync("RunStatusChanged", runId, "rejected", cancellationToken);

        var reason = request?.Reason ?? "画像テストがRejectされました。";

        var context = BuildVcsContext(run);
        var provider = vcsProviderResolver.Resolve(run.VcsProvider);

        var serverUrl = Environment.GetEnvironmentVariable("FLIP_SERVER_URL") ?? string.Empty;
        var environmentUrl = string.IsNullOrEmpty(serverUrl) ? null : $"{serverUrl.TrimEnd('/')}/results/{runId}";

        if (!string.IsNullOrEmpty(run.Repo))
        {
            await provider.UpdateDeploymentStatusAsync(
                context,
                "failure",
                $"画像テストがRejectされました: {reason}",
                environmentUrl);

            var reviewUrl = environmentUrl ?? string.Empty;
            await provider.PostPullRequestCommentAsync(
                context,
                $"❌ 画像テストがRejectされました。\n\n**理由:** {reason}\n\nRun ID: `{runId}`\n[テスト結果を確認]({reviewUrl})");
        }

        logger.LogInformation("Reject: RunId={RunId}, Provider={Provider}, Reason={Reason}", runId, run.VcsProvider, reason);
        return Ok(new { status = "rejected", run_id = runId, reason });
    }

    private VcsContext BuildVcsContext(StoredRun run)
    {
        return new VcsContext(
            run.VcsProvider,
            run.Repo,
            run.RunId,
            run.PrNumber,
            "image-review");
    }

    private IActionResult ServeImage(string runId, string testName, string fileName)
    {
        var imagePath = runStore.GetImagePath(runId, testName, fileName);
        if (!System.IO.File.Exists(imagePath))
        {
            return NotFound(new { error = "画像が見つかりません。" });
        }

        return PhysicalFile(imagePath, "image/png");
    }
}

public sealed record UploadResultsRequest(
    string RunId,
    string? PrNumber,
    string? CommitSha,
    string? Branch,
    string? Repo,
    string? VcsProvider,
    int Total,
    int Passed,
    int Failed,
    bool AllPassed,
    IReadOnlyList<TestResultDto> Results);

public sealed record TestResultDto(
    string TestName,
    float MeanError,
    float MaxError,
    float PercentileP95,
    float Threshold,
    bool Passed,
    int Width,
    int Height);

public sealed record RejectRequest(string? Reason);
