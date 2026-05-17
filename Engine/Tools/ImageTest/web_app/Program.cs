using ImageTest.WebApp.Data;
using ImageTest.WebApp.Hubs;
using ImageTest.WebApp.Services;
using Microsoft.EntityFrameworkCore;

var builder = WebApplication.CreateBuilder(args);

// ----------------------------------------------------------------
// サービス登録
// ----------------------------------------------------------------
builder.Services.AddControllers();
builder.Services.AddEndpointsApiExplorer();
builder.Services.AddSwaggerGen(c =>
{
    c.SwaggerDoc("v1", new() { Title = "FLIP Image Test API", Version = "v1" });
});

// EF Core + SQLite
var dbPath = Path.Combine(builder.Environment.ContentRootPath, "results", "imagetest.db");
Directory.CreateDirectory(Path.GetDirectoryName(dbPath)!);
builder.Services.AddDbContext<AppDbContext>(opt =>
    opt.UseSqlite($"Data Source={dbPath}"));

// SignalR
builder.Services.AddSignalR();

// HttpClient for GitHub API
builder.Services.AddHttpClient("GitHub");
builder.Services.AddScoped<GitHubService>();

// SPA 静的ファイル (本番ビルド後の dist を配信)
builder.Services.AddSpaStaticFiles(config =>
{
    config.RootPath = "ClientApp/dist";
});

var app = builder.Build();

// ----------------------------------------------------------------
// DB 初期化 (起動時に自動作成)
// ----------------------------------------------------------------
using (var scope = app.Services.CreateScope())
{
    var db = scope.ServiceProvider.GetRequiredService<AppDbContext>();
    db.Database.EnsureCreated();
}

// ----------------------------------------------------------------
// ミドルウェア
// ----------------------------------------------------------------
if (app.Environment.IsDevelopment())
{
    app.UseSwagger();
    app.UseSwaggerUI();
}

app.UseStaticFiles();

if (!app.Environment.IsDevelopment())
{
    app.UseSpaStaticFiles();
}

app.UseRouting();

app.MapControllers();
app.MapHub<TestRunHub>("/hubs/testrun");

// SPA フォールバック (React Router のルートに対応)
app.UseSpa(spa =>
{
    spa.Options.SourcePath = "ClientApp";
    if (app.Environment.IsDevelopment())
    {
        // Vite 開発サーバーにプロキシ
        spa.UseProxyToSpaDevelopmentServer("http://localhost:5173");
    }
});

app.Run();
