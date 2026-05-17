using ImageTest.WebApp.Services.Vcs.Abstractions;

namespace ImageTest.WebApp.Services.Vcs.Resolver;

public sealed class DefaultVcsProviderResolver(
    IEnumerable<IVcsProvider> providers,
    ILogger<DefaultVcsProviderResolver> logger) : IVcsProviderResolver
{
    private readonly Dictionary<string, IVcsProvider> _providers = providers
        .ToDictionary(p => p.ProviderName, StringComparer.OrdinalIgnoreCase);

    public IVcsProvider Resolve(string providerName)
    {
        var normalized = string.IsNullOrWhiteSpace(providerName)
            ? VcsProviderType.GitHub
            : providerName.Trim().ToLowerInvariant();

        if (_providers.TryGetValue(normalized, out var provider))
        {
            return provider;
        }

        logger.LogWarning("未対応VCSプロバイダが指定されました。GitHubへフォールバックします: {Provider}", normalized);
        return _providers[VcsProviderType.GitHub];
    }
}
