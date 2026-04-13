using System.Diagnostics;
using System.Runtime.InteropServices;
using System.Security.Principal;

namespace Bsafe.PeBuilder;

/// <summary>Starts the recovery build PowerShell with one UAC consent when needed, and no extra console window when possible.</summary>
internal static class PeBuildProcessLauncher
{
    private const int SwHide = 0;
    private const uint SeeMaskNoConsole = 0x00008000;
    private const uint SeeMaskFlagUnicode = 0x00004000;
    private const uint SeeMaskNoCloseProcess = 0x00000040;

    internal static bool IsProcessElevated()
    {
        try
        {
            using var id = WindowsIdentity.GetCurrent();
            var principal = new WindowsPrincipal(id);
            return principal.IsInRole(WindowsBuiltInRole.Administrator);
        }
        catch
        {
            return false;
        }
    }

    /// <summary>Starts PowerShell for the PE Builder build. Uses a hidden elevated launch when the UI is not already admin.</summary>
    internal static void Start(string powershellExe, string arguments, string workingDirectory)
    {
        if (IsProcessElevated())
        {
            var psi = new ProcessStartInfo
            {
                FileName = powershellExe,
                Arguments = arguments,
                WorkingDirectory = workingDirectory,
                UseShellExecute = false,
                CreateNoWindow = true,
                WindowStyle = ProcessWindowStyle.Hidden
            };
            Process.Start(psi);
            return;
        }

        if (TryShellExecuteElevatedHidden(powershellExe, arguments, workingDirectory))
            return;

        Process.Start(new ProcessStartInfo
        {
            FileName = powershellExe,
            Arguments = arguments,
            WorkingDirectory = workingDirectory,
            Verb = "runas",
            UseShellExecute = true,
            WindowStyle = ProcessWindowStyle.Hidden
        });
    }

    private static bool TryShellExecuteElevatedHidden(string file, string parameters, string directory)
    {
        var info = new ShellExecuteInfo
        {
            cbSize = Marshal.SizeOf<ShellExecuteInfo>(),
            fMask = SeeMaskNoConsole | SeeMaskFlagUnicode | SeeMaskNoCloseProcess,
            hwnd = IntPtr.Zero,
            lpVerb = "runas",
            lpFile = file,
            lpParameters = parameters,
            lpDirectory = string.IsNullOrEmpty(directory) ? null : directory,
            nShow = SwHide,
            dwHotKey = 0,
            hInstApp = IntPtr.Zero,
            lpIDList = IntPtr.Zero,
            lpClass = null,
            hKeyClass = IntPtr.Zero,
            hIcon = IntPtr.Zero,
            hProcess = IntPtr.Zero
        };

        if (!ShellExecuteEx(ref info))
            return false;

        if (info.hProcess != IntPtr.Zero)
        {
            _ = CloseHandle(info.hProcess);
            info.hProcess = IntPtr.Zero;
        }

        return true;
    }

    [StructLayout(LayoutKind.Sequential, CharSet = CharSet.Unicode)]
    private struct ShellExecuteInfo
    {
        public int cbSize;
        public uint fMask;
        public IntPtr hwnd;
        public string? lpVerb;
        public string? lpFile;
        public string? lpParameters;
        public string? lpDirectory;
        public int nShow;
        public IntPtr hInstApp;
        public IntPtr lpIDList;
        public string? lpClass;
        public IntPtr hKeyClass;
        public uint dwHotKey;
        public IntPtr hIcon;
        public IntPtr hProcess;
    }

    [DllImport("shell32.dll", CharSet = CharSet.Unicode, SetLastError = true)]
    private static extern bool ShellExecuteEx(ref ShellExecuteInfo lpExecInfo);

    [DllImport("kernel32.dll", SetLastError = true)]
    private static extern bool CloseHandle(IntPtr hObject);
}
