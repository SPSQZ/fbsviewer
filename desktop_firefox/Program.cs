using System;
using System.Collections.Concurrent;
using System.Diagnostics;
using System.IO;
using System.Linq;
using System.Net;
using System.Net.Http;
using System.Net.Sockets;
using System.Text;
using System.Text.Json;
using System.Threading;
using System.Threading.Tasks;
using System.Windows.Forms;

namespace FBXViewerFirefox;

internal static class Program
{
    private static readonly string[] TextureExts = [".png", ".jpg", ".jpeg", ".tga", ".bmp", ".webp"];
    private static readonly string StateDir = Path.Combine(
        Environment.GetFolderPath(Environment.SpecialFolder.LocalApplicationData),
        "FBXViewer_Firefox"
    );
    private static readonly string PortFile = Path.Combine(StateDir, "server.port");

    private static string? _activeDirectory;
    private static string? _activeFileName;
    private static long _revision = 1;
    private static DateTime _lastClientSeenUtc = DateTime.UtcNow;
    private static readonly object StateLock = new();
    private static readonly ConcurrentDictionary<Guid, StreamWriter> SseClients = new();

    [STAThread]
    static int Main(string[] args)
    {
        ApplicationConfiguration.Initialize();
        Directory.CreateDirectory(StateDir);

        string? argPath = args.Length > 0 ? args[0] : null;
        string? fullPath = null;
        if (!string.IsNullOrWhiteSpace(argPath))
        {
            try { fullPath = Path.GetFullPath(argPath); } catch { fullPath = null; }
        }

        if (TrySendToExistingInstance(fullPath))
        {
            return 0;
        }

        SetTargetPath(fullPath);

        int port = FindFreePort();
        File.WriteAllText(PortFile, port.ToString());

        using var cts = new CancellationTokenSource();
        using var listener = new HttpListener();
        listener.Prefixes.Add($"http://127.0.0.1:{port}/");
        listener.Start();

        _ = Task.Run(() => RunServerAsync(listener, cts.Token));

        try
        {
            using var browserProc = LaunchFirefoxWindow($"http://127.0.0.1:{port}/");
            if (browserProc != null)
            {
                browserProc.WaitForExit();
                // If Firefox forked or had a brief reload, stay alive while an SSE client is still connected
                while (!SseClients.IsEmpty || (DateTime.UtcNow - _lastClientSeenUtc).TotalSeconds < 3.0)
                {
                    Thread.Sleep(500);
                }
            }
            else
            {
                Process.Start(new ProcessStartInfo($"http://127.0.0.1:{port}/") { UseShellExecute = true });
                Thread.Sleep(Timeout.Infinite);
            }
        }
        finally
        {
            cts.Cancel();
            try { listener.Stop(); } catch { }
            try
            {
                if (File.Exists(PortFile) && File.ReadAllText(PortFile).Trim() == port.ToString())
                {
                    File.Delete(PortFile);
                }
            }
            catch { }
        }

        return 0;
    }

    private static bool TrySendToExistingInstance(string? targetPath)
    {
        if (!File.Exists(PortFile)) return false;
        if (!int.TryParse(File.ReadAllText(PortFile).Trim(), out int port)) return false;

        try
        {
            using var client = new HttpClient { Timeout = TimeSpan.FromMilliseconds(500) };
            var ping = client.GetAsync($"http://127.0.0.1:{port}/api/ping").GetAwaiter().GetResult();
            if (!ping.IsSuccessStatusCode) return false;

            var body = JsonSerializer.Serialize(new { path = targetPath });
            using var content = new StringContent(body, Encoding.UTF8, "application/json");
            var res = client.PostAsync($"http://127.0.0.1:{port}/api/open", content).GetAwaiter().GetResult();
            return res.IsSuccessStatusCode;
        }
        catch
        {
            return false;
        }
    }

    private static void SetTargetPath(string? fullPath)
    {
        lock (StateLock)
        {
            if (fullPath != null && File.Exists(fullPath))
            {
                _activeDirectory = Path.GetDirectoryName(fullPath);
                _activeFileName = Path.GetFileName(fullPath);
            }
            else if (fullPath != null && Directory.Exists(fullPath))
            {
                _activeDirectory = fullPath;
                _activeFileName = null;
            }
            _revision++;
        }
    }

    private static int FindFreePort()
    {
        var tcp = new TcpListener(IPAddress.Loopback, 0);
        tcp.Start();
        int port = ((IPEndPoint)tcp.LocalEndpoint).Port;
        tcp.Stop();
        return port;
    }

    private static Process? LaunchFirefoxWindow(string url)
    {
        string profileDir = Path.Combine(StateDir, "FirefoxProfile");
        Directory.CreateDirectory(profileDir);

        string[] candidates =
        [
            Path.Combine(Environment.GetFolderPath(Environment.SpecialFolder.LocalApplicationData), @"Mozilla Firefox\firefox.exe"),
            Path.Combine(Environment.GetFolderPath(Environment.SpecialFolder.ProgramFiles), @"Mozilla Firefox\firefox.exe"),
            Path.Combine(Environment.GetFolderPath(Environment.SpecialFolder.ProgramFilesX86), @"Mozilla Firefox\firefox.exe"),
        ];

        string? firefoxExe = candidates.FirstOrDefault(File.Exists);
        if (firefoxExe == null) return null;

        var psi = new ProcessStartInfo
        {
            FileName = firefoxExe,
            Arguments = $"-no-remote -profile \"{profileDir}\" -new-window \"{url}\"",
            UseShellExecute = false
        };
        return Process.Start(psi);
    }

    private static string? ShowNativeFolderDialog()
    {
        string? chosen = null;
        var t = new Thread(() =>
        {
            using var dlg = new FolderBrowserDialog
            {
                Description = "Select folder containing .fbx files",
                UseDescriptionForTitle = true,
                ShowNewFolderButton = false
            };
            if (dlg.ShowDialog() == DialogResult.OK && Directory.Exists(dlg.SelectedPath))
            {
                chosen = dlg.SelectedPath;
            }
        });
        t.SetApartmentState(ApartmentState.STA);
        t.Start();
        t.Join();
        return chosen;
    }

    private static string ResolveWebRoot()
    {
        string webRoot = Path.Combine(AppContext.BaseDirectory, "web");
        if (Directory.Exists(webRoot)) return webRoot;
        return Path.GetFullPath(Path.Combine(AppContext.BaseDirectory, "..", "..", "..", ".."));
    }

    private static async Task RunServerAsync(HttpListener listener, CancellationToken ct)
    {
        string webRoot = ResolveWebRoot();
        while (!ct.IsCancellationRequested)
        {
            HttpListenerContext ctx;
            try
            {
                ctx = await listener.GetContextAsync();
            }
            catch
            {
                break;
            }
            _ = Task.Run(() => HandleRequestAsync(ctx, webRoot, ct), ct);
        }
    }

    private static async Task HandleRequestAsync(HttpListenerContext ctx, string webRoot, CancellationToken ct)
    {
        try
        {
            string path = ctx.Request.Url?.AbsolutePath ?? "/";

            if (path == "/api/ping")
            {
                await WriteTextAsync(ctx.Response, 200, "text/plain", "ok");
                return;
            }

            if (path == "/api/open" && ctx.Request.HttpMethod == "POST")
            {
                using var reader = new StreamReader(ctx.Request.InputStream, Encoding.UTF8);
                string raw = await reader.ReadToEndAsync(ct);
                using var doc = JsonDocument.Parse(raw);
                string? targetPath = doc.RootElement.TryGetProperty("path", out var p) ? p.GetString() : null;
                if (!string.IsNullOrWhiteSpace(targetPath))
                {
                    SetTargetPath(Path.GetFullPath(targetPath));
                    BroadcastSsePayload();
                }
                await WriteTextAsync(ctx.Response, 200, "application/json", "{\"ok\":true}");
                return;
            }

            if (path == "/api/pick-folder" && ctx.Request.HttpMethod == "POST")
            {
                string? folder = ShowNativeFolderDialog();
                if (!string.IsNullOrWhiteSpace(folder))
                {
                    SetTargetPath(folder);
                    string json = BuildFolderPayloadJson();
                    await WriteTextAsync(ctx.Response, 200, "application/json", json);
                }
                else
                {
                    await WriteTextAsync(ctx.Response, 200, "application/json", "{\"cancelled\":true}");
                }
                return;
            }

            if (path == "/api/init")
            {
                _lastClientSeenUtc = DateTime.UtcNow;
                string json = BuildFolderPayloadJson();
                await WriteTextAsync(ctx.Response, 200, "application/json", json);
                return;
            }

            if (path == "/api/events")
            {
                ctx.Response.StatusCode = 200;
                ctx.Response.ContentType = "text/event-stream";
                ctx.Response.Headers["Cache-Control"] = "no-cache";
                var writer = new StreamWriter(ctx.Response.OutputStream, new UTF8Encoding(false)) { AutoFlush = true };
                var id = Guid.NewGuid();
                SseClients[id] = writer;
                _lastClientSeenUtc = DateTime.UtcNow;
                try
                {
                    await writer.WriteLineAsync("event: ready\ndata: {}\n");
                    while (!ct.IsCancellationRequested)
                    {
                        await Task.Delay(5000, ct);
                        _lastClientSeenUtc = DateTime.UtcNow;
                        await writer.WriteLineAsync(": keepalive\n");
                    }
                }
                catch { }
                finally
                {
                    SseClients.TryRemove(id, out _);
                    _lastClientSeenUtc = DateTime.UtcNow;
                }
                return;
            }

            if (path == "/api/file")
            {
                string? name = ctx.Request.QueryString["name"];
                string? dir;
                lock (StateLock) { dir = _activeDirectory; }

                if (string.IsNullOrWhiteSpace(name) || string.IsNullOrWhiteSpace(dir))
                {
                    await WriteTextAsync(ctx.Response, 404, "text/plain", "Not found");
                    return;
                }

                string safeName = Path.GetFileName(name);
                string fullFile = Path.GetFullPath(Path.Combine(dir, safeName));
                if (!fullFile.StartsWith(Path.GetFullPath(dir), StringComparison.OrdinalIgnoreCase) || !File.Exists(fullFile))
                {
                    await WriteTextAsync(ctx.Response, 404, "text/plain", "Not found");
                    return;
                }

                ctx.Response.StatusCode = 200;
                ctx.Response.ContentType = GetMimeType(fullFile);
                await using var fs = File.OpenRead(fullFile);
                ctx.Response.ContentLength64 = fs.Length;
                await fs.CopyToAsync(ctx.Response.OutputStream, ct);
                ctx.Response.Close();
                return;
            }

            // Static web assets
            string rel = path == "/" ? "index.html" : path.TrimStart('/').Replace('/', Path.DirectorySeparatorChar);
            string staticPath = Path.GetFullPath(Path.Combine(webRoot, rel));
            if (!staticPath.StartsWith(Path.GetFullPath(webRoot), StringComparison.OrdinalIgnoreCase) || !File.Exists(staticPath))
            {
                await WriteTextAsync(ctx.Response, 404, "text/plain", "Not found");
                return;
            }

            ctx.Response.StatusCode = 200;
            ctx.Response.ContentType = GetMimeType(staticPath);
            byte[] bytes = await File.ReadAllBytesAsync(staticPath, ct);
            ctx.Response.ContentLength64 = bytes.Length;
            await ctx.Response.OutputStream.WriteAsync(bytes, ct);
            ctx.Response.Close();
        }
        catch
        {
            try { ctx.Response.Abort(); } catch { }
        }
    }

    private static void BroadcastSsePayload()
    {
        string json = BuildFolderPayloadJson();
        string msg = $"event: open\ndata: {json}\n\n";
        foreach (var kv in SseClients)
        {
            try
            {
                kv.Value.Write(msg);
                kv.Value.Flush();
            }
            catch
            {
                SseClients.TryRemove(kv.Key, out _);
            }
        }
    }

    private static string BuildFolderPayloadJson()
    {
        string? dir;
        string? activeName;
        long rev;
        lock (StateLock)
        {
            dir = _activeDirectory;
            activeName = _activeFileName;
            rev = _revision;
        }

        if (string.IsNullOrWhiteSpace(dir) || !Directory.Exists(dir))
        {
            return JsonSerializer.Serialize(new
            {
                type = "open-virtual-folder",
                revision = rev,
                directory = (string?)null,
                activeName = (string?)null,
                files = Array.Empty<object>(),
                textures = Array.Empty<object>()
            });
        }

        var dirInfo = new DirectoryInfo(dir);
        var fbxFiles = dirInfo
            .EnumerateFiles("*.fbx", SearchOption.TopDirectoryOnly)
            .OrderBy(f => f.Name, StringComparer.OrdinalIgnoreCase)
            .Select(f => new
            {
                name = f.Name,
                path = f.Name,
                size = f.Length,
                url = "/api/file?name=" + Uri.EscapeDataString(f.Name) + "&rev=" + rev
            })
            .ToList();

        var textures = dirInfo
            .EnumerateFiles("*.*", SearchOption.TopDirectoryOnly)
            .Where(f => TextureExts.Contains(f.Extension.ToLowerInvariant()))
            .Select(f => new
            {
                name = f.Name,
                url = "/api/file?name=" + Uri.EscapeDataString(f.Name) + "&rev=" + rev
            })
            .ToList();

        return JsonSerializer.Serialize(new
        {
            type = "open-virtual-folder",
            revision = rev,
            directory = dir,
            activeName,
            files = fbxFiles,
            textures
        });
    }

    private static async Task WriteTextAsync(HttpListenerResponse resp, int status, string contentType, string text)
    {
        byte[] bytes = Encoding.UTF8.GetBytes(text);
        resp.StatusCode = status;
        resp.ContentType = contentType;
        resp.ContentLength64 = bytes.Length;
        await resp.OutputStream.WriteAsync(bytes);
        resp.Close();
    }

    private static string GetMimeType(string filePath)
    {
        return Path.GetExtension(filePath).ToLowerInvariant() switch
        {
            ".html" => "text/html; charset=utf-8",
            ".css" => "text/css; charset=utf-8",
            ".js" => "application/javascript; charset=utf-8",
            ".json" => "application/json; charset=utf-8",
            ".png" => "image/png",
            ".jpg" or ".jpeg" => "image/jpeg",
            ".webp" => "image/webp",
            ".tga" or ".bmp" => "application/octet-stream",
            _ => "application/octet-stream"
        };
    }
}
