// Source-only installer: builds the co-op executable from the player's own Recomp files.
// Compiler avec construire.ps1 (csc du .NET Framework, présent sur tout Windows 10/11 ; C# 5).
using System;
using System.Collections.Generic;
using System.Diagnostics;
using System.Drawing;
using System.Drawing.Drawing2D;
using System.IO;
using System.IO.Compression;
using System.Net;
using System.Reflection;
using System.Security.Cryptography;
using System.Text;
using System.Threading;
using System.Windows.Forms;
using System.Web.Script.Serialization;

static class Setup
{
    public const string ModExe = "AgeOfCalamityRecomp-coop.exe";
    public const string LauncherExe = "AoC-Coop-Launcher.exe";
    public const string BaseExe = "AgeOfCalamityRecomp.exe";
    public const string Shortcut = "AoC Coop.lnk";
    public const string RuleName = "AoC Coop";
    public const string VersionFile = "coop-version.txt";   // version installée, à côté de l'exe du mod
    const string BuildId = "C3CF52BF2B05D731";   // jeu 1.3.0 : début de l'identifiant dans exefs\main (octet 0x40)

    [STAThread]
    static int Main(string[] args)
    {
        Application.EnableVisualStyles();
        Application.SetCompatibleTextRenderingDefault(false);
        if (args.Length == 2 && args[0] == "--test-launch-logic")
        {
            bool ok = CoopLauncher.IsNewer("1.0.1", "v1.0.2", "") &&
                !CoopLauncher.IsNewer("1.0.1", "v1.0.2", "v1.0.2") &&
                CoopLauncher.IsNewer("1.0.1", "v1.0.3", "v1.0.2") &&
                CoopLauncher.IsNewer("1.0.2", "v1.0.3", "") &&
                !CoopLauncher.IsNewer("1.0.2", "v1.0.3", "v1.0.3") &&
                !CoopLauncher.IsNewer("1.0.3", "v1.0.3", "") &&
                CoopLauncher.IsNewer("1.0.3", "v1.0.35", "") &&
                CoopLauncher.IsNewer("1.0.35", "v1.0.4", "") &&
                CoopLauncher.IsNewer("1.0.4", "v1.0.5", "") &&
                CoopLauncher.IsNewer("1.0.5", "v1.0.6", "") &&
                !CoopLauncher.IsNewer("1.0.6", "v1.0.6", "") &&
                !CoopLauncher.IsNewer("1.0.5", "v1.0.6", "v1.0.6") &&
                !CoopLauncher.IsNewer("1.0.5", "v1.0.5", "") &&
                !CoopLauncher.IsNewer("1.0.4", "v1.0.5", "v1.0.5") &&
                !CoopLauncher.IsNewer("1.0.35", "v1.0.3", "") &&
                !CoopLauncher.IsNewer("1.0.35", "v1.0.35", "") &&
                !CoopLauncher.IsNewer("1.0.3", "v1.0.35", "v1.0.35") &&
                !CoopLauncher.IsNewer("1.0.2", "v1.0.2", "") &&
                CoopLauncher.IsNewer("2026.12.09-0846", "v1.0.2", "");
            File.WriteAllText(args[1], ok ? "PASS" : "FAIL"); return ok ? 0 : 1;
        }
        if (args.Length == 2 && args[0] == "--test-update-parser")
        {
            try
            {
                string json = "{\"tag_name\":\"v1.1\",\"assets\":[{\"name\":\"AoC-Coop-Setup.exe\",\"browser_download_url\":\"https://github.com/Furancio/AgeOfCalamityRecomp-Coop/releases/download/v1.1/AoC-Coop-Setup.exe\",\"digest\":\"sha256:" + new string('a', 64) + "\",\"size\":10}]}";
                UpdateRelease item = UpdateRelease.Parse(json);
                if (item == null || item.Tag != "v1.1" || item.Size != 10) throw new Exception("Valid release rejected");
                bool rejected = false;
                try { UpdateRelease.Parse(json.Replace("https://github.com/", "https://example.com/")); } catch { rejected = true; }
                if (!rejected) throw new Exception("Invalid URL accepted");
                rejected = false;
                try { UpdateRelease.Parse(json.Replace("sha256:", "bad:")); } catch { rejected = true; }
                if (!rejected) throw new Exception("Invalid digest accepted");
                File.WriteAllText(args[1], "PASS"); return 0;
            }
            catch (Exception e) { File.WriteAllText(args[1], e.ToString()); return 1; }
        }
        // Essais automatiques : --test <dossier> installe sans raccourci ni pare-feu ; --image <fichier> dessine la fenêtre.
        if (args.Length == 2 && args[0] == "--test")
        {
            try
            {
                string d = Resolve(args[1]);
                if (d == null) throw new Exception("Folder rejected: " + Why(args[1]));
                Install(d, true, delegate(string s) { Console.WriteLine(s); });
                return 0;
            }
            catch (Exception e) { Console.WriteLine("ERROR: " + e.Message); return 1; }
        }
        if (args.Length == 2 && args[0] == "--detect")
        {
            string found = FindGame();
            File.WriteAllText(args[1], found ?? "");
            return found == null ? 1 : 0;
        }
        // Captures for checking the look: --update-image <png> (question), --update-progress-image <png>, --progress-image <png>
        if (args.Length == 2 && (args[0] == "--update-image" || args[0] == "--update-progress-image"))
        {
            using (UpdateWindow d = new UpdateWindow("v1.1"))
            {
                if (args[0] == "--update-progress-image") { d.ShowProgress(true); d.Report(0.47, "Building game code  (8 / 17)"); d.Bar.Snap(); }
                Capture(d, args[1]);
            }
            return 0;
        }
        if (args.Length == 2 && args[0] == "--launch") return CoopLauncher.Run(args[1]);
        bool playAfterUpdate = args.Length == 2 && args[0] == "--auto-update-play";
        string autoGame = args.Length == 2 && (args[0] == "--auto-update" || playAfterUpdate) ? args[1] : null;
        if (autoGame != null) return UpdateFlow.Install(autoGame, playAfterUpdate);   // the small window, not this one
        SetupForm f = new SetupForm(null, false);
        if (args.Length == 2 && (args[0] == "--image" || args[0] == "--progress-image"))
        {
            if (args[0] == "--progress-image") f.Demo(0.58, "Building game code  (11 / 17)", false);
            Capture(f, args[1]);
            return 0;
        }
        Application.Run(f);
        return 0;
    }

    static void Capture(Form f, string file)
    {
        f.Show();
        for (int i = 0; i < 40; i++) { Application.DoEvents(); Thread.Sleep(20); }
        using (Bitmap b = new Bitmap(f.Width, f.Height))
        {
            f.DrawToBitmap(b, new Rectangle(0, 0, f.Width, f.Height));
            b.Save(file);
        }
    }

    // Pourquoi ce dossier ne convient pas, ou null s'il convient.
    public static string Why(string dir)
    {
        try
        {
            if (string.IsNullOrEmpty(dir) || !Directory.Exists(dir)) return "This folder does not exist.";
            if (!File.Exists(Path.Combine(dir, BaseExe)))
            {
                // dossier du recomp lui-même : donner la raison du dossier du jeu qu'il contient
                string inner = Path.Combine(dir, "dist\\AgeOfCalamityRecomp");
                // jamais null ici : ce dossier-ci ne doit pas être accepté
                string reason = File.Exists(Path.Combine(inner, BaseExe)) ? Why(inner) : null;
                return reason ?? BaseExe + " was not found in this folder.";
            }
            string main = Path.Combine(dir, "exefs\\main");
            if (!File.Exists(main)) return "The game installation is incomplete (exefs\\main is missing).";
            byte[] id = new byte[8];
            using (FileStream s = File.OpenRead(main))
            {
                s.Position = 0x40;
                if (s.Read(id, 0, 8) != 8) return "Cannot read exefs\\main.";
            }
            string found = BitConverter.ToString(id).Replace("-", "");
            if (found != BuildId) return "Unsupported game version. Version 1.3.0 is required.";
            // le mod est compilé pour un recomp précis : <recomp>\VERSION, deux dossiers au-dessus de dist\AgeOfCalamityRecomp
            string version = Path.GetFullPath(Path.Combine(dir, "..\\..\\VERSION"));
            if (File.Exists(version) && File.ReadAllText(version).Trim() != "0.6.0")
                return "Recomp 0.6.0 is required (found: " + File.ReadAllText(version).Trim() + "). Please update it first.";
            return null;
        }
        catch (Exception e) { return e.Message; }
    }

    // Accepte aussi le dossier parent (celui qui contient dist\AgeOfCalamityRecomp).
    public static string Resolve(string dir)
    {
        if (string.IsNullOrEmpty(dir)) return null;
        dir = dir.Trim().Trim('"');
        string[] tries = { dir, Path.Combine(dir, "dist\\AgeOfCalamityRecomp"), Path.Combine(dir, "AgeOfCalamityRecomp") };
        foreach (string t in tries)
            if (Why(t) == null) return Path.GetFullPath(t).TrimEnd('\\');
        return null;
    }

    public static string FindGame()
    {
        List<string> tries = new List<string>();
        string standard = Resolve(Path.Combine(Environment.GetFolderPath(Environment.SpecialFolder.LocalApplicationData), "AgeOfCalamityRecomp"));
        if (standard != null) return standard;
        tries.Add(Path.Combine(Environment.GetFolderPath(Environment.SpecialFolder.ProgramFiles), "AgeOfCalamityRecomp"));
        tries.Add(Path.Combine(Environment.GetFolderPath(Environment.SpecialFolder.ProgramFilesX86), "AgeOfCalamityRecomp"));
        foreach (Process p in Process.GetProcesses())
            if (p.ProcessName.StartsWith("AgeOfCalamityRecomp", StringComparison.OrdinalIgnoreCase))
                try { tries.Add(Path.GetDirectoryName(p.MainModule.FileName)); } catch { }
        string[] places = {
            Environment.GetFolderPath(Environment.SpecialFolder.DesktopDirectory),
            Environment.GetFolderPath(Environment.SpecialFolder.CommonDesktopDirectory),
            Environment.GetFolderPath(Environment.SpecialFolder.Programs)
        };
        foreach (string place in places)
            try
            {
                foreach (string lnk in Directory.GetFiles(place, "*Calamity*.lnk", SearchOption.AllDirectories))
                {
                    dynamic shell = Activator.CreateInstance(Type.GetTypeFromProgID("WScript.Shell"));
                    dynamic link = shell.CreateShortcut(lnk);
                    string target = link.TargetPath;
                    if (!string.IsNullOrEmpty(target)) tries.Add(Path.GetDirectoryName(target));
                }
            }
            catch { }
        tries.Add(Path.Combine(Environment.GetFolderPath(Environment.SpecialFolder.LocalApplicationData), "AgeOfCalamityRecomp"));
        foreach (string t in tries)
        {
            string r = Resolve(t);
            if (r != null) return r;
        }
        foreach (DriveInfo d in DriveInfo.GetDrives())
        {
            if (d.DriveType != DriveType.Fixed || !d.IsReady) continue;
            string r = Search(d.RootDirectory.FullName, 3);
            if (r != null) return r;
        }
        return null;
    }

    static string Search(string dir, int depth)
    {
        try
        {
            foreach (string sub in Directory.GetDirectories(dir))
            {
                string name = Path.GetFileName(sub);
                if (name.Equals("Windows", StringComparison.OrdinalIgnoreCase) || name.StartsWith("$")) continue;
                if (name.IndexOf("Calamity", StringComparison.OrdinalIgnoreCase) >= 0)
                {
                    string r = Resolve(sub);
                    if (r != null) return r;
                }
                if (depth > 1)
                {
                    string r = Search(sub, depth - 1);
                    if (r != null) return r;
                }
            }
        }
        catch { }
        return null;
    }

    public static bool GameRunning()
    {
        foreach (Process p in Process.GetProcesses())
            if (p.ProcessName.StartsWith("AgeOfCalamityRecomp", StringComparison.OrdinalIgnoreCase) &&
                p.ProcessName.IndexOf("Setup", StringComparison.OrdinalIgnoreCase) < 0) return true;
        return false;
    }

    static string Resource(string name)
    {
        using (Stream s = Assembly.GetExecutingAssembly().GetManifestResourceStream(name))
        using (StreamReader r = new StreamReader(s)) return r.ReadToEnd().Trim();
    }

    public static string Version { get { return Resource("version.txt"); } }

    // null : mod absent ; "" : installé par une version qui ne notait pas son numéro.
    public static string InstalledVersion(string game)
    {
        if (!File.Exists(Path.Combine(game, ModExe))) return null;
        try { return File.ReadAllLines(Path.Combine(game, VersionFile))[0].Trim(); }
        catch { return ""; }
    }

    static void CopyFolder(string from, string to)
    {
        Directory.CreateDirectory(to);
        foreach (string f in Directory.GetFiles(from)) File.Copy(f, Path.Combine(to, Path.GetFileName(f)), true);
        foreach (string d in Directory.GetDirectories(from)) CopyFolder(d, Path.Combine(to, Path.GetFileName(d)));
    }

    static void ExtractSourcePackage(string directory)
    {
        using (Stream res = Assembly.GetExecutingAssembly().GetManifestResourceStream("source.zip"))
        using (ZipArchive archive = new ZipArchive(res, ZipArchiveMode.Read))
        {
            string root = Path.GetFullPath(directory).TrimEnd(Path.DirectorySeparatorChar) + Path.DirectorySeparatorChar;
            foreach (ZipArchiveEntry entry in archive.Entries)
            {
                string target = Path.GetFullPath(Path.Combine(directory, entry.FullName));
                if (!target.StartsWith(root, StringComparison.OrdinalIgnoreCase)) throw new Exception("Invalid source package path.");
                if (entry.FullName.EndsWith("/")) { Directory.CreateDirectory(target); continue; }
                Directory.CreateDirectory(Path.GetDirectoryName(target));
                using (Stream input = entry.Open())
                using (FileStream output = new FileStream(target, FileMode.CreateNew, FileAccess.Write)) input.CopyTo(output);
            }
        }
    }

    public static void Install(string game, bool backup, Action<string> say)
    {
        string recomp = Path.GetFullPath(Path.Combine(game, "..", ".."));
        string python = Path.Combine(recomp, "python", "python.exe");
        if (!File.Exists(python)) throw new Exception("Recomp's bundled Python was not found. Select a complete Recomp 0.6.0 installation.");
        string scratch = Path.Combine(Path.GetTempPath(), "AoCCoop-local-build-" + Guid.NewGuid().ToString("N"));
        Directory.CreateDirectory(scratch);
        try
        {
            say("Preparing the source-only build; your game files stay on this PC.");
            ExtractSourcePackage(scratch);
            string built = Path.Combine(scratch, "AgeOfCalamityRecomp-coop.exe");
            string script = Path.Combine(scratch, "tools", "build_local.py");
            ProcessStartInfo info = new ProcessStartInfo(python, "\"" + script + "\" --recomp-root \"" + recomp + "\" --output \"" + built + "\"");
            info.WorkingDirectory = scratch;
            info.UseShellExecute = false; info.CreateNoWindow = true;
            info.RedirectStandardOutput = true; info.RedirectStandardError = true;
            using (Process process = new Process())
            {
                process.StartInfo = info;
                process.OutputDataReceived += delegate(object sender, DataReceivedEventArgs e) { if (e.Data != null) say(e.Data); };
                process.ErrorDataReceived += delegate(object sender, DataReceivedEventArgs e) { if (e.Data != null) say(e.Data); };
                process.Start(); process.BeginOutputReadLine(); process.BeginErrorReadLine();
                process.WaitForExit();
                if (process.ExitCode != 0 || !File.Exists(built)) throw new Exception("Local build failed. Your existing installation was not changed.");
            }
            string hash;
            using (SHA256 sha = SHA256.Create())
            using (FileStream input = File.OpenRead(built)) hash = BitConverter.ToString(sha.ComputeHash(input)).Replace("-", "");
            string save = Path.Combine(game, "profile\\save");
            if (backup && Directory.Exists(save))
            {
                string to = Path.Combine(game, "coop-sauvegardes\\save-" + DateTime.Now.ToString("yyyy-MM-dd_HH-mm-ss"));
                CopyFolder(save, to); say("Save backed up to " + to);
            }
            string dst = Path.Combine(game, ModExe);
            string tempDst = dst + ".new-" + Guid.NewGuid().ToString("N");
            File.Copy(built, tempDst, false);
            try
            {
                if (File.Exists(dst))
                {
                    string prior = dst + ".previous-" + DateTime.Now.ToString("yyyyMMdd-HHmmss") + ".bak";
                    File.Replace(tempDst, dst, prior);
                    say("Previous co-op executable kept at " + prior);
                }
                else File.Move(tempDst, dst);
            }
            finally { if (File.Exists(tempDst)) File.Delete(tempDst); }
            File.WriteAllLines(Path.Combine(game, VersionFile), new string[] { Version, hash });
            InstallLauncher(game);
            say("Co-op built and installed locally (" + Version + ").");
        }
        finally { try { Directory.Delete(scratch, true); } catch { } }
    }

    public static void InstallLauncher(string game)
    {
        string target = Path.Combine(game, LauncherExe);
        string source = Application.ExecutablePath;
        if (!String.Equals(Path.GetFullPath(source), Path.GetFullPath(target), StringComparison.OrdinalIgnoreCase))
            File.Copy(source, target, true);
    }

    public static void MakeShortcut(string game)
    {
        dynamic shell = Activator.CreateInstance(Type.GetTypeFromProgID("WScript.Shell"));
        dynamic link = shell.CreateShortcut(Path.Combine(Environment.GetFolderPath(Environment.SpecialFolder.DesktopDirectory), Shortcut));
        link.TargetPath = Path.Combine(game, LauncherExe);
        link.Arguments = "--launch \"" + game + "\"";
        link.WorkingDirectory = game;
        link.Description = "Age of Calamity - Online Co-op";
        link.Save();
    }

    public static void StartGame(string game)
    {
        ProcessStartInfo info = new ProcessStartInfo(Path.Combine(game, ModExe));
        info.WorkingDirectory = game;
        Process.Start(info);
    }

    // Demande les droits administrateur (fenêtre Windows), seulement pour le pare-feu.
    public static bool Firewall(string game, bool allow)
    {
        string exe = Path.Combine(game, ModExe);
        string cmd = "netsh advfirewall firewall delete rule name=all program=\"" + exe + "\"";
        if (allow)
            cmd += " & netsh advfirewall firewall add rule name=\"" + RuleName + "\" dir=in action=allow protocol=udp profile=any program=\"" + exe + "\"";
        try
        {
            ProcessStartInfo i = new ProcessStartInfo("cmd.exe", "/c \"" + cmd + "\"");
            i.Verb = "runas";
            i.UseShellExecute = true;
            i.WindowStyle = ProcessWindowStyle.Hidden;
            using (Process p = Process.Start(i))
            {
                p.WaitForExit(30000);
                return p.HasExited && (p.ExitCode == 0 || !allow);
            }
        }
        catch { return false; }   // refusé
    }

    public static string CollectLogs(string game)
    {
        string logs = Path.Combine(game, "logs");
        string zip = Path.Combine(Environment.GetFolderPath(Environment.SpecialFolder.DesktopDirectory),
                                  "AoC-Coop-logs-" + DateTime.Now.ToString("yyyy-MM-dd_HH-mm") + ".zip");
        if (File.Exists(zip)) File.Delete(zip);
        int n = 0;
        using (ZipArchive a = ZipFile.Open(zip, ZipArchiveMode.Create))
            foreach (string name in new string[] { "game.log", "game.1.log", "game.2.log" })
            {
                string f = Path.Combine(logs, name);
                if (!File.Exists(f)) continue;
                using (FileStream i = new FileStream(f, FileMode.Open, FileAccess.Read, FileShare.ReadWrite))
                using (Stream o = a.CreateEntry(name, CompressionLevel.Optimal).Open()) i.CopyTo(o);
                n++;
            }
        if (n == 0) { File.Delete(zip); throw new Exception("No logs found. Run the co-op game first."); }
        return zip;
    }
}

sealed class TimedWebClient : WebClient
{
    protected override WebRequest GetWebRequest(Uri address)
    {
        WebRequest request = base.GetWebRequest(address);
        request.Timeout = 5000;
        return request;
    }
}

sealed class UpdateRelease
{
    public string Tag, Url, Digest;
    public long Size;
    static WebClient Client()
    {
        ServicePointManager.SecurityProtocol = SecurityProtocolType.Tls12;
        WebClient c = new TimedWebClient();
        c.Headers.Add("User-Agent", "AoC-Coop-Installer");
        c.Headers.Add("Accept", "application/vnd.github+json");
        return c;
    }
    public static UpdateRelease Latest()
    {
        string json;
        using (WebClient c = Client()) json = c.DownloadString("https://api.github.com/repos/Furancio/AgeOfCalamityRecomp-Coop/releases/latest");
        return Parse(json);
    }
    public static UpdateRelease Parse(string json)
    {
        JavaScriptSerializer serializer = new JavaScriptSerializer();
        Dictionary<string, object> data = serializer.Deserialize<Dictionary<string, object>>(json);
        string tag = data["tag_name"] as string;
        foreach (object item in (System.Collections.IEnumerable)data["assets"])
        {
            Dictionary<string, object> asset = (Dictionary<string, object>)item;
            if ((string)asset["name"] != "AoC-Coop-Setup.exe") continue;
            string url = asset["browser_download_url"] as string;
            string digest = asset.ContainsKey("digest") ? asset["digest"] as string : null;
            long size = Convert.ToInt64(asset["size"]);
            if (tag == null || !System.Text.RegularExpressions.Regex.IsMatch(tag, @"^v?\d+(\.\d+){1,3}$", System.Text.RegularExpressions.RegexOptions.IgnoreCase) ||
                url == null || !url.StartsWith("https://github.com/Furancio/AgeOfCalamityRecomp-Coop/releases/download/", StringComparison.OrdinalIgnoreCase) ||
                digest == null || !System.Text.RegularExpressions.Regex.IsMatch(digest, "^sha256:[0-9a-fA-F]{64}$") || size <= 0 || size > 100 * 1024 * 1024)
                throw new Exception("Release metadata is invalid or missing a SHA-256 digest.");
            return new UpdateRelease { Tag = tag, Url = url, Digest = digest.Substring(7), Size = size };
        }
        return null;
    }
    public void Download(string path) { Download(path, null); }
    public void Download(string path, Action<double> progress)
    {
        ServicePointManager.SecurityProtocol = SecurityProtocolType.Tls12;
        HttpWebRequest request = (HttpWebRequest)WebRequest.Create(Url);
        request.UserAgent = "AoC-Coop-Installer"; request.Timeout = 15000; request.ReadWriteTimeout = 30000;
        using (WebResponse response = request.GetResponse())
        using (Stream input = response.GetResponseStream())
        using (FileStream output = new FileStream(path, FileMode.Create, FileAccess.Write))
        {
            byte[] buffer = new byte[64 * 1024];
            long done = 0;
            int n;
            while ((n = input.Read(buffer, 0, buffer.Length)) > 0)
            {
                output.Write(buffer, 0, n); done += n;
                if (done > Size) throw new Exception("Downloaded update is larger than the release says.");
                if (progress != null) progress(Size > 0 ? (double)done / Size : 0);
            }
        }
        if (new FileInfo(path).Length != Size) throw new Exception("Downloaded update size does not match the release.");
        using (SHA256 h = SHA256.Create())
        using (FileStream f = File.OpenRead(path))
            if (!String.Equals(BitConverter.ToString(h.ComputeHash(f)).Replace("-", ""), Digest, StringComparison.OrdinalIgnoreCase))
                throw new Exception("Downloaded update failed its SHA-256 check.");
    }
}

static class CoopLauncher
{
    public static string SkipFile { get { return Path.Combine(Environment.GetFolderPath(Environment.SpecialFolder.LocalApplicationData), "AoC-Coop", "skipped-update.txt"); } }

    public static bool TryVersion(string text, out Version result)
    {
        result = null;
        string normalized = (text ?? "").TrimStart('v', 'V');
        // The published name 1.0.35 denotes the interim 1.0.3.5 fix, before 1.0.4.
        if (normalized == "1.0.35") normalized = "1.0.3.5";
        Version parsed;
        if (!Version.TryParse(normalized, out parsed)) return false;
        result = new Version(parsed.Major, parsed.Minor, Math.Max(parsed.Build, 0), Math.Max(parsed.Revision, 0));
        return true;
    }

    public static bool IsNewer(string installed, string release, string skipped)
    {
        if (String.Equals(release, skipped, StringComparison.Ordinal)) return false;
        Version have, latest;
        if (!TryVersion(release, out latest)) return false;
        return !TryVersion(installed, out have) || latest > have;
    }

    public static int Run(string directory)
    {
        try
        {
            string game = Path.GetFullPath(directory);
            if (!File.Exists(Path.Combine(game, Setup.BaseExe)) || !File.Exists(Path.Combine(game, Setup.ModExe)))
            {
                MessageBox.Show("The co-op game was not found or is incompatible. Run the co-op installer first.", "AoC Co-op", MessageBoxButtons.OK, MessageBoxIcon.Warning);
                return 1;
            }
            UpdateRelease release = null;
            try
            {
                release = UpdateRelease.Latest();
                string skipped = File.Exists(SkipFile) ? File.ReadAllText(SkipFile).Trim() : "";
                if (release != null && !IsNewer(Setup.InstalledVersion(game), release.Tag, skipped)) release = null;
            }
            catch { release = null; } // Offline or no compatible release: start the game normally.
            if (release != null && UpdateFlow.FromLauncher(release, game) == 0) return 0;   // the new installer starts the game
            Setup.StartGame(game);
            return 0;
        }
        catch (Exception e) { MessageBox.Show("Could not launch co-op: " + e.Message, "AoC Co-op", MessageBoxButtons.OK, MessageBoxIcon.Error); return 1; }
    }
}

// ---------------------------------------------------------------------------------------------------------------------
// Interface : thème, contrôles dessinés à la main (boutons arrondis, interrupteurs, barre de progression), fenêtres.
// ---------------------------------------------------------------------------------------------------------------------
static class Theme
{
    public static readonly Color Gold = Color.FromArgb(232, 178, 88), GoldLight = Color.FromArgb(250, 214, 140), GoldDark = Color.FromArgb(196, 132, 48);
    public static readonly Color Ink = Color.FromArgb(8, 18, 33), Panel = Color.FromArgb(12, 26, 46), Card = Color.FromArgb(19, 38, 64);
    public static readonly Color CardHover = Color.FromArgb(27, 52, 85), Line = Color.FromArgb(44, 70, 102), Text = Color.FromArgb(234, 241, 248);
    public static readonly Color Muted = Color.FromArgb(150, 172, 195), Good = Color.FromArgb(110, 222, 170), Bad = Color.FromArgb(255, 140, 120);
    public static Font Ui(float size, FontStyle style) { return new Font("Segoe UI", size, style); }
    public static Font Title(float size) { return new Font("Georgia", size, FontStyle.Bold); }
    public static GraphicsPath Round(RectangleF r, float radius)
    {
        GraphicsPath p = new GraphicsPath();
        float d = Math.Min(radius * 2, Math.Min(r.Width, r.Height));
        if (d <= 0) { p.AddRectangle(r); return p; }
        p.AddArc(r.X, r.Y, d, d, 180, 90); p.AddArc(r.Right - d, r.Y, d, d, 270, 90);
        p.AddArc(r.Right - d, r.Bottom - d, d, d, 0, 90); p.AddArc(r.X, r.Bottom - d, d, d, 90, 90);
        p.CloseFigure(); return p;
    }
    [System.Runtime.InteropServices.DllImport("dwmapi.dll")]
    static extern int DwmSetWindowAttribute(IntPtr hwnd, int attribute, ref int value, int size);
    public static void DarkTitle(Form f)
    {
        try { int on = 1; if (DwmSetWindowAttribute(f.Handle, 20, ref on, 4) != 0) DwmSetWindowAttribute(f.Handle, 19, ref on, 4); }
        catch { /* older Windows: default title bar */ }
    }
    public static void Smooth(Graphics g) { g.SmoothingMode = SmoothingMode.AntiAlias; g.TextRenderingHint = System.Drawing.Text.TextRenderingHint.ClearTypeGridFit; }
}

// Bouton arrondi : doré (principal), bordé (secondaire) ou simple lien.
class FlatButton : Control
{
    public enum Kind { Primary, Secondary, Link }
    public Kind Style = Kind.Secondary;
    bool hover, down;
    public FlatButton()
    {
        SetStyle(ControlStyles.AllPaintingInWmPaint | ControlStyles.OptimizedDoubleBuffer | ControlStyles.UserPaint | ControlStyles.ResizeRedraw, true);
        Cursor = Cursors.Hand; Font = Theme.Ui(9.5f, FontStyle.Bold);
    }
    protected override void OnMouseEnter(EventArgs e) { hover = true; Invalidate(); base.OnMouseEnter(e); }
    protected override void OnMouseLeave(EventArgs e) { hover = down = false; Invalidate(); base.OnMouseLeave(e); }
    protected override void OnMouseDown(MouseEventArgs e) { down = true; Invalidate(); base.OnMouseDown(e); }
    protected override void OnMouseUp(MouseEventArgs e) { down = false; Invalidate(); base.OnMouseUp(e); }
    protected override void OnEnabledChanged(EventArgs e) { Cursor = Enabled ? Cursors.Hand : Cursors.Default; Invalidate(); base.OnEnabledChanged(e); }
    protected override void OnTextChanged(EventArgs e) { Invalidate(); base.OnTextChanged(e); }
    protected override void OnPaint(PaintEventArgs e)
    {
        Graphics g = e.Graphics; Theme.Smooth(g);
        using (SolidBrush back = new SolidBrush(BackColor)) g.FillRectangle(back, ClientRectangle);
        RectangleF r = new RectangleF(0.5f, 0.5f, Width - 1.5f, Height - 1.5f);
        Color text;
        if (Style == Kind.Link)
            text = !Enabled ? Theme.Line : hover ? Theme.GoldLight : Theme.Muted;
        else using (GraphicsPath path = Theme.Round(r, Height / 2f))
        {
            if (Style == Kind.Primary)
            {
                Color a = !Enabled ? Color.FromArgb(70, 82, 98) : down ? Theme.GoldDark : hover ? Theme.GoldLight : Theme.Gold;
                Color b = !Enabled ? Color.FromArgb(58, 68, 82) : Theme.GoldDark;
                using (LinearGradientBrush br = new LinearGradientBrush(new RectangleF(0, 0, Width, Height), a, b, 90f)) g.FillPath(br, path);
                text = Enabled ? Theme.Ink : Color.FromArgb(150, 160, 172);
            }
            else
            {
                using (SolidBrush br = new SolidBrush(hover && Enabled && !down ? Theme.CardHover : Theme.Card)) g.FillPath(br, path);
                using (Pen pen = new Pen(hover && Enabled ? Theme.Gold : Theme.Line, 1.2f)) g.DrawPath(pen, path);
                text = Enabled ? Theme.Text : Theme.Line;
            }
        }
        TextRenderer.DrawText(g, Text, Font, ClientRectangle, text, TextFormatFlags.HorizontalCenter | TextFormatFlags.VerticalCenter);
    }
}

// Interrupteur avec son texte.
class Toggle : Control
{
    bool on = true, hover;
    public bool Checked { get { return on; } set { if (on != value) { on = value; Invalidate(); } } }
    public Toggle()
    {
        SetStyle(ControlStyles.AllPaintingInWmPaint | ControlStyles.OptimizedDoubleBuffer | ControlStyles.UserPaint | ControlStyles.ResizeRedraw, true);
        Cursor = Cursors.Hand; Font = Theme.Ui(9.5f, FontStyle.Regular);
    }
    protected override void OnClick(EventArgs e) { if (Enabled) Checked = !Checked; base.OnClick(e); }
    protected override void OnMouseEnter(EventArgs e) { hover = true; Invalidate(); base.OnMouseEnter(e); }
    protected override void OnMouseLeave(EventArgs e) { hover = false; Invalidate(); base.OnMouseLeave(e); }
    protected override void OnEnabledChanged(EventArgs e) { Invalidate(); base.OnEnabledChanged(e); }
    protected override void OnPaint(PaintEventArgs e)
    {
        Graphics g = e.Graphics; Theme.Smooth(g);
        using (SolidBrush back = new SolidBrush(BackColor)) g.FillRectangle(back, ClientRectangle);
        float h = Math.Min(Height - 6, 20), w = h * 1.8f, y = (Height - h) / 2f;
        RectangleF track = new RectangleF(1, y, w, h);
        using (GraphicsPath p = Theme.Round(track, h / 2))
        {
            using (SolidBrush b = new SolidBrush(on ? (Enabled ? Theme.Gold : Color.FromArgb(150, 116, 66)) : Theme.Ink)) g.FillPath(b, p);
            using (Pen pen = new Pen(on ? Theme.GoldDark : hover ? Theme.Gold : Theme.Line, 1.2f)) g.DrawPath(pen, p);
        }
        float k = h - 6, x = on ? track.Right - k - 3 : track.X + 3;
        using (SolidBrush b = new SolidBrush(on ? Theme.Ink : Theme.Muted)) g.FillEllipse(b, x, y + 3, k, k);
        Rectangle text = new Rectangle((int)(w + 12), 0, Width - (int)(w + 12), Height);
        TextRenderer.DrawText(g, Text, Font, text, Enabled ? Theme.Text : Theme.Muted, TextFormatFlags.VerticalCenter | TextFormatFlags.Left);
    }
}

// Barre de progression arrondie, dorée, avec un reflet qui défile pendant le travail.
class ProgressLine : Control
{
    double target, shown;
    float shine;
    bool working, failed;
    System.Windows.Forms.Timer timer = new System.Windows.Forms.Timer();
    public ProgressLine()
    {
        SetStyle(ControlStyles.AllPaintingInWmPaint | ControlStyles.OptimizedDoubleBuffer | ControlStyles.UserPaint | ControlStyles.ResizeRedraw, true);
        timer.Interval = 16;
        timer.Tick += delegate {
            shown += (target - shown) * 0.12; if (Math.Abs(target - shown) < 0.0005) shown = target;
            shine = (shine + 0.012f) % 1.4f; Invalidate();
            if (!working && shown == target) timer.Stop();
        };
    }
    public double Value { get { return target; } set { target = Math.Max(0, Math.Min(1, value)); timer.Start(); } }
    public bool Working { get { return working; } set { working = value; timer.Start(); } }
    public bool Failed { get { return failed; } set { failed = value; Invalidate(); } }
    public void Reset() { target = shown = 0; failed = false; Invalidate(); }
    public void Snap() { shown = target; Invalidate(); }   // pour les captures d'écran
    protected override void Dispose(bool disposing) { if (disposing) timer.Dispose(); base.Dispose(disposing); }
    protected override void OnPaint(PaintEventArgs e)
    {
        Graphics g = e.Graphics; Theme.Smooth(g);
        using (SolidBrush back = new SolidBrush(BackColor)) g.FillRectangle(back, ClientRectangle);
        RectangleF r = new RectangleF(0.5f, 0.5f, Width - 1.5f, Height - 1.5f);
        using (GraphicsPath p = Theme.Round(r, r.Height / 2))
        {
            using (SolidBrush b = new SolidBrush(Theme.Ink)) g.FillPath(b, p);
            using (Pen pen = new Pen(Theme.Line, 1f)) g.DrawPath(pen, p);
        }
        float w = (float)(r.Width * shown);
        if (w < 1) return;
        RectangleF fill = new RectangleF(r.X, r.Y, Math.Max(w, r.Height), r.Height);
        using (GraphicsPath p = Theme.Round(fill, r.Height / 2))
        {
            Color a = failed ? Theme.Bad : Theme.GoldLight, b = failed ? Color.FromArgb(200, 90, 80) : Theme.GoldDark;
            using (LinearGradientBrush br = new LinearGradientBrush(new RectangleF(0, 0, Width, Height), a, b, 0f)) g.FillPath(br, p);
            if (working && !failed)
            {
                g.SetClip(p);
                float bw = Math.Max(40, fill.Width * 0.25f), sx = fill.X - bw + shine * (fill.Width + bw);
                RectangleF band = new RectangleF(sx, fill.Y, bw, fill.Height);
                using (LinearGradientBrush s = new LinearGradientBrush(band, Color.Transparent, Color.Transparent, 0f))
                {
                    ColorBlend cb = new ColorBlend();
                    cb.Colors = new Color[] { Color.FromArgb(0, 255, 255, 255), Color.FromArgb(120, 255, 255, 255), Color.FromArgb(0, 255, 255, 255) };
                    cb.Positions = new float[] { 0f, 0.5f, 1f };
                    s.InterpolationColors = cb;
                    g.FillRectangle(s, band);
                }
                g.ResetClip();
            }
        }
    }
}

// Suivi de la compilation locale (lignes « [build] … » de tools/build_local.py) : avancement 0..1 et étape lisible.
sealed class BuildProgress
{
    int generated, clang;
    const int Generated = 17;     // fichiers C du jeu retouchés et recompilés
    public double Value;
    public string Step = "Preparing...";
    public bool Feed(string line)
    {
        if (line == null) return false;
        string l = line.Trim();
        double before = Value; string was = Step;
        if (l.StartsWith("Preparing the source-only build")) { Value = Math.Max(Value, 0.03); Step = "Preparing the build..."; }
        else if (l.StartsWith("[build]"))
        {
            if (l.Contains("Built:")) { Value = Math.Max(Value, 0.9); Step = "Installing..."; }
            else
            {
                if (l.Contains("Verified")) Step = "Checking your Recomp files...";
                else if (l.Contains("Compiling main_")) { generated++; Step = "Building game code  (" + Math.Min(generated, Generated) + " / " + Generated + ")"; }
                else if (l.EndsWith("clang.exe")) clang++;
                int extra = Math.Max(0, clang - generated);   // le module coop (5 fichiers) puis l'édition de liens
                if (generated >= Generated && extra > 0) Step = extra >= 6 ? "Linking the executable..." : "Building the co-op module...";
                double part = 0.06 + 0.66 * Math.Min(1.0, generated / (double)Generated) + 0.18 * Math.Min(1.0, extra / 6.0);
                Value = Math.Max(Value, Math.Min(0.89, part));
            }
        }
        else if (l.StartsWith("Save backed up")) { Value = Math.Max(Value, 0.93); Step = "Save backed up"; }
        else if (l.StartsWith("Previous co-op executable")) Value = Math.Max(Value, 0.96);
        else if (l.StartsWith("Co-op built and installed")) { Value = Math.Max(Value, 0.98); Step = "Finishing..."; }
        else if (l.StartsWith("Done.")) { Value = 1; Step = "Ready to play!"; }
        return Value != before || Step != was;
    }
}

// Partie droite de la grande fenêtre : dégradé, losanges dorés, titre, version.
class HeroPanel : Control
{
    public string Version = "";
    public Image Art;
    public HeroPanel() { SetStyle(ControlStyles.AllPaintingInWmPaint | ControlStyles.OptimizedDoubleBuffer | ControlStyles.UserPaint | ControlStyles.ResizeRedraw, true); }
    protected override void OnPaint(PaintEventArgs e)
    {
        Graphics g = e.Graphics; Theme.Smooth(g);
        Rectangle all = ClientRectangle;
        if (Art != null)
        {
            g.DrawImage(Art, all);
            using (SolidBrush veil = new SolidBrush(Color.FromArgb(120, Theme.Ink))) g.FillRectangle(veil, all);
        }
        else
            using (LinearGradientBrush b = new LinearGradientBrush(all, Color.FromArgb(24, 52, 88), Theme.Ink, 65f)) g.FillRectangle(b, all);
        using (Pen edge = new Pen(Color.FromArgb(90, Theme.Gold), 1f)) g.DrawLine(edge, 0, 0, 0, Height);
        float cx = Width / 2f, cy = Height * 0.42f;
        for (int i = 0; i < 4; i++)
        {
            float s = 78 + i * 44;
            PointF[] d = { new PointF(cx, cy - s), new PointF(cx + s, cy), new PointF(cx, cy + s), new PointF(cx - s, cy) };
            using (Pen p = new Pen(Color.FromArgb(80 - i * 18, Theme.Gold), 1.3f)) g.DrawPolygon(p, d);
        }
        using (Font big = Theme.Title(46f))
            TextRenderer.DrawText(g, "AOC", big, new Rectangle(0, (int)cy - 46, Width, 80), Theme.Gold, TextFormatFlags.HorizontalCenter | TextFormatFlags.VerticalCenter);
        using (Font f = Theme.Ui(9f, FontStyle.Bold))
            TextRenderer.DrawText(g, "O N L I N E    C O - O P", f, new Rectangle(0, (int)cy + 42, Width, 24), Theme.Text, TextFormatFlags.HorizontalCenter);
        using (Font f = Theme.Ui(9.5f, FontStyle.Italic))
            TextRenderer.DrawText(g, "Two players. One adventure.", f, new Rectangle(0, (int)cy + 72, Width, 24), Theme.Muted, TextFormatFlags.HorizontalCenter);
        if (Version.Length > 0)
        {
            string v = "VERSION  " + Version;
            using (Font f = Theme.Ui(8.5f, FontStyle.Bold))
            {
                Size sz = TextRenderer.MeasureText(v, f);
                RectangleF pill = new RectangleF(cx - sz.Width / 2f - 14, Height - 62, sz.Width + 28, 28);
                using (GraphicsPath p = Theme.Round(pill, 14))
                {
                    using (SolidBrush b = new SolidBrush(Color.FromArgb(170, Theme.Card))) g.FillPath(b, p);
                    using (Pen pen = new Pen(Theme.GoldDark, 1f)) g.DrawPath(pen, p);
                }
                TextRenderer.DrawText(g, v, f, Rectangle.Round(pill), Theme.Gold, TextFormatFlags.HorizontalCenter | TextFormatFlags.VerticalCenter);
            }
        }
    }
}

// Carte arrondie servant de fond à un groupe de contrôles.
class CardPanel : Panel
{
    public CardPanel()
    {
        SetStyle(ControlStyles.AllPaintingInWmPaint | ControlStyles.OptimizedDoubleBuffer | ControlStyles.UserPaint | ControlStyles.ResizeRedraw, true);
        BackColor = Theme.Card;
    }
    protected override void OnPaint(PaintEventArgs e)
    {
        Graphics g = e.Graphics; Theme.Smooth(g);
        using (SolidBrush outside = new SolidBrush(Theme.Panel)) g.FillRectangle(outside, ClientRectangle);
        using (GraphicsPath p = Theme.Round(new RectangleF(0.5f, 0.5f, Width - 1.5f, Height - 1.5f), 12))
        {
            using (SolidBrush b = new SolidBrush(Theme.Card)) g.FillPath(b, p);
            using (Pen pen = new Pen(Theme.Line, 1f)) g.DrawPath(pen, p);
        }
    }
}

// Petite fenêtre des mises à jour : la question (mettre à jour, plus tard, ignorer), puis la progression.
sealed class UpdateWindow : Form
{
    public Label Heading = new Label(), Info = new Label(), Step = new Label(), Percent = new Label();
    public ProgressLine Bar = new ProgressLine();
    public FlatButton UpdateNow = new FlatButton(), Later = new FlatButton(), Skip = new FlatButton(), CloseButton = new FlatButton();
    public UpdateWindow(string version)
    {
        Text = "AoC Co-op | Update"; Font = Theme.Ui(9f, FontStyle.Regular);
        AutoScaleDimensions = new SizeF(96, 96); AutoScaleMode = AutoScaleMode.Dpi;
        ClientSize = new Size(540, 250); FormBorderStyle = FormBorderStyle.FixedSingle; MaximizeBox = false; MinimizeBox = false;
        StartPosition = FormStartPosition.CenterScreen; BackColor = Theme.Panel; ShowIcon = false;
        HandleCreated += delegate { Theme.DarkTitle(this); };
        Panel rule = new Panel(); rule.SetBounds(0, 0, 540, 4); rule.BackColor = Theme.Gold; Controls.Add(rule);
        Label eyebrow = new Label { Text = "AGE OF CALAMITY  ·  ONLINE CO-OP", ForeColor = Theme.Gold, Font = Theme.Ui(8f, FontStyle.Bold), Location = new Point(30, 24), Size = new Size(480, 18) };
        Heading.SetBounds(28, 44, 480, 38); Heading.ForeColor = Theme.Text; Heading.Font = Theme.Title(17f); Heading.Text = "A new adventure awaits";
        Info.SetBounds(30, 88, 480, 44); Info.ForeColor = Theme.Muted; Info.Font = Theme.Ui(10f, FontStyle.Regular);
        Info.Text = "Co-op " + version + " is available. It downloads, builds and installs by itself, then the game starts.";
        Controls.Add(eyebrow); Controls.Add(Heading); Controls.Add(Info);
        Button(UpdateNow, "UPDATE NOW", 30, 176, 170, FlatButton.Kind.Primary);
        Button(Later, "NOT NOW", 210, 176, 140, FlatButton.Kind.Secondary);
        Button(Skip, "SKIP THIS VERSION", 360, 176, 150, FlatButton.Kind.Secondary);
        Step.SetBounds(30, 140, 380, 22); Step.ForeColor = Theme.Text; Step.Font = Theme.Ui(9.5f, FontStyle.Regular);
        Percent.SetBounds(410, 140, 100, 22); Percent.ForeColor = Theme.Gold; Percent.Font = Theme.Ui(9.5f, FontStyle.Bold);
        Percent.TextAlign = ContentAlignment.MiddleRight;
        Bar.SetBounds(30, 168, 480, 14); Bar.BackColor = Theme.Panel;
        Button(CloseButton, "CLOSE", 380, 196, 130, FlatButton.Kind.Secondary);
        Controls.Add(Step); Controls.Add(Percent); Controls.Add(Bar);
        ShowProgress(false);
    }
    void Button(FlatButton b, string text, int x, int y, int w, FlatButton.Kind kind)
    {
        b.Text = text; b.Style = kind; b.SetBounds(x, y, w, 42); b.BackColor = Theme.Panel; Controls.Add(b);
    }
    // Passe de la question à la progression.
    public void ShowProgress(bool progress)
    {
        UpdateNow.Visible = Later.Visible = Skip.Visible = !progress;
        Step.Visible = Percent.Visible = Bar.Visible = progress;
        CloseButton.Visible = false;
        ClientSize = new Size(ClientSize.Width, LogicalToDeviceUnits(progress ? 208 : 250));
        if (progress) { Heading.Text = "Updating co-op"; Info.Text = "Please keep this window open. Your saves are not touched."; }
    }
    public void Report(double value, string step)
    {
        if (InvokeRequired) { BeginInvoke(new Action<double, string>(Report), value, step); return; }
        Bar.Value = value; Bar.Working = value < 1;
        if (step != null) Step.Text = step;
        Percent.Text = (int)Math.Round(value * 100) + " %";
    }
    public void Fail(string message)
    {
        if (InvokeRequired) { BeginInvoke(new Action<string>(Fail), message); return; }
        Bar.Working = false; Bar.Failed = true; Heading.Text = "Update failed";
        Step.Text = ""; Percent.Text = ""; Info.Text = message; Info.ForeColor = Theme.Bad;
        ClientSize = new Size(ClientSize.Width, LogicalToDeviceUnits(250));
        CloseButton.Visible = true;
    }
}

// Mise à jour depuis le lanceur : la question puis le téléchargement dans la petite fenêtre ; le nouvel installateur
// prend la suite dans une petite fenêtre identique (--auto-update-play), sans passer par la grande fenêtre.
static class UpdateFlow
{
    // Renvoie 0 si la mise à jour est partie (le jeu sera lancé par le nouvel installateur), -1 sinon.
    public static int FromLauncher(UpdateRelease release, string game)
    {
        int result = -1;
        using (UpdateWindow w = new UpdateWindow(release.Tag))
        {
            w.Later.Click += delegate { w.Close(); };
            w.Skip.Click += delegate {
                try { Directory.CreateDirectory(Path.GetDirectoryName(CoopLauncher.SkipFile)); File.WriteAllText(CoopLauncher.SkipFile, release.Tag); }
                catch { }
                w.Close();
            };
            w.CloseButton.Click += delegate { w.Close(); };
            w.UpdateNow.Click += delegate {
                if (Setup.GameRunning()) { MessageBox.Show(w, "Close the game before updating.", "AoC Co-op"); return; }
                w.ShowProgress(true); w.Report(0, "Downloading " + release.Tag + "...");
                Thread t = new Thread(delegate()
                {
                    try
                    {
                        string dir = Path.Combine(Path.GetTempPath(), "AoCCoop-update-" + Guid.NewGuid().ToString("N"));
                        Directory.CreateDirectory(dir);
                        string file = Path.Combine(dir, "AoC-Coop-Setup.exe");
                        release.Download(file, delegate(double part) { w.Report(0.12 * part, "Downloading " + release.Tag + "..."); });
                        w.Report(0.12, "Starting the update...");
                        Process.Start(new ProcessStartInfo(file, "--auto-update-play \"" + game + "\"") { UseShellExecute = true });
                        result = 0;
                        w.BeginInvoke(new Action(delegate { w.Close(); }));
                    }
                    catch (Exception e) { w.Fail("The update could not be downloaded: " + e.Message + " Close this window to play the installed version."); }
                });
                t.IsBackground = true; t.Start();
            };
            Application.Run(w);
        }
        return result;
    }

    // Dans le nouvel installateur : compilation et installation dans la petite fenêtre, puis lancement du jeu.
    public static int Install(string game, bool play)
    {
        int code = 1;
        using (UpdateWindow w = new UpdateWindow(Setup.Version))
        {
            w.ShowProgress(true);
            w.Report(0.12, "Preparing the build...");
            w.CloseButton.Click += delegate { w.Close(); };
            w.Shown += delegate {
                if (Setup.Resolve(game) == null) { w.Fail("No compatible Recomp installation was found in " + game + "."); return; }
                if (Setup.GameRunning()) { w.Fail("Close the game, then start the update again."); return; }
                BuildProgress progress = new BuildProgress();
                Thread t = new Thread(delegate()
                {
                    try
                    {
                        Setup.Install(game, true, delegate(string line) {
                            if (progress.Feed(line)) w.Report(0.12 + 0.88 * progress.Value, progress.Step);
                        });
                        string shortcutPath = Path.Combine(Environment.GetFolderPath(Environment.SpecialFolder.DesktopDirectory), Setup.Shortcut);
                        if (File.Exists(shortcutPath)) Setup.MakeShortcut(game);
                        w.Report(1, play ? "Done! Starting the game..." : "Done! Co-op " + Setup.Version + " is installed.");
                        code = 0;
                        Thread.Sleep(900);
                        w.BeginInvoke(new Action(delegate {
                            try { if (play) Setup.StartGame(game); }
                            catch (Exception e) { MessageBox.Show(w, "Could not launch the game: " + e.Message, "AoC Co-op"); }
                            w.Close();
                        }));
                    }
                    catch (Exception e) { w.Fail(e.Message); }
                });
                t.SetApartmentState(ApartmentState.STA); t.IsBackground = true; t.Start();
            };
            Application.Run(w);
        }
        return code;
    }
}

class SetupForm : Form
{
    TextBox folder = new TextBox(), report = new TextBox();
    Label state = new Label(), dot = new Label(), step = new Label(), percent = new Label(), how = new Label();
    Toggle backup = new Toggle(), shortcut = new Toggle(), firewall = new Toggle();
    FlatButton browse = new FlatButton(), install = new FlatButton(), play = new FlatButton(), remove = new FlatButton(), logs = new FlatButton(), details = new FlatButton();
    ProgressLine bar = new ProgressLine();
    BuildProgress progress;
    bool busy, detailsOpen;
    string autoGame;
    bool playAfterUpdate;
    string seen;   // dernier dossier examiné
    Panel content = new Panel();
    HeroPanel hero = new HeroPanel();
    const int W = 600;

    public SetupForm(string automaticGame, bool playAfter)
    {
        autoGame = automaticGame;
        playAfterUpdate = playAfter;
        Text = "Age of Calamity | Online Co-op";
        Font = Theme.Ui(9f, FontStyle.Regular);
        AutoScaleDimensions = new SizeF(96, 96);
        AutoScaleMode = AutoScaleMode.Dpi;
        ClientSize = new Size(1000, 660);
        FormBorderStyle = FormBorderStyle.FixedSingle;
        MaximizeBox = false;
        StartPosition = FormStartPosition.CenterScreen;
        BackColor = Theme.Panel;
        HandleCreated += delegate { Theme.DarkTitle(this); };

        hero.SetBounds(W, 0, 1000 - W, 660); hero.Version = Setup.Version;
        // Optional locally supplied artwork is never packaged in the public installer.
        string background = Path.Combine(Path.GetDirectoryName(Application.ExecutablePath), "background.jpg");
        if (File.Exists(background))
            try { using (Image img = Image.FromFile(background)) hero.Art = new Bitmap(img); } catch { /* Artwork is optional. */ }
        Controls.Add(hero);

        content.SetBounds(0, 0, W, 660); content.BackColor = Theme.Panel; Controls.Add(content);
        Label eyebrow = Add(content, new Label(), "AGE OF CALAMITY  ·  RECOMP", 40, 30, 500, 18);
        eyebrow.ForeColor = Theme.Gold; eyebrow.Font = Theme.Ui(8.5f, FontStyle.Bold);
        Label heading = Add(content, new Label(), "Adventure, together.", 37, 50, 520, 44);
        heading.ForeColor = Theme.Text; heading.Font = Theme.Title(22f);
        Label subtitle = Add(content, new Label(), "Builds the co-op mod on this PC from your own Recomp files.", 40, 96, 520, 20);
        subtitle.ForeColor = Theme.Muted;

        // 1. Emplacement du jeu
        CardPanel where = Card(40, 134, 520, 104, "GAME LOCATION");
        folder.SetBounds(18, 40, 370, 26); folder.BackColor = Theme.Ink; folder.ForeColor = Theme.Text; folder.Font = Theme.Ui(9.5f, FontStyle.Regular);
        folder.BorderStyle = BorderStyle.FixedSingle; folder.TextChanged += delegate { Check(); }; where.Controls.Add(folder);
        Btn(where, browse, "BROWSE", 398, 36, 104, 34, FlatButton.Kind.Secondary, Browse);
        dot.SetBounds(16, 74, 16, 22); dot.Text = "●"; dot.Font = Theme.Ui(9f, FontStyle.Bold); where.Controls.Add(dot);
        state.SetBounds(34, 74, 470, 22); state.ForeColor = Theme.Muted; where.Controls.Add(state);
        dot.BackColor = state.BackColor = Theme.Card;

        // 2. Options
        CardPanel opts = Card(40, 250, 520, 128, "OPTIONS");
        Opt(opts, backup, "Back up my save before installing (recommended)", 38);
        Opt(opts, shortcut, "Create an AoC Coop desktop shortcut", 66);
        Opt(opts, firewall, "Allow co-op through Windows Firewall (asks for admin rights)", 94);

        // 3. Actions et progression
        Btn(content, install, "INSTALL CO-OP", 40, 394, 250, 48, FlatButton.Kind.Primary, DoInstall);
        install.Font = Theme.Ui(10.5f, FontStyle.Bold);
        Btn(content, play, "PLAY", 300, 394, 125, 48, FlatButton.Kind.Secondary, DoPlay);
        Btn(content, remove, "UNINSTALL", 435, 394, 125, 48, FlatButton.Kind.Secondary, DoRemove);

        step.SetBounds(40, 458, 400, 22); step.ForeColor = Theme.Text; step.Font = Theme.Ui(9.5f, FontStyle.Regular); content.Controls.Add(step);
        percent.SetBounds(440, 458, 120, 22); percent.ForeColor = Theme.Gold; percent.Font = Theme.Ui(9.5f, FontStyle.Bold);
        percent.TextAlign = ContentAlignment.MiddleRight; content.Controls.Add(percent);
        bar.SetBounds(40, 484, 520, 14); bar.BackColor = Theme.Panel; content.Controls.Add(bar);
        Btn(content, details, "Show details", 36, 504, 100, 24, FlatButton.Kind.Link, ToggleDetails);
        details.Font = Theme.Ui(8.5f, FontStyle.Underline);

        report.SetBounds(40, 532, 520, 66); report.Multiline = true; report.ReadOnly = true; report.Visible = false;
        report.ScrollBars = ScrollBars.Vertical; report.BackColor = Theme.Ink; report.ForeColor = Color.FromArgb(200, 214, 228);
        report.Font = new Font("Consolas", 8.5f); report.BorderStyle = BorderStyle.FixedSingle; content.Controls.Add(report);

        // Aide, à la place des détails quand ceux-ci sont cachés
        Add(content, how, "Both players need game 1.3.0, Recomp 0.6.0 and the same co-op version. Launch co-op, open F1 > Coop, " +
            "connect through a VPN (the host shares their address), then the host starts a mission from the map.", 40, 538, 520, 52);
        how.ForeColor = Theme.Muted; how.Font = Theme.Ui(8.5f, FontStyle.Regular);
        Btn(content, logs, "EXPORT LOGS", 40, 608, 130, 32, FlatButton.Kind.Secondary, DoLogs);
        logs.Font = Theme.Ui(8.5f, FontStyle.Bold);
        SetProgress(0, "");
        Check();
        Shown += delegate {
            if (autoGame != null)
            {
                folder.Text = autoGame;
                shortcut.Checked = false; firewall.Checked = false; backup.Checked = true;
                if (Game == null) Say("ERROR: Cannot find a compatible Recomp installation.");
                else DoInstall();
            }
            else { Detect(); }
        };
    }

    // pour les captures : une installation en cours, à mi-chemin
    public void Demo(double value, string text, bool openDetails)
    {
        busy = true; Check(); folder.Text = folder.Text.Length == 0 ? "C:\\Users\\you\\AppData\\Local\\AgeOfCalamityRecomp\\dist\\AgeOfCalamityRecomp" : folder.Text;
        SetProgress(value, text); bar.Snap();
        if (openDetails) { ToggleDetails(); report.Text = "[build] Verified 22 source transformations.\r\n[build] Compiling main_0084.c\r\n[build] clang.exe\r\n"; }
    }

    static Label Add(Control parent, Label l, string text, int x, int y, int w, int h)
    {
        l.Text = text; l.SetBounds(x, y, w, h); l.BackColor = parent.BackColor; parent.Controls.Add(l); return l;
    }

    CardPanel Card(int x, int y, int w, int h, string title)
    {
        CardPanel c = new CardPanel(); c.SetBounds(x, y, w, h); content.Controls.Add(c);
        Label t = Add(c, new Label(), title, 18, 12, 300, 18);
        t.ForeColor = Theme.Gold; t.Font = Theme.Ui(8.5f, FontStyle.Bold);
        return c;
    }

    void Opt(Control parent, Toggle t, string text, int y)
    {
        t.Text = text; t.SetBounds(18, y, 490, 26); t.BackColor = Theme.Card; parent.Controls.Add(t);
    }

    void Btn(Control parent, FlatButton b, string text, int x, int y, int w, int h, FlatButton.Kind kind, Action click)
    {
        b.Text = text; b.Style = kind; b.SetBounds(x, y, w, h); b.BackColor = parent.BackColor;
        b.Click += delegate { if (b.Enabled) click(); }; parent.Controls.Add(b);
    }

    void ToggleDetails()
    {
        detailsOpen = !detailsOpen;
        report.Visible = detailsOpen;
        how.Visible = !detailsOpen;
        details.Text = detailsOpen ? "Hide details" : "Show details";
    }

    void SetProgress(double value, string text)
    {
        bar.Visible = step.Visible = percent.Visible = busy || value > 0;
        bar.Value = value;
        bar.Working = busy && value < 1;
        step.Text = text;
        percent.Text = busy || value > 0 ? (int)Math.Round(value * 100) + " %" : "";
    }

    void Say(string s)
    {
        if (InvokeRequired) { BeginInvoke(new Action<string>(Say), s); return; }
        report.AppendText(s + "\r\n");
        if (s.StartsWith("ERROR"))
        {
            bar.Failed = true; bar.Working = false; step.ForeColor = Theme.Bad; percent.Text = "";
            step.Text = s.Substring(s.IndexOf(':') + 1).Trim();
            return;
        }
        if (progress != null) { if (progress.Feed(s)) SetProgress(progress.Value, progress.Step); }
        else { step.Text = s; step.ForeColor = Theme.Text; }
    }

    string Game { get { return Setup.Resolve(folder.Text); } }

    void Check()
    {
        string g = Game;
        string version = g == null ? null : Setup.InstalledVersion(g);
        bool installed = version != null, current = version == Setup.Version;
        if (g != seen)
        {
            seen = g;
            // mise à jour : le raccourci et la règle de pare-feu existent déjà, pas de fenêtre administrateur
            shortcut.Checked = firewall.Checked = !installed;
        }
        install.Text = !installed ? "INSTALL CO-OP" : current ? "REINSTALL" : "UPDATE CO-OP";
        Color tint;
        if (folder.Text.Length == 0) { state.Text = "Searching for the game..."; tint = Theme.Muted; }
        else if (g == null) { state.Text = "Cannot use this folder: " + Setup.Why(folder.Text.Trim().Trim('"')); tint = Theme.Bad; }
        else
        {
            state.Text = !installed ? "Recomp found. Ready to build the co-op mod."
                : current ? "Co-op " + version + " is installed and up to date."
                : "Update available: installed " + (version.Length == 0 ? "an older version" : version) + ", this installer has " + Setup.Version + ".";
            tint = installed && !current ? Theme.Gold : Theme.Good;
        }
        state.ForeColor = tint == Theme.Muted ? Theme.Muted : Theme.Text; dot.ForeColor = tint;
        install.Enabled = g != null && !busy;
        play.Enabled = remove.Enabled = installed && !busy;
        logs.Enabled = g != null && !busy;
        browse.Enabled = folder.Enabled = !busy;
        backup.Enabled = shortcut.Enabled = firewall.Enabled = !busy;
    }

    void Detect()
    {
        state.Text = "Looking for the game...";
        Thread t = new Thread(delegate()
        {
            string found = null;
            try { found = Setup.FindGame(); } catch { }
            try { BeginInvoke(new Action(delegate { if (found != null && folder.Text.Length == 0) folder.Text = found; else Check(); CheckForUpdates(); })); } catch { }
        });
        t.SetApartmentState(ApartmentState.STA);
        t.IsBackground = true;
        t.Start();
    }

    static string SkipFile { get { return CoopLauncher.SkipFile; } }

    void CheckForUpdates()
    {
        Thread t = new Thread(delegate()
        {
            try
            {
                UpdateRelease release = UpdateRelease.Latest();
                string skipped = File.Exists(SkipFile) ? File.ReadAllText(SkipFile).Trim() : "";
                if (release == null || !CoopLauncher.IsNewer(Setup.Version, release.Tag, skipped)) return;
                BeginInvoke(new Action(delegate { OfferUpdate(release); }));
            }
            catch { /* Offline and missing releases leave the installer usable. */ }
        });
        t.IsBackground = true;
        t.Start();
    }

    // Cet installateur est plus ancien que la dernière version publiée : la petite fenêtre de mise à jour prend le relais.
    void OfferUpdate(UpdateRelease release)
    {
        string game = Game;
        string installed = game == null ? null : Setup.InstalledVersion(game);
        if (busy || game == null || (installed != null && !CoopLauncher.IsNewer(installed, release.Tag, ""))) return;
        Hide();
        if (UpdateFlow.FromLauncher(release, game) == 0) Close();
        else Show();
    }

    void Browse()
    {
        using (FolderBrowserDialog d = new FolderBrowserDialog())
        {
            d.Description = "Select the folder containing AgeOfCalamityRecomp.exe";
            if (Directory.Exists(folder.Text)) d.SelectedPath = folder.Text;
            if (d.ShowDialog(this) == DialogResult.OK) folder.Text = Setup.Resolve(d.SelectedPath) ?? d.SelectedPath;
        }
    }

    bool GameClosed()
    {
        while (Setup.GameRunning())
            if (MessageBox.Show(this, "Please close the game before continuing.", Text, MessageBoxButtons.RetryCancel, MessageBoxIcon.Warning) != DialogResult.Retry)
                return false;
        return true;
    }

    void DoInstall()
    {
        string g = Game;
        if (g == null || !GameClosed()) return;
        busy = true;
        Check();
        report.Clear();
        bar.Reset(); step.ForeColor = Theme.Text;
        progress = new BuildProgress();
        SetProgress(0.01, "Starting...");
        bool doBackup = backup.Checked, doShortcut = shortcut.Checked, doFirewall = firewall.Checked;
        Thread t = new Thread(delegate()
        {
            bool ok = false;
            try
            {
                Setup.Install(g, doBackup, Say);
                string shortcutPath = Path.Combine(Environment.GetFolderPath(Environment.SpecialFolder.DesktopDirectory), Setup.Shortcut);
                if (doShortcut || File.Exists(shortcutPath)) { Setup.MakeShortcut(g); Say("Desktop shortcut updated."); }
                if (doFirewall)
                    Say(Setup.Firewall(g, true) ? "Windows Firewall: co-op allowed."
                        : "Windows Firewall was not changed. Allow access when Windows asks.");
                Say("Done. Ready to play!");
                ok = true;
                if (playAfterUpdate) BeginInvoke(new Action(delegate {
                    try { Setup.StartGame(g); Close(); }
                    catch (Exception e) { Say("ERROR: Could not launch the game: " + e.Message); }
                }));
            }
            catch (UnauthorizedAccessException) { Say("ERROR: Windows denied access. Run the installer as administrator."); }
            catch (Exception e) { Say("ERROR: " + e.Message); }
            BeginInvoke(new Action(delegate {
                busy = false; progress = null;
                if (ok) { SetProgress(1, "Done. Co-op " + Setup.Version + " is ready to play!"); step.ForeColor = Theme.Good; }
                else bar.Working = false;
                Check();
            }));
        });
        t.SetApartmentState(ApartmentState.STA);
        t.Start();
    }

    void DoPlay()
    {
        string g = Game;
        if (g == null) return;
        ProcessStartInfo i = new ProcessStartInfo(Path.Combine(g, Setup.LauncherExe), "--launch \"" + g + "\"");
        i.WorkingDirectory = g;
        try { Process.Start(i); }
        catch (Exception e) { Say("ERROR: Could not launch the game: " + e.Message); }
    }

    void DoRemove()
    {
        string g = Game;
        if (g == null || !GameClosed()) return;
        if (MessageBox.Show(this, "Remove the co-op mod? Your game and saves will be kept.", Text,
                            MessageBoxButtons.YesNo, MessageBoxIcon.Question) != DialogResult.Yes) return;
        try
        {
            if (firewall.Checked) Setup.Firewall(g, false);
            File.Delete(Path.Combine(g, Setup.ModExe));
            File.Delete(Path.Combine(g, Setup.VersionFile));
            string l = Path.Combine(Environment.GetFolderPath(Environment.SpecialFolder.DesktopDirectory), Setup.Shortcut);
            if (File.Exists(l)) File.Delete(l);
            Say("Co-op mod removed.");
        }
        catch (Exception e) { Say("ERROR: " + e.Message); }
        Check();
    }

    void DoLogs()
    {
        try { Say("Logs saved to your desktop: " + Setup.CollectLogs(Game)); }
        catch (Exception e) { Say("ERROR: " + e.Message); }
    }
}
