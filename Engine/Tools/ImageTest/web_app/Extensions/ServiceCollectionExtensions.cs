using ImageTest.WebApp.Configuration;
using ImageTest.WebApp.Data;
using ImageTest.WebApp.Services.Vcs.Abstractions;
using ImageTest.WebApp.Services.Vcs.GitHub;
using ImageTest.WebApp.Services.Vcs.GitLab;
using ImageTest.WebApp.Services.Vcs.Resolver;
using Microsoft.EntityFrameworkCore;

namespace ImageTest.WebApp.Extensions;

public static class ServiceCollectionExtensions
{
    public static void AddApplicationServices(this WebApplicationBuilder builder)
    {
        builder.Services.Configure<StorageOptions>(
            builder.Configuration.GetSection(StorageOptions.SectionName));

        var storage = builder.Configuration.GetSection(StorageOptions.SectionName).Get<StorageOptions>() ?? new StorageOptions();
        var dbPath = Path.Combine(builder.Environment.ContentRootPath, storage.ResultsDirectoryName, storage.DatabaseFileName);
        Directory.CreateDirectory(Path.GetDirectoryName(dbPath)!);

        builder.Services.AddControllers();
        builder.Services.AddEndpointsApiExplorer();
        builder.Services.AddSwaggerGen(c =>
        {
            c.SwaggerDoc("v1", new() { Title = "FLIP Image Test API", Version = "v1" });
        });

        builder.Services.AddDbContext<AppDbContext>(opt =>
            opt.UseSqlite($"Data Source={dbPath}"));

        builder.Services.AddSignalR();

        builder.Services.AddHttpClient(VcsProviderType.GitHub);
        builder.Services.AddHttpClient(VcsProviderType.GitLab);

        builder.Services.AddScoped<IVcsProvider, GitHubVcsProvider>();
        builder.Services.AddScoped<IVcsProvider, GitLabVcsProvider>();
        builder.Services.AddScoped<IVcsProviderResolver, DefaultVcsProviderResolver>();

        builder.Services.AddSpaStaticFiles(config =>
        {
            config.RootPath = "ClientApp/dist";
        });
    }
}
