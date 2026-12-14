// Ghostbar - makes the Windows 11 taskbar background see-through.
//
// Runs in the system tray. The Windows 11 taskbar is drawn with XAML inside
// Explorer, so this app asks Windows (through the XAML diagnostics API, the one
// Visual Studio's live visual tree uses) to load GhostbarTAP.dll into
// Explorer. That helper fades the taskbar's background rectangles to the
// opacity chosen here. Icons, the clock and the tray are untouched. Nothing on
// disk is patched: exiting the app, or restarting Explorer, brings the normal
// taskbar back.
//
// Written for the C# 5 compiler that ships with Windows (.NET Framework 4.x).
// Build with build.cmd.

using System;
using System.Collections.Generic;
using System.Drawing;
using System.Drawing.Drawing2D;
using System.IO;
using System.Runtime.InteropServices;
using System.Threading;
using System.Windows.Forms;
using Microsoft.Win32;

static class Program
{
    [DllImport("user32.dll")]
    static extern bool SetProcessDPIAware();

    [STAThread]
    static void Main()
    {
        bool createdNew;
        using (var mutex = new Mutex(true, @"Local\Ghostbar_SingleInstance", out createdNew))
        {
            if (!createdNew)
            {
                MessageBox.Show("Ghostbar is already running.\nLook for its icon in the system tray.",
                    "Ghostbar", MessageBoxButtons.OK, MessageBoxIcon.Information);
                return;
            }
            SetProcessDPIAware(); // crisp text on high-DPI screens
            Application.EnableVisualStyles();
            Application.SetCompatibleTextRenderingDefault(false);
            Application.Run(new TrayContext());
        }
    }
}

sealed class TrayContext : ApplicationContext
{
    const string AppName = "Ghostbar";
    const string SettingsKey = @"Software\Ghostbar";
    const string RunKey = @"Software\Microsoft\Windows\CurrentVersion\Run";
    const string TapDllName = "GhostbarTAP.dll";
    const string TapWindowClass = "GhostbarTAP";
    static readonly Guid TapClsid = new Guid("45a55cc3-9fd7-4bca-b384-8269bf8b9d39");
    static readonly int[] Presets = { 0, 10, 25, 50, 75, 100 };

    // --- Win32 ---------------------------------------------------------------
    const int WM_APP = 0x8000;
    const int WM_SET_OPACITY = WM_APP + 1;
    static readonly IntPtr HWND_MESSAGE = new IntPtr(-3);

    [DllImport("user32.dll", CharSet = CharSet.Unicode)]
    static extern IntPtr FindWindow(string cls, string title);
    [DllImport("user32.dll", CharSet = CharSet.Unicode)]
    static extern IntPtr FindWindowEx(IntPtr parent, IntPtr after, string cls, string title);
    [DllImport("user32.dll")]
    static extern uint GetWindowThreadProcessId(IntPtr hwnd, out uint pid);
    [DllImport("user32.dll")]
    static extern bool PostMessage(IntPtr hwnd, int msg, IntPtr wParam, IntPtr lParam);
    [DllImport("user32.dll")]
    static extern bool DestroyIcon(IntPtr hIcon);

    // Exported by the system Windows.UI.Xaml.dll.
    [DllImport("Windows.UI.Xaml.dll", CharSet = CharSet.Unicode, ExactSpelling = true)]
    static extern int InitializeXamlDiagnosticsEx(string endPointName, uint pid, string wszDllXamlDiagnostics,
        string wszTAPDllName, Guid tapClsid, string wszInitializationData);

    // --- State ---------------------------------------------------------------
    bool enabled = true;
    int opacity = 0;            // percent; 100 = Windows default look

    uint injectedPid;           // Explorer pid we last asked to load the helper
    DateTime nextInjectAttempt = DateTime.MinValue;
    int injectCount;
    string lastError;
    readonly HashSet<IntPtr> syncedWindows = new HashSet<IntPtr>();
    int syncedOpacity = -1;

    readonly NotifyIcon tray;
    readonly Icon iconOn, iconOff;
    readonly ToolStripMenuItem enabledItem, opacityMenu, startupItem, statusItem;
    readonly List<ToolStripMenuItem> presetItems = new List<ToolStripMenuItem>();
    readonly System.Windows.Forms.Timer watchdog;
    OpacityPopup popup;

    public TrayContext()
    {
        bool firstRun = LoadSettings();
        if (firstRun)
        {
            SaveSettings();
            if (!IsStartupEnabled()) ToggleStartup(); // default: start with Windows
        }

        iconOn = MakeIcon(true);
        iconOff = MakeIcon(false);

        enabledItem = new ToolStripMenuItem("Enabled", null, delegate { SetEnabled(!enabled); });

        opacityMenu = new ToolStripMenuItem("Taskbar opacity");
        foreach (int p in Presets)
        {
            int value = p;
            string label = p == 0 ? "0%  (fully clear)" : p == 100 ? "100%  (Windows colors)" : p + "%";
            var item = new ToolStripMenuItem(label, null, delegate { SetOpacity(value, true); });
            item.Tag = value;
            presetItems.Add(item);
            opacityMenu.DropDownItems.Add(item);
        }
        opacityMenu.DropDownItems.Add(new ToolStripSeparator());
        opacityMenu.DropDownItems.Add(new ToolStripMenuItem("Custom...", null, delegate { ShowPopup(); }));

        startupItem = new ToolStripMenuItem("Start with Windows", null, delegate { ToggleStartup(); });
        statusItem = new ToolStripMenuItem("Status") { Enabled = false };

        var menu = new ContextMenuStrip();
        menu.Items.Add(enabledItem);
        menu.Items.Add(opacityMenu);
        menu.Items.Add(startupItem);
        menu.Items.Add(new ToolStripSeparator());
        menu.Items.Add(statusItem);
        menu.Items.Add(new ToolStripSeparator());
        menu.Items.Add(new ToolStripMenuItem("Exit", null, delegate { ExitThread(); }));
        menu.Opening += delegate
        {
            startupItem.Checked = IsStartupEnabled();
            statusItem.Text = StatusText();
        };

        tray = new NotifyIcon { ContextMenuStrip = menu, Visible = true };
        tray.MouseClick += delegate(object s, MouseEventArgs e)
        {
            if (e.Button == MouseButtons.Left) SetEnabled(!enabled);
        };

        watchdog = new System.Windows.Forms.Timer { Interval = 2000 };
        watchdog.Tick += delegate { Sync(); };
        watchdog.Start();

        RefreshUi();
        Sync();
    }

    // --- Talking to the helper inside Explorer -------------------------------
    static uint ExplorerPid()
    {
        IntPtr tray = FindWindow("Shell_TrayWnd", null);
        if (tray == IntPtr.Zero) return 0;
        uint pid;
        GetWindowThreadProcessId(tray, out pid);
        return pid;
    }

    static List<IntPtr> HelperWindows(uint pid)
    {
        var list = new List<IntPtr>();
        IntPtr h = IntPtr.Zero;
        while ((h = FindWindowEx(HWND_MESSAGE, h, TapWindowClass, null)) != IntPtr.Zero)
        {
            uint owner;
            GetWindowThreadProcessId(h, out owner);
            if (owner == pid) list.Add(h);
            if (list.Count > 16) break;
        }
        return list;
    }

    int EffectiveOpacity { get { return enabled ? opacity : 100; } }

    // Called on a timer and whenever a setting changes. Loads the helper into
    // Explorer if needed (e.g. after Explorer restarts) and pushes the opacity.
    void Sync()
    {
        uint pid = ExplorerPid();
        if (pid == 0) { lastError = "Waiting for the taskbar..."; return; }

        var windows = HelperWindows(pid);
        if (windows.Count == 0)
        {
            syncedWindows.Clear();
            // Nothing to undo when disabled and the helper isn't there.
            if (!enabled) return;
            if (pid == injectedPid && DateTime.Now < nextInjectAttempt) return;
            Inject(pid);
            return;
        }

        int target = EffectiveOpacity;
        bool changed = target != syncedOpacity;
        foreach (var h in windows)
        {
            if (changed || !syncedWindows.Contains(h))
            {
                PostMessage(h, WM_SET_OPACITY, new IntPtr(target), IntPtr.Zero);
                syncedWindows.Add(h);
            }
        }
        syncedOpacity = target;
        lastError = null;
    }

    void Inject(uint pid)
    {
        string dll = Path.Combine(Path.GetDirectoryName(Application.ExecutablePath), TapDllName);
        injectedPid = pid;
        if (!File.Exists(dll))
        {
            lastError = TapDllName + " is missing next to Ghostbar.exe";
            nextInjectAttempt = DateTime.Now.AddSeconds(30);
            return;
        }
        try
        {
            injectCount++;
            // Each XAML instance in Explorer listens on "VisualDiagConnectionN";
            // ERROR_NOT_FOUND means "no instance with that number", so walk them.
            const int ErrorNotFound = unchecked((int)0x80070490);
            int hr = ErrorNotFound;
            for (int i = 1; i <= 64 && hr == ErrorNotFound; i++)
                hr = InitializeXamlDiagnosticsEx("VisualDiagConnection" + i, pid, "", dll, TapClsid, null);
            if (hr < 0)
            {
                // 0x80070490 = Explorer's XAML isn't up yet (normal right after login).
                lastError = "Could not attach to the taskbar (0x" + hr.ToString("X8") + "), retrying...";
                nextInjectAttempt = DateTime.Now.AddSeconds(5);
            }
            else
            {
                lastError = "Attaching to the taskbar...";
                // Give the helper time to find the taskbar before trying again.
                nextInjectAttempt = DateTime.Now.AddSeconds(20);
            }
        }
        catch (Exception ex)
        {
            lastError = "Could not attach to the taskbar: " + ex.Message;
            nextInjectAttempt = DateTime.Now.AddSeconds(30);
        }
    }

    string StatusText()
    {
        uint pid = ExplorerPid();
        if (pid != 0 && HelperWindows(pid).Count > 0)
            return enabled ? "Active: taskbar at " + opacity + "% opacity" : "Paused: Windows colors";
        if (!enabled) return "Paused";
        return lastError ?? "Starting...";
    }

    // --- Settings ------------------------------------------------------------
    void SetEnabled(bool value)
    {
        enabled = value;
        SaveSettings();
        RefreshUi();
        Sync();
    }

    void SetOpacity(int value, bool save)
    {
        if (value < 0) value = 0;
        if (value > 100) value = 100;
        opacity = value;
        if (!enabled) enabled = true; // picking a level implies you want it on
        if (save) SaveSettings();
        RefreshUi();
        Sync();
    }

    void RefreshUi()
    {
        enabledItem.Checked = enabled;
        foreach (var item in presetItems) item.Checked = (int)item.Tag == opacity;
        tray.Icon = enabled ? iconOn : iconOff;
        tray.Text = enabled
            ? "Ghostbar: ON (" + opacity + "% opacity)"
            : "Ghostbar: OFF (click to turn on)";
    }

    // Returns true when no settings were stored yet (first run).
    bool LoadSettings()
    {
        try
        {
            using (var key = Registry.CurrentUser.OpenSubKey(SettingsKey))
            {
                if (key == null || key.GetValue("Enabled") == null) return true;
                enabled = Convert.ToInt32(key.GetValue("Enabled", 1)) != 0;
                opacity = Math.Max(0, Math.Min(100, Convert.ToInt32(key.GetValue("Opacity", 0))));
            }
        }
        catch { }
        return false;
    }

    void SaveSettings()
    {
        // The helper inside Explorer reads these when it first loads.
        try
        {
            using (var key = Registry.CurrentUser.CreateSubKey(SettingsKey))
            {
                key.SetValue("Enabled", enabled ? 1 : 0, RegistryValueKind.DWord);
                key.SetValue("Opacity", opacity, RegistryValueKind.DWord);
            }
        }
        catch { }
    }

    static string StartupCommand()
    {
        return "\"" + Application.ExecutablePath + "\"";
    }

    static bool IsStartupEnabled()
    {
        try
        {
            using (var key = Registry.CurrentUser.OpenSubKey(RunKey))
            {
                var v = key == null ? null : key.GetValue(AppName) as string;
                return v != null && string.Equals(v, StartupCommand(), StringComparison.OrdinalIgnoreCase);
            }
        }
        catch { return false; }
    }

    void ToggleStartup()
    {
        try
        {
            using (var key = Registry.CurrentUser.CreateSubKey(RunKey))
            {
                if (IsStartupEnabled()) key.DeleteValue(AppName, false);
                else key.SetValue(AppName, StartupCommand());
            }
        }
        catch (Exception ex)
        {
            MessageBox.Show("Could not change the startup setting:\n" + ex.Message,
                "Ghostbar", MessageBoxButtons.OK, MessageBoxIcon.Warning);
        }
        if (startupItem != null) startupItem.Checked = IsStartupEnabled();
    }

    // --- Custom opacity slider -----------------------------------------------
    void ShowPopup()
    {
        if (popup != null && !popup.IsDisposed) { popup.Activate(); return; }
        popup = new OpacityPopup(opacity, icon: iconOn);
        popup.ValueChanged += delegate(int v) { SetOpacity(v, false); };
        popup.FormClosed += delegate { SaveSettings(); };
        popup.Show();
        popup.Activate();
    }

    // --- Icon: a little ghost. On: glowing, see-through, eyes open.
    //     Off: grey and asleep. Drawn at the exact tray size for crispness. -----
    static Icon MakeIcon(bool on)
    {
        return MakeIcon(on, SystemInformation.SmallIconSize.Width);
    }

    internal static Icon MakeIcon(bool on, int size)
    {
        if (size < 16) size = 16;
        using (var bmp = new Bitmap(size, size))
        {
            using (var g = Graphics.FromImage(bmp))
            {
                g.SmoothingMode = SmoothingMode.AntiAlias;
                g.PixelOffsetMode = PixelOffsetMode.HighQuality;
                g.Clear(Color.Transparent);
                g.ScaleTransform(size / 32f, size / 32f); // draw in a 32x32 grid

                using (var body = GhostPath())
                {
                    if (on)
                    {
                        // soft violet aura so it reads on any wallpaper
                        using (var glow = new Pen(Color.FromArgb(70, 150, 110, 255), 4f) { LineJoin = LineJoin.Round })
                            g.DrawPath(glow, body);
                    }

                    // body fades out toward the tail: a see-through ghost
                    var bounds = new RectangleF(5, 2, 22, 28);
                    Color top = on ? Color.FromArgb(250, 255, 255, 255) : Color.FromArgb(240, 215, 215, 220);
                    Color tail = on ? Color.FromArgb(120, 215, 200, 255) : Color.FromArgb(150, 165, 165, 170);
                    using (var fill = new LinearGradientBrush(bounds, top, tail, 90f))
                        g.FillPath(fill, body);

                    using (var outline = new Pen(on ? Color.FromArgb(150, 45, 25, 90) : Color.FromArgb(170, 40, 40, 45), 1.1f)
                           { LineJoin = LineJoin.Round })
                        g.DrawPath(outline, body);
                }

                var face = on ? Color.FromArgb(40, 30, 70) : Color.FromArgb(70, 70, 75);
                if (on)
                {
                    using (var eye = new SolidBrush(face))
                    {
                        g.FillEllipse(eye, 10.6f, 10.5f, 4f, 5.6f);
                        g.FillEllipse(eye, 17.4f, 10.5f, 4f, 5.6f);
                        g.FillEllipse(eye, 14.4f, 17.6f, 3.2f, 2.8f); // little "oo" mouth
                    }
                    using (var shine = new SolidBrush(Color.White))
                    {
                        g.FillEllipse(shine, 11.5f, 11.4f, 1.5f, 1.5f);
                        g.FillEllipse(shine, 18.3f, 11.4f, 1.5f, 1.5f);
                    }
                }
                else
                {
                    // closed, sleepy eyes
                    using (var lid = new Pen(face, 1.4f) { StartCap = LineCap.Round, EndCap = LineCap.Round })
                    {
                        g.DrawArc(lid, 10.6f, 11.5f, 4f, 3f, 0, 180);
                        g.DrawArc(lid, 17.4f, 11.5f, 4f, 3f, 0, 180);
                    }
                }
            }
            IntPtr h = bmp.GetHicon();
            try { return (Icon)Icon.FromHandle(h).Clone(); }
            finally { DestroyIcon(h); }
        }
    }

    // Classic ghost: round head, straight sides, three scallops for a tail.
    static GraphicsPath GhostPath()
    {
        var p = new GraphicsPath();
        p.AddArc(6f, 2.5f, 20f, 22f, 180, 180);   // head, left to right
        p.AddLine(26f, 13.5f, 26f, 26.5f);         // right side
        float w = 20f / 3f;
        for (int i = 2; i >= 0; i--)               // tail, right to left
            p.AddArc(6f + i * w, 24f, w, 5f, 0, 180);
        p.AddLine(6f, 26.5f, 6f, 13.5f);           // left side
        p.CloseFigure();
        return p;
    }

    protected override void ExitThreadCore()
    {
        watchdog.Stop();
        // Put the normal taskbar back on the way out.
        uint pid = ExplorerPid();
        if (pid != 0)
            foreach (var h in HelperWindows(pid))
                PostMessage(h, WM_SET_OPACITY, new IntPtr(100), IntPtr.Zero);
        if (popup != null && !popup.IsDisposed) popup.Close();
        tray.Visible = false;
        tray.Dispose();
        iconOn.Dispose();
        iconOff.Dispose();
        base.ExitThreadCore();
    }
}

// Small slider window that pops up above the tray for picking any opacity.
sealed class OpacityPopup : Form
{
    public event Action<int> ValueChanged;
    readonly TrackBar slider;
    readonly Label valueLabel;

    public OpacityPopup(int value, Icon icon)
    {
        Text = "Taskbar opacity";
        Icon = icon;
        FormBorderStyle = FormBorderStyle.FixedToolWindow;
        ShowInTaskbar = false;
        TopMost = true;
        StartPosition = FormStartPosition.Manual;
        AutoScaleMode = AutoScaleMode.None;
        BackColor = Color.FromArgb(32, 32, 32);
        ForeColor = Color.White;
        Font = new Font("Segoe UI", 9f);

        // Lay out in 96-DPI pixels, scaled by hand for the screen's DPI.
        float scale;
        using (var g = CreateGraphics()) scale = g.DpiX / 96f;
        Func<int, int> S = v => (int)Math.Round(v * scale);
        ClientSize = new Size(S(300), S(100));

        valueLabel = new Label { AutoSize = false, TextAlign = ContentAlignment.MiddleCenter,
            Location = new Point(0, S(8)), Size = new Size(S(300), S(24)), Font = new Font("Segoe UI Semibold", 10f) };
        slider = new TrackBar
        {
            Minimum = 0, Maximum = 100, TickFrequency = 10, SmallChange = 1, LargeChange = 10,
            Value = value, Location = new Point(S(6), S(34)), Size = new Size(S(288), S(32)),
            AutoSize = false, BackColor = BackColor
        };
        var clear = new Label { Text = "Clear", AutoSize = true, Location = new Point(S(10), S(70)) };
        var solid = new Label { Text = "Windows colors", AutoSize = true };
        solid.Location = new Point(S(300) - solid.PreferredWidth - S(10), S(70));

        slider.ValueChanged += delegate
        {
            UpdateLabel();
            var h = ValueChanged;
            if (h != null) h(slider.Value);
        };
        Controls.Add(valueLabel);
        Controls.Add(slider);
        Controls.Add(clear);
        Controls.Add(solid);
        UpdateLabel();

        // Sit just above the taskbar, near the bottom-right corner.
        Load += delegate
        {
            var area = Screen.FromPoint(Cursor.Position).WorkingArea;
            Location = new Point(area.Right - Width - S(12), area.Bottom - Height - S(12));
        };

        Deactivate += delegate { Close(); };
        KeyPreview = true;
        KeyDown += delegate(object s, KeyEventArgs e) { if (e.KeyCode == Keys.Escape || e.KeyCode == Keys.Enter) Close(); };
    }

    void UpdateLabel()
    {
        int v = slider.Value;
        valueLabel.Text = v == 0 ? "0%  (fully clear)" : v == 100 ? "100%  (Windows colors)" : v + "% opacity";
    }
}
