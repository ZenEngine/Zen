using ImageTest.WebApp.Data;
using ImageTest.WebApp.Hubs;
using ImageTest.WebApp.Models;
using ImageTest.WebApp.Services;
using Microsoft.AspNetCore.Mvc;
using Microsoft.AspNetCore.SignalR;
using Microsoft.EntityFrameworkCore;

namespace ImageTest.WebApp.Controllers;

[ApiController]
[Route("api/results")]
public sealed class ResultsController(
    AppDbContext db,
    GitHubService gitHub,
    IHubContext<TestRunHub> hubContext,
    IWebHostEnvironment env,
    ILogger<ResultsController> logger) : ControllerBase
{
    // ----------------------------------------------------------------
    // アップロード
    // ----------------------------------------------------------------

    /// <summary>CIから結果サマリーJSONをアップロードする。</summary>
    [HttpPost("upload")]
    public async Task<IActionResult> UploadResults([FromBody] UploadResultsRequest request)
    {
        if (string.IsNullOrWhiteSpace(request.RunId))
        {
            return BadRequest(new { error = "run_id が必要です。" });
        }

        var run = await db.TestRuns.FindAsync(request.RunId);
        if (run is null)
        {
            run = new TestRun { RunId = request.RunId };
            db.TestRuns.Add(run);
        }

        run.PrNumber = request.PrNumber ?? string.Empty;
        run.CommitSha = request.CommitSha ?? string.Empty;
        run.Branch = request.Branch ?? string.Empty;
        run.Repo = request.Repo ?? string.Empty;
        run.Total = request.Total;
        run.Passed = request.Passed;
        run.Failed = request.Failed;
        run.AllPassed = request.AllPassed;
        run.Status = RunStatus.Pending;

        foreach (var r in request.Results)
        {
            var existing = await db.TestResults
                .FirstOrDefaultAsync(t => t.RunId == request.RunId && t.TestName == r.TestName);

            if (existing is null)
            {
                existing = new TestResult { RunId = request.RunId, TestName = r.TestName };
                db.TestResults.Add(existing);
            }

            existing.MeanError = r.MeanError;
            existing.MaxError = r.MaxError;
            existing.PercentileP95 = r.PercentileP95;
            existing.Threshold = r.Threshold;
            existing.Passed = r.Passed;
            existing.Width = r.Width;
            existing.Height = r.Height;
        }

        await db.SaveChangesAsync();

        // SignalR でリアルタイム通知
        await hubContext.Clients
            .Group(TestRunHub.RunGroupName(request.RunId))
            .SendAsync("RunUpdated", request.RunId);

        logger.LogInformation("結果をアップロードしました: RunId={RunId}", request.RunId);
        return Ok(new { status = "ok", run_id = request.RunId });
    }

    /// <summary>画像をアップロードして保存する。</summary>
    /// <param name="runId">CIランID</param>
    /// <param name="testName">テスト名 (クエリパラメーター)</param>
    /// <param name="kind">diff / reference / test のいずれか</param>
    [HttpPost("{runId}/image")]
    public async Task<IActionResult> UploadImage(
        string runId,
        [FromQuery] string testName,
        [FromQuery] string kind)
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

        var dir = GetImageDir(runId, testName);
        Directory.CreateDirectory(dir);
        var filePath = Path.Combine(dir, fileName);
        await using var fs = System.IO.File.Create(filePath);
        await Request.Body.CopyToAsync(fs);
        return Ok(new { status = "ok" });
    }

    // ----------------------------------------------------------------
    // 参照
    // ----------------------------------------------------------------

    /// <summary>全CIランの一覧を返す。</summary>
    [HttpGet]
    public async Task<IActionResult> ListRuns()
    {
        var runs = await db.TestRuns
            .OrderByDescending(r => r.CreatedAt)
            .Take(100)
            .Select(r => new
            {
                run_id = r.RunId,
                pr_number = r.PrNumber,
                commit_sha = r.CommitSha,
                branch = r.Branch,
                repo = r.Repo,
                total = r.Total,
                passed = r.Passed,
                failed = r.Failed,
                all_passed = r.AllPassed,
                status = r.Status.ToString().ToLowerInvariant(),
                created_at = r.CreatedAt,
            })
            .ToListAsync();

        return Ok(runs);
    }

    /// <summary>特定CIランの結果一覧を返す。</summary>
    [HttpGet("{runId}")]
    public async Task<IActionResult> GetRun(string runId)
    {
        var run = await db.TestRuns
            .Include(r => r.Results)
            .FirstOrDefaultAsync(r => r.RunId == runId);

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
            total = run.Total,
            passed = run.Passed,
            failed = run.Failed,
            all_passed = run.AllPassed,
            status = run.Status.ToString().ToLowerInvariant(),
            created_at = run.CreatedAt,
            results = run.Results.OrderBy(r => r.TestName).Select(r => new
            {
                test_name = r.TestName,
                mean_error = r.MeanError,
                max_error = r.MaxError,
                percentile_p95 = r.PercentileP95,
                threshold = r.Threshold,
                passed = r.Passed,
                width = r.Width,
                height = r.Height,
            }),
        });
    }

    /// <summary>テストの画像 URL を返す。</summary>
    [HttpGet("{runId}/images")]
    public IActionResult GetImageUrls(string runId, [FromQuery] string testName)
    {
        var dir = GetImageDir(runId, testName);
        var encoded = Uri.EscapeDataString(testName);
        return Ok(new
        {
            reference = System.IO.File.Exists(Path.Combine(dir, "reference.png"))
                ? $"/api/results/{Uri.EscapeDataString(runId)}/image/reference?testName={encoded}" : null,
            test = System.IO.File.Exists(Path.Combine(dir, "test.png"))
                ? $"/api/results/{Uri.EscapeDataString(runId)}/image/test?testName={encoded}" : null,
            diff = System.IO.File.Exists(Path.Combine(dir, "diff.png"))
                ? $"/api/results/{Uri.EscapeDataString(runId)}/image/diff?testName={encoded}" : null,
        });
    }

    [HttpGet("{runId}/image/reference")]
    public IActionResult GetReferenceImage(string runId, [FromQuery] string testName)
        => ServeImage(runId, testName, "reference.png");

    [HttpGet("{runId}/image/test")]
    public IActionResult GetTestImage(string runId, [FromQuery] string testName)
        => ServeImage(runId, testName, "test.png");

    [HttpGet("{runId}/image/diff")]
    public IActionResult GetDiffImage(string runId, [FromQuery] string testName)
        => ServeImage(runId, testName, "diff.png");

    // ----------------------------------------------------------------
    // Approve / Reject
    // ----------------------------------------------------------------

    /// <summary>CIランをApproveする。</summary>
    [HttpPost("{runId}/approve")]
    public async Task<IActionResult> Approve(string runId)
    {
        var run = await db.TestRuns.FindAsync(runId);
        if (run is null)
        {
            return NotFound(new { error = "run が見つかりません。" });
        }

        run.Status = RunStatus.Approved;
        await db.SaveChangesAsync();

        // SignalR 通知
        await hubContext.Clients
            .Group(TestRunHub.RunGroupName(runId))
            .SendAsync("RunStatusChanged", runId, "approved");

        // GitHub Deployment ステータスを更新
        if (!string.IsNullOrEmpty(run.Repo))
        {
            var serverUrl = Environment.GetEnvironmentVariable("FLIP_SERVER_URL") ?? string.Empty;
            var environmentUrl = string.IsNullOrEmpty(serverUrl) ? null : $"{serverUrl}/results/{runId}";
            await gitHub.UpdateDeploymentStatusAsync(
                run.Repo, runId, "success",
                $"画像テストがApproveされました (run_id: {runId})", environmentUrl);

            if (!string.IsNullOrEmpty(run.PrNumber))
            {
                var reviewUrl = environmentUrl ?? string.Empty;
                await gitHub.PostPrCommentAsync(
                    run.Repo, run.PrNumber,
                    $"✅ 画像テストがApproveされました。\n\nRun ID: `{runId}`\n[テスト結果を確認]({reviewUrl})");
            }
        }

        logger.LogInformation("Approve: RunId={RunId}", runId);
        return Ok(new { status = "approved", run_id = runId });
    }

    /// <summary>CIランをRejectする。</summary>
    [HttpPost("{runId}/reject")]
    public async Task<IActionResult> Reject(string runId, [FromBody] RejectRequest? request)
    {
        var run = await db.TestRuns.FindAsync(runId);
        if (run is null)
        {
            return NotFound(new { error = "run が見つかりません。" });
        }

        run.Status = RunStatus.Rejected;
        await db.SaveChangesAsync();

        // SignalR 通知
        await hubContext.Clients
            .Group(TestRunHub.RunGroupName(runId))
            .SendAsync("RunStatusChanged", runId, "rejected");

        var reason = request?.Reason ?? "画像テストがRejectされました。";

        if (!string.IsNullOrEmpty(run.Repo))
        {
            var serverUrl = Environment.GetEnvironmentVariable("FLIP_SERVER_URL") ?? string.Empty;
            var environmentUrl = string.IsNullOrEmpty(serverUrl) ? null : $"{serverUrl}/results/{runId}";
            await gitHub.UpdateDeploymentStatusAsync(
                run.Repo, runId, "failure",
                $"画像テストがRejectされました: {reason}", environmentUrl);

            if (!string.IsNullOrEmpty(run.PrNumber))
            {
                var reviewUrl = environmentUrl ?? string.Empty;
                await gitHub.PostPrCommentAsync(
                    run.Repo, run.PrNumber,
                    $"❌ 画像テストがRejectされました。\n\n**理由:** {reason}\n\nRun ID: `{runId}`\n[テスト結果を確認]({reviewUrl})");
            }
        }

        logger.LogInformation("Reject: RunId={RunId}, Reason={Reason}", runId, reason);
        return Ok(new { status = "rejected", run_id = runId, reason });
    }

    // ----------------------------------------------------------------
    // プライベートヘルパー
    // ----------------------------------------------------------------

    private string GetImageDir(string runId, string testName)
    {
        var safeName = testName.Replace('/', Path.DirectorySeparatorChar).Replace("..", string.Empty);
        return Path.Combine(env.ContentRootPath, "results", runId, safeName);
    }

    private IActionResult ServeImage(string runId, string testName, string fileName)
    {
        var path = Path.Combine(GetImageDir(runId, testName), fileName);
        if (!System.IO.File.Exists(path))
        {
            return NotFound(new { error = "画像が見つかりません。" });
        }
        return PhysicalFile(path, "image/png");
    }
}

// ----------------------------------------------------------------
// Request / Response DTO
// ----------------------------------------------------------------

public sealed record UploadResultsRequest(
    string RunId,
    string? PrNumber,
    string? CommitSha,
    string? Branch,
    string? Repo,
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
