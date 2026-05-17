using ImageTest.WebApp.Services.Vcs.Abstractions;

namespace ImageTest.WebApp.Services.Vcs.Resolver;

public interface IVcsProviderResolver
{
    IVcsProvider Resolve(string providerName);
}
