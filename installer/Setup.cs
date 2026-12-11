// Source-only installer: builds the co-op executable from the player's own Recomp files.
// Compiler avec construire.ps1 (csc du .NET Framework, présent sur tout Windows 10/11 ; C# 5).
using System;
using System.Collections.Generic;
using System.Diagnostics;
using System.Drawing;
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
        if (args.Length == 2 && args[0] == "--update-image")
        {
            using (UpdateDialog d = new UpdateDialog("v1.1"))
            {
                d.Show(); Application.DoEvents();
                using (Bitmap b = new Bitmap(d.Width, d.Height)) { d.DrawToBitmap(b, new Rectangle(0, 0, d.Width, d.Height)); b.Save(args[1]); }
            }
            return 0;
        }
        if (args.Length == 2 && args[0] == "--launch") return CoopLauncher.Run(args[1]);
        bool playAfterUpdate = args.Length == 2 && args[0] == "--auto-update-play";
        string autoGame = args.Length == 2 && (args[0] == "--auto-update" || playAfterUpdate) ? args[1] : null;
        SetupForm f = new SetupForm(autoGame, playAfterUpdate);
        if (args.Length == 2 && args[0] == "--image")
        {
            f.Show();
            for (int i = 0; i < 50; i++) { Application.DoEvents(); Thread.Sleep(20); }
            using (Bitmap b = new Bitmap(f.Width, f.Height))
            {
                f.DrawToBitmap(b, new Rectangle(0, 0, f.Width, f.Height));
                b.Save(args[1]);
            }
            return 0;
        }
        Application.Run(f);
        return 0;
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
            if (File.Exists(version) && File.ReadAllText(version).Trim() != "0.5.13")
                return "Recomp 0.5.13 is required (found: " + File.ReadAllText(version).Trim() + "). Please update it first.";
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
        if (!File.Exists(python)) throw new Exception("Recomp's bundled Python was not found. Select a complete Recomp 0.5.13 installation.");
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
    public void Download(string path)
    {
        using (WebClient c = Client()) c.DownloadFile(Url, path);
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
            if (release != null)
            {
                using (UpdateDialog dialog = new UpdateDialog(release.Tag))
                {
                    DialogResult choice = dialog.ShowDialog();
                    if (choice == DialogResult.Ignore)
                    {
                        try { Directory.CreateDirectory(Path.GetDirectoryName(SkipFile)); File.WriteAllText(SkipFile, release.Tag); }
                        catch (Exception e) { MessageBox.Show("Could not save your skipped version: " + e.Message, "AoC Co-op"); }
                    }
                    else if (choice == DialogResult.Yes)
                    {
                        if (Setup.GameRunning()) { MessageBox.Show("Close the game before updating.", "AoC Co-op"); return 1; }
                        try
                        {
                            string dir = Path.Combine(Path.GetTempPath(), "AoCCoop-update-" + Guid.NewGuid().ToString("N"));
                            Directory.CreateDirectory(dir);
                            string file = Path.Combine(dir, "AoC-Coop-Setup.exe");
                            release.Download(file);
                            Process.Start(new ProcessStartInfo(file, "--auto-update-play \"" + game + "\"") { UseShellExecute = true });
                            return 0;
                        }
                        catch (Exception e)
                        {
                            if (MessageBox.Show("The update could not be started: " + e.Message + "\n\nStart the installed version instead?", "AoC Co-op", MessageBoxButtons.YesNo, MessageBoxIcon.Warning) != DialogResult.Yes) return 1;
                        }
                    }
                }
            }
            Setup.StartGame(game);
            return 0;
        }
        catch (Exception e) { MessageBox.Show("Could not launch co-op: " + e.Message, "AoC Co-op", MessageBoxButtons.OK, MessageBoxIcon.Error); return 1; }
    }
}

sealed class UpdateDialog : Form
{
    public UpdateDialog(string version)
    {
        Text = "AoC Co-op | Update"; ClientSize = new Size(510, 225);
        StartPosition = FormStartPosition.CenterParent; FormBorderStyle = FormBorderStyle.FixedDialog;
        MaximizeBox = false; MinimizeBox = false; BackColor = Color.FromArgb(13, 31, 54);
        Label title = new Label { Text = "A NEW ADVENTURE AWAITS", ForeColor = Color.FromArgb(229, 174, 87), Font = new Font("Georgia", 15f, FontStyle.Bold), Location = new Point(25, 27), Size = new Size(465, 34) };
        Label info = new Label { Text = "Co-op " + version + " is available. Update now to download and install the latest version automatically.", ForeColor = Color.White, Font = new Font("Segoe UI", 10f), Location = new Point(27, 77), Size = new Size(450, 62) };
        Controls.Add(title); Controls.Add(info);
        AddButton("UPDATE", DialogResult.Yes, 26, true);
        AddButton("NOT NOW", DialogResult.Cancel, 179, false);
        AddButton("SKIP UPDATE", DialogResult.Ignore, 332, false);
    }
    void AddButton(string label, DialogResult result, int x, bool primary)
    {
        Button b = new Button { Text = label, DialogResult = result, Location = new Point(x, 159), Size = new Size(145, 39), FlatStyle = FlatStyle.Flat,
            BackColor = primary ? Color.FromArgb(229, 174, 87) : Color.FromArgb(18, 42, 69),
            ForeColor = primary ? Color.FromArgb(9, 25, 45) : Color.White, Font = new Font("Segoe UI", 9f, FontStyle.Bold) };
        b.FlatAppearance.BorderColor = Color.FromArgb(72, 103, 128); Controls.Add(b);
    }
}

class SetupForm : Form
{
    TextBox folder = new TextBox(), report = new TextBox();
    Label state = new Label();
    CheckBox backup = new CheckBox(), shortcut = new CheckBox(), firewall = new CheckBox();
    Button browse = new Button(), install = new Button(), play = new Button(), remove = new Button(), logs = new Button();
    bool busy;
    string autoGame;
    bool playAfterUpdate;
    string seen;   // dernier dossier examiné

    static readonly Color Accent = Color.FromArgb(229, 174, 87), Good = Color.FromArgb(122, 224, 195), Bad = Color.FromArgb(255, 158, 133);
    static readonly Color Ink = Color.FromArgb(9, 25, 45), PanelColor = Color.FromArgb(13, 31, 54), Card = Color.FromArgb(18, 42, 69), Muted = Color.FromArgb(167, 190, 210);
    Panel content = new Panel();

    public SetupForm(string automaticGame, bool playAfter)
    {
        autoGame = automaticGame;
        playAfterUpdate = playAfter;
        Text = "Age of Calamity | Online Co-op";
        Font = new Font("Segoe UI", 9f);
        AutoScaleDimensions = new SizeF(96, 96);
        AutoScaleMode = AutoScaleMode.Dpi;
        ClientSize = new Size(1000, 680);
        FormBorderStyle = FormBorderStyle.FixedSingle;
        MaximizeBox = false;
        StartPosition = FormStartPosition.CenterScreen;
        BackColor = Ink;
        // Optional locally supplied artwork is never packaged in the public installer.
        string background = Path.Combine(Path.GetDirectoryName(Application.ExecutablePath), "background.jpg");
        if (File.Exists(background))
        {
            try { using (Image img = Image.FromFile(background)) BackgroundImage = new Bitmap(img); }
            catch { /* Artwork is optional. */ }
            BackgroundImageLayout = ImageLayout.Stretch;
        }
        if (BackgroundImage == null)
        {
            Label mark = Add(this, new Label(), "AOC", 680, 235, 280, 100);
            mark.Font = new Font("Georgia", 52f, FontStyle.Bold); mark.ForeColor = Accent;
            mark.TextAlign = ContentAlignment.MiddleCenter;
            Label word = Add(this, new Label(), "O N L I N E   C O - O P", 680, 345, 280, 30);
            word.ForeColor = Color.FromArgb(210, 225, 237); word.TextAlign = ContentAlignment.MiddleCenter;
            Label note = Add(this, new Label(), "Two players. One adventure.", 680, 390, 280, 30);
            note.ForeColor = Muted; note.TextAlign = ContentAlignment.MiddleCenter;
        }

        content.SetBounds(0, 0, 630, 680);
        content.BackColor = PanelColor;
        Controls.Add(content);
        Label eyebrow = Add(content, new Label(), "A G E   O F   C A L A M I T Y    /    R E C O M P", 32, 24, 560, 19);
        eyebrow.ForeColor = Accent; eyebrow.Font = new Font("Segoe UI", 8f, FontStyle.Bold);
        Label heading = Add(content, new Label(), "ADVENTURE, TOGETHER.", 29, 48, 570, 40);
        heading.ForeColor = Color.White; heading.Font = new Font("Georgia", 19f, FontStyle.Bold);
        Label subtitle = Add(content, new Label(), "Source-only local builder    ·    Build " + Setup.Version, 33, 91, 560, 21);
        subtitle.ForeColor = Muted;
        Panel rule = new Panel(); rule.SetBounds(33, 122, 558, 2); rule.BackColor = Accent; content.Controls.Add(rule);

        Title("01    GAME LOCATION", 142);
        folder.SetBounds(33, 171, 445, 27); folder.BackColor = Card; folder.ForeColor = Color.White;
        folder.BorderStyle = BorderStyle.FixedSingle; folder.TextChanged += delegate { Check(); }; content.Controls.Add(folder);
        Button(browse, "BROWSE", 487, 169, 105, 30, Browse);
        state.SetBounds(34, 204, 558, 36); state.ForeColor = Muted; content.Controls.Add(state);

        Title("02    INSTALL OPTIONS", 248);
        Option(backup, "Back up my save before installing (recommended)", 278);
        Option(shortcut, "Create an AoC Coop desktop shortcut", 305);
        Option(firewall, "Allow co-op through Windows Firewall (admin required)", 332);

        Button(install, "INSTALL CO-OP", 33, 371, 218, 42, DoInstall);
        install.BackColor = Accent; install.ForeColor = Ink; install.Font = new Font("Segoe UI", 10f, FontStyle.Bold);
        Button(play, "PLAY CO-OP", 260, 371, 162, 42, DoPlay);
        Button(remove, "UNINSTALL", 431, 371, 161, 42, DoRemove);

        report.SetBounds(33, 425, 559, 56); report.Multiline = true; report.ReadOnly = true;
        report.ScrollBars = ScrollBars.Vertical; report.BackColor = Ink; report.ForeColor = Color.FromArgb(207, 220, 230);
        report.BorderStyle = BorderStyle.FixedSingle; content.Controls.Add(report);

        Title("03    HOW TO PLAY", 499);
        Label how = Add(content, new Label(),
            "1   Both players need game 1.3.0, Recomp 0.5.13 and the same mod version.\r\n" +
            "2   Launch co-op, open F1 > Coop and choose your name.\r\n" +
            "3   Connect via a VPN; the host shares their VPN address.\r\n" +
            "4   The guest joins that IP and stays on the map; the host starts a mission.",
            34, 530, 558, 94);
        how.ForeColor = Color.FromArgb(210, 225, 237); how.Font = new Font("Segoe UI", 8.5f);
        Button(logs, "EXPORT LOGS", 33, 635, 160, 28, DoLogs);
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

    static Label Add(Control parent, Label l, string text, int x, int y, int w, int h)
    {
        l.Text = text; l.SetBounds(x, y, w, h); parent.Controls.Add(l); return l;
    }

    void Title(string text, int y)
    {
        Label l = Add(content, new Label(), text, 33, y, 560, 20);
        l.Font = new Font("Segoe UI", 8.5f, FontStyle.Bold); l.ForeColor = Accent;
    }

    void Option(CheckBox b, string text, int y)
    {
        b.Text = text; b.Checked = true; b.SetBounds(34, y, 558, 23);
        b.ForeColor = Color.FromArgb(220, 232, 241); b.FlatStyle = FlatStyle.Flat; content.Controls.Add(b);
    }

    void Button(Button b, string text, int x, int y, int w, int h, Action click)
    {
        b.Text = text; b.SetBounds(x, y, w, h); b.FlatStyle = FlatStyle.Flat;
        b.FlatAppearance.BorderColor = Color.FromArgb(72, 103, 128); b.FlatAppearance.BorderSize = 1;
        b.BackColor = Card; b.ForeColor = Color.FromArgb(230, 238, 245);
        b.Font = new Font("Segoe UI", 8.5f, FontStyle.Bold); b.Click += delegate { click(); }; content.Controls.Add(b);
    }

    void Say(string s)
    {
        if (InvokeRequired) { Invoke(new Action<string>(Say), s); return; }
        report.AppendText(s + "\r\n");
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
        if (folder.Text.Length == 0) { state.Text = "Searching for the game..."; state.ForeColor = Muted; }
        else if (g == null) { state.Text = "Cannot use this folder: " + Setup.Why(folder.Text.Trim().Trim('"')); state.ForeColor = Bad; }
        else
        {
            state.Text = !installed ? "Recomp found. Ready to build locally."
                : current ? "The co-op mod is up to date (build " + version + ")."
                : "Update available: installed " + (version.Length == 0 ? "an older build" : "build " + version) + ", this file has build " + Setup.Version + ".";
            state.ForeColor = installed && !current ? Accent : Good;
        }
        install.Enabled = g != null && !busy;
        play.Enabled = remove.Enabled = installed && !busy;
        logs.Enabled = g != null && !busy;
        browse.Enabled = folder.Enabled = !busy;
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

    void OfferUpdate(UpdateRelease release)
    {
        string installed = Game == null ? null : Setup.InstalledVersion(Game);
        if (installed != null && !CoopLauncher.IsNewer(installed, release.Tag, "")) return;
        using (UpdateDialog dialog = new UpdateDialog(release.Tag))
        {
            DialogResult choice = dialog.ShowDialog(this);
            if (choice == DialogResult.Ignore)
            {
                try { Directory.CreateDirectory(Path.GetDirectoryName(SkipFile)); File.WriteAllText(SkipFile, release.Tag); }
                catch (Exception e) { Say("Could not save skipped version: " + e.Message); }
            }
            else if (choice == DialogResult.Yes)
            {
                string game = Game;
                if (game == null) { Say("Select your compatible Recomp folder before updating."); return; }
                if (!GameClosed()) return;
                busy = true; Check(); Say("Downloading co-op " + release.Tag + " from GitHub Releases...");
                Thread t = new Thread(delegate()
                {
                    try
                    {
                        string dir = Path.Combine(Path.GetTempPath(), "AoCCoop-update-" + Guid.NewGuid().ToString("N"));
                        Directory.CreateDirectory(dir);
                        string file = Path.Combine(dir, "AoC-Coop-Setup.exe");
                        release.Download(file);
                        BeginInvoke(new Action(delegate {
                            try
                            {
                                Process.Start(new ProcessStartInfo(file, "--auto-update \"" + game + "\"") { UseShellExecute = true });
                                Close();
                            }
                            catch (Exception e) { busy = false; Check(); Say("Could not start update: " + e.Message); }
                        }));
                    }
                    catch (Exception e) { BeginInvoke(new Action(delegate { busy = false; Check(); Say("Update failed: " + e.Message); })); }
                });
                t.IsBackground = true; t.Start();
            }
        }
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
        bool doBackup = backup.Checked, doShortcut = shortcut.Checked, doFirewall = firewall.Checked;
        Thread t = new Thread(delegate()
        {
            try
            {
                Setup.Install(g, doBackup, Say);
                string shortcutPath = Path.Combine(Environment.GetFolderPath(Environment.SpecialFolder.DesktopDirectory), Setup.Shortcut);
                if (doShortcut || File.Exists(shortcutPath)) { Setup.MakeShortcut(g); Say("Desktop shortcut updated."); }
                if (doFirewall)
                    Say(Setup.Firewall(g, true) ? "Windows Firewall: co-op allowed."
                        : "Windows Firewall was not changed. Allow access when Windows asks.");
                Say("Done. Ready to play!");
                if (playAfterUpdate) BeginInvoke(new Action(delegate {
                    try { Setup.StartGame(g); Close(); }
                    catch (Exception e) { Say("Could not launch the game: " + e.Message); }
                }));
            }
            catch (UnauthorizedAccessException) { Say("ERROR: Windows denied access. Run the installer as administrator."); }
            catch (Exception e) { Say("ERROR: " + e.Message); }
            BeginInvoke(new Action(delegate { busy = false; Check(); }));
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
        catch (Exception e) { Say("Could not launch the game: " + e.Message); }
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
        catch (Exception e) { Say("Logs: " + e.Message); }
    }
}
