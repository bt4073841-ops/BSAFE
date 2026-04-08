#if BSAFE_RECOVERY_MEDIA
using System.ComponentModel;
using System.Runtime.InteropServices;
using System.Threading;

namespace bsafe_ui;

/// <summary>Maps SMB shares for WinPE using <c>WNetAddConnection2</c> (no <c>cmd.exe</c> / black console).</summary>
internal static class PeUncConnection
{
    private const int ResourceTypeDisk = 0x00000001;
    /// <summary>Allow the system to display a UI for collecting credentials (Explorer-style), when user/password are null.</summary>
    private const int ConnectInteractive = 0x00000008;
    private const int ConnectPrompt = 0x00000010;
    private const int NoError = 0;
    private const int ErrorAlreadyAssigned = 85;
    private const int ErrorDeviceAlreadyRemembered = 1202;
    private const int ErrorSessionCredentialConflict = 1219;

    [StructLayout(LayoutKind.Sequential, CharSet = CharSet.Unicode)]
    private struct NetResourceW
    {
        public int Scope;
        public int Type;
        public int DisplayType;
        public int Usage;
        public string? LocalName;
        public string RemoteName;
        public string? Comment;
        public string? Provider;
    }

    [DllImport("mpr.dll", CharSet = CharSet.Unicode, SetLastError = true)]
    private static extern int WNetAddConnection2W(ref NetResourceW lpNetResource, string? lpPassword, string? lpUsername, int dwFlags);

    [DllImport("mpr.dll", CharSet = CharSet.Unicode, SetLastError = true)]
    private static extern int WNetCancelConnection2W(string name, int dwFlags, bool fForce);

    /// <summary>Matches <c>normalize_credential_user</c> / <c>UncUserNameForWNet</c> in the native recovery CLI.</summary>
    internal static string NormalizeCredentialUserForWNet(string shareRoot, string user)
    {
        var t = user.Trim();
        if (t.Length == 0) return "";
        if (t.Contains('\\', StringComparison.Ordinal)) return t;
        t = ".\\" + t;
        return UncUserNameForWNet(shareRoot, t);
    }

    private static string UncUserNameForWNet(string shareRoot, string user)
    {
        if (string.IsNullOrEmpty(user)) return user;
        var slash = shareRoot.IndexOf('\\', 2);
        if (slash < 0 || slash <= 2) return user;
        var server = shareRoot.AsSpan(2, slash - 2);
        string namePart;
        if (user.Length >= 2 && user[0] == '.' && user[1] == '\\')
            namePart = user[2..];
        else if (user.IndexOf('\\', StringComparison.Ordinal) < 0)
            namePart = user;
        else
            return user;
        if (namePart.Length == 0) return user;
        return string.Concat(server.ToString(), "\\", namePart);
    }

    /// <param name="allowSystemCredentialPrompt">
    /// When true and both <paramref name="user"/> and <paramref name="password"/> are empty, passes
    /// <c>CONNECT_INTERACTIVE | CONNECT_PROMPT</c> so Windows may show its own sign-in UI (if present in this WinPE image).
    /// </param>
    internal static bool TryConnectDiskShare(string shareRoot, string? user, string? password, out string error,
        bool allowSystemCredentialPrompt = false)
    {
        error = "";
        var remote = (shareRoot ?? "").Trim().TrimEnd('\\', '/');
        if (remote.Length < 3 || !remote.StartsWith("\\\\", StringComparison.Ordinal))
        {
            error = "Not a UNC share root (expected \\\\server\\share).";
            return false;
        }

        _ = WNetCancelConnection2W(remote, 0, true);

        var nr = new NetResourceW
        {
            Type = ResourceTypeDisk,
            RemoteName = remote,
            LocalName = null,
            Provider = null,
            Comment = null
        };

        var u = string.IsNullOrWhiteSpace(user) ? null : NormalizeCredentialUserForWNet(remote, user);
        var p = string.IsNullOrEmpty(password) ? null : password;

        var flags = WNetFlagsForAttempt(u, p, allowSystemCredentialPrompt);

        var rc = WNetAddConnection2W(ref nr, p, u, flags);
        if (IsSuccessCode(rc))
            return true;

        if (rc == ErrorSessionCredentialConflict)
        {
            var serverOnly = GetServerUncPrefix(remote);
            if (!string.IsNullOrEmpty(serverOnly))
            {
                _ = WNetCancelConnection2W(serverOnly, 0, true);
                Thread.Sleep(50);
            }

            rc = WNetAddConnection2W(ref nr, p, u, flags);
            if (IsSuccessCode(rc))
                return true;
        }

        error = FormatWNetError(rc);
        return false;
    }

    private static int WNetFlagsForAttempt(string? user, string? password, bool allowSystemCredentialPrompt)
    {
        if (!allowSystemCredentialPrompt || user != null || password != null)
            return 0;
        return ConnectInteractive | ConnectPrompt;
    }

    private static string? GetServerUncPrefix(string shareRoot)
    {
        var slash = shareRoot.IndexOf('\\', 2);
        if (slash <= 0) return null;
        return shareRoot[..slash];
    }

    private static bool IsSuccessCode(int rc) =>
        rc is NoError or ErrorAlreadyAssigned or ErrorDeviceAlreadyRemembered;

    private static string FormatWNetError(int rc)
    {
        string baseMsg;
        try
        {
            baseMsg = new Win32Exception(rc).Message + $" (0x{rc:X})";
        }
        catch
        {
            baseMsg = $"Network error 0x{rc:X}";
        }

        // ERROR_BAD_NET_NAME: common in WinPE when the hostname does not resolve or the path is not \\server\share.
        if (rc == 67)
            return baseMsg
                   + " Try \\\\IP_address\\share if the server name fails (set DNS on the Network tab or use IPv4). "
                   + "Use only \\\\server\\share for Connect, not a path to a file.";
        if (rc == 53)
            return baseMsg + " Check that the share exists and the server is reachable (Network tab, ping).";
        if (rc == 1326)
            return baseMsg + " Wrong user name or password for the share.";
        if (rc == 1223)
            return baseMsg + " Sign-in was cancelled.";
        return baseMsg;
    }
}
#endif
