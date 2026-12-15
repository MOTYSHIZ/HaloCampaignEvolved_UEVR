using System;
using System.Collections.Generic;
using System.Globalization;
using System.IO;
using System.Linq;
using System.Net;
using System.Net.Http;
using System.Security.Cryptography;
using System.Text.Json;
using System.Threading;
using System.Threading.Tasks;

namespace HaloCEVR {
    record Asset(string Name, string Url, string Sha256, long Bytes);

    // Launcher: the whole package, launcher included. Mod and Uevr: the same parts on their own, which is all that releases
    // from before this launcher have. At least one of Launcher and Mod is there.
    record Release(string Tag, DateTime Published, bool Prerelease, Asset? Launcher, Asset? Mod, Asset? Uevr) {
        public string Page => ReleaseFeed.ReleasePage + "/tag/" + Tag;

        // What installing this release downloads. The whole package serves even when the launcher in it is not wanted.
        public Asset[] Needed => Launcher != null ? new[] { Launcher } : Uevr != null ? new[] { Mod!, Uevr } : new[] { Mod! };
    }

    // What GitHub offers. Asked only when the player presses the button; nothing here runs on its own.
    class ReleaseFeed : IDisposable {
        const string Repository = "MOTYSHIZ/HaloCampaignEvolved_UEVR";
        public const string ReleasePage = "https://github.com/" + Repository + "/releases";
        const string ListUrl = "https://api.github.com/repos/" + Repository + "/releases?per_page=30";
        const string AssetPrefix = "https://github.com/" + Repository + "/releases/download/";

        const int MaxListBytes = 4 * 1024 * 1024;
        const long MaxAssetBytes = 512L * 1024 * 1024;

        // GitHub and the storage it redirects downloads to. Anything else is refused.
        static readonly string[] Hosts = { "api.github.com", "github.com", "release-assets.githubusercontent.com", "objects.githubusercontent.com" };

        readonly HttpClient m_http;

        public TimeSpan AnswerLimit { get; init; } = TimeSpan.FromSeconds(60); // for GitHub to begin its answer

        public ReleaseFeed(HttpMessageHandler? handler = null) {
            m_http = new HttpClient(handler ?? new SocketsHttpHandler { AllowAutoRedirect = false, ConnectTimeout = TimeSpan.FromSeconds(20) }) {
                Timeout = Timeout.InfiniteTimeSpan, // each request below has its own limit
            };
            m_http.DefaultRequestHeaders.UserAgent.ParseAdd("HaloCEVRLauncher");
        }

        public void Dispose() => m_http.Dispose();

        public async Task<List<Release>> List(CancellationToken cancel) {
            using var limit = CancellationTokenSource.CreateLinkedTokenSource(cancel);
            limit.CancelAfter(TimeSpan.FromSeconds(45));

            try {
                using var response = await Get(ListUrl, limit.Token);
                using var stream = await response.Content.ReadAsStreamAsync(limit.Token);
                using var text = new MemoryStream();
                var buffer = new byte[81920];

                for (int got; (got = await stream.ReadAsync(buffer, limit.Token)) > 0;) {
                    text.Write(buffer, 0, got);

                    if (text.Length > MaxListBytes) {
                        throw new LauncherException("GitHub's list of releases is larger than expected.");
                    }
                }

                return Parse(text.ToArray());
            } catch (OperationCanceledException) when (!cancel.IsCancellationRequested) {
                throw new LauncherException("GitHub did not answer in time.");
            } catch (IOException ex) {
                throw new LauncherException("The connection to GitHub was lost. Try again.", false, ex);
            }
        }

        // Every release the launcher can install, highest version first. Publish date only breaks ties: a hotfix to an older
        // line, published later, must not come out above the newer line and be offered as an update.
        public static List<Release> Parse(byte[] json) {
            try {
                using var document = JsonDocument.Parse(json);
                var releases = document.RootElement.EnumerateArray().Select(FromJson).OfType<Release>().ToList();
                releases.Sort((a, b) => Newer(b, a));
                return releases;
            } catch (Exception ex) when (ex is JsonException or InvalidOperationException) {
                throw new LauncherException("GitHub's list of releases could not be read.", false, ex);
            }
        }

        // "v0.95.0" or "0.9.1-rc1": its numbers, and whether anything follows them. Null when the tag is not a version.
        internal static (int[] Numbers, bool Suffix)? VersionOf(string tag) {
            var text = tag.StartsWith("v", StringComparison.OrdinalIgnoreCase) ? tag[1..] : tag;
            int end = 0;

            while (end < text.Length && (char.IsDigit(text[end]) || text[end] == '.')) {
                ++end;
            }

            var parts = text[..end].Split('.');

            if (end == 0 || parts.Length > 4 || parts.Any(p => p.Length is 0 or > 9)) {
                return null;
            }

            return (parts.Select(int.Parse).ToArray(), end < text.Length);
        }

        // Above zero when `a` is the newer: the higher version, then a full release over a pre-release or suffix of the same
        // numbers, then the later date. A tag that is not a version sorts below every one that is.
        internal static int Newer(Release a, Release b) {
            var (va, vb) = (VersionOf(a.Tag), VersionOf(b.Tag));

            if (va is { } x && vb is { } y) {
                for (int i = 0; i < Math.Max(x.Numbers.Length, y.Numbers.Length); ++i) {
                    int order = (i < x.Numbers.Length ? x.Numbers[i] : 0).CompareTo(i < y.Numbers.Length ? y.Numbers[i] : 0);

                    if (order != 0) {
                        return order;
                    }
                }

                if ((x.Suffix || a.Prerelease) != (y.Suffix || b.Prerelease)) {
                    return x.Suffix || a.Prerelease ? -1 : 1;
                }
            } else if ((va == null) != (vb == null)) {
                return va == null ? -1 : 1;
            }

            return a.Published.CompareTo(b.Published);
        }

        static string Text(JsonElement element, string name) =>
            element.TryGetProperty(name, out var value) && value.ValueKind == JsonValueKind.String ? value.GetString()! : "";

        static Release? FromJson(JsonElement release) {
            if (!release.TryGetProperty("draft", out var draft) || draft.ValueKind != JsonValueKind.False ||
                !release.TryGetProperty("assets", out var assets) || assets.ValueKind != JsonValueKind.Array ||
                !DateTime.TryParse(Text(release, "published_at"), CultureInfo.InvariantCulture, DateTimeStyles.AdjustToUniversal, out var published)) {
                return null;
            }

            var tag = Text(release, "tag_name");

            if (tag.Length is 0 or > 64 || tag.Any(c => !char.IsLetterOrDigit(c) && c is not ('.' or '-' or '_'))) {
                return null;
            }

            bool prerelease = release.TryGetProperty("prerelease", out var pre) && pre.ValueKind == JsonValueKind.True;
            var (launcher, mod, uevr) = (Only(assets, IsLauncherPackage), Only(assets, IsModZip), Only(assets, IsUevrZip));
            return launcher == null && mod == null ? null : new Release(tag, published, prerelease, launcher, mod, uevr);
        }

        // The one file whose name fits, if it comes from this repository's own releases, with GitHub's SHA-256 and size.
        static Asset? Only(JsonElement assets, Func<string, bool> fits) {
            var found = assets.EnumerateArray().Where(a => fits(Text(a, "name"))).ToList();

            if (found.Count != 1) {
                return null;
            }

            var asset = found[0];
            var url = Text(asset, "browser_download_url");
            var digest = Text(asset, "digest");

            if (!url.StartsWith(AssetPrefix, StringComparison.Ordinal) || url.Contains("..") || url.IndexOfAny(new[] { '\\', '?', '#', '%', '\r', '\n', '\t' }) >= 0 ||
                !digest.StartsWith("sha256:", StringComparison.Ordinal) || digest.Length != 71 || !digest[7..].All(Uri.IsHexDigit) ||
                !asset.TryGetProperty("size", out var size) || size.ValueKind != JsonValueKind.Number || !size.TryGetInt64(out var bytes) ||
                bytes <= 0 || bytes > MaxAssetBytes) {
                return null;
            }

            return new Asset(Text(asset, "name"), url, digest[7..].ToLowerInvariant(), bytes);
        }

        // "HaloCEVR-Launcher.zip" or "HaloCEVR-Launcher-<version>.zip". A diagnostic package is never an update.
        public static bool IsLauncherPackage(string name) {
            var lower = name.ToLowerInvariant();
            return (lower == "halocevr-launcher.zip" || (lower.StartsWith("halocevr-launcher-", StringComparison.Ordinal) && lower.EndsWith(".zip", StringComparison.Ordinal))) &&
                   !lower.Contains("diagnostic");
        }

        static bool IsModZip(string name) => name.Equals("HaloCampaignEvolved.zip", StringComparison.OrdinalIgnoreCase);

        // Our UEVR build. v0.4.6's "UEVR-monofix" is not one: it was an optional extra.
        static bool IsUevrZip(string name) =>
            name.StartsWith("UEVR-HaloVR-", StringComparison.OrdinalIgnoreCase) && name.EndsWith(".zip", StringComparison.OrdinalIgnoreCase);

        // Downloads to `file`, which only gets its name once the size and the checksum match GitHub's.
        public async Task Download(Asset asset, string file, IProgress<long>? progress, CancellationToken cancel) {
            Directory.CreateDirectory(Path.GetDirectoryName(file)!);
            var partial = file + ".partial";

            using (var response = await Get(asset.Url, cancel))
            using (var stream = await response.Content.ReadAsStreamAsync(cancel))
            using (var output = new FileStream(partial, FileMode.Create, FileAccess.Write, FileShare.None))
            using (var sha = IncrementalHash.CreateHash(HashAlgorithmName.SHA256)) {
                var buffer = new byte[1 << 17];
                long total = 0;

                while (true) {
                    // No overall limit (a slow line is fine), but a connection that stops sending is given up.
                    using var stall = CancellationTokenSource.CreateLinkedTokenSource(cancel);
                    stall.CancelAfter(TimeSpan.FromSeconds(60));
                    int got;

                    try {
                        got = await stream.ReadAsync(buffer, stall.Token);
                    } catch (Exception ex) when (ex is IOException || (ex is OperationCanceledException && !cancel.IsCancellationRequested)) {
                        throw new LauncherException("The download stopped. Check your connection and try again.", false, ex);
                    }

                    if (got == 0) {
                        break;
                    }

                    if ((total += got) > asset.Bytes) {
                        throw new LauncherException("The download is larger than GitHub says it should be. Nothing was installed.");
                    }

                    sha.AppendData(buffer, 0, got);
                    await output.WriteAsync(buffer.AsMemory(0, got), cancel);
                    progress?.Report(total);
                }

                if (total != asset.Bytes || Convert.ToHexString(sha.GetHashAndReset()).ToLowerInvariant() != asset.Sha256) {
                    throw new LauncherException("The download does not match the release's checksum. Nothing was installed. Try again.");
                }
            }

            File.Move(partial, file, true);
        }

        async Task<HttpResponseMessage> Get(string url, CancellationToken cancel) {
            for (int hop = 0; hop < 6; ++hop) {
                if (!Uri.TryCreate(url, UriKind.Absolute, out var uri) || uri.Scheme != Uri.UriSchemeHttps || !uri.IsDefaultPort || !Hosts.Contains(uri.Host)) {
                    throw new LauncherException("The download was sent to an address that is not GitHub's. Nothing was downloaded.");
                }

                HttpResponseMessage response;
                using var limit = CancellationTokenSource.CreateLinkedTokenSource(cancel);
                limit.CancelAfter(AnswerLimit);

                try {
                    response = await m_http.GetAsync(uri, HttpCompletionOption.ResponseHeadersRead, limit.Token);
                } catch (OperationCanceledException) when (!cancel.IsCancellationRequested) {
                    throw new LauncherException("GitHub did not answer in time. Try again.");
                } catch (HttpRequestException ex) {
                    throw new LauncherException("GitHub could not be reached. Check your connection and try again.", false, ex);
                }

                if ((int)response.StatusCode is >= 300 and < 400 && response.Headers.Location != null) {
                    url = new Uri(uri, response.Headers.Location).AbsoluteUri;
                    response.Dispose();
                    continue;
                }

                if (response.IsSuccessStatusCode) {
                    return response;
                }

                var status = response.StatusCode;
                response.Dispose();
                throw new LauncherException(status is HttpStatusCode.Forbidden or HttpStatusCode.TooManyRequests
                    ? "GitHub is limiting requests from your network right now. Try again in an hour, or use the release page."
                    : $"GitHub answered with an error ({(int)status}). Try again later, or use the release page.");
            }

            throw new LauncherException("The download was redirected too many times.");
        }
    }
}
