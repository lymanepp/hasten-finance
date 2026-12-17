# SPDX-License-Identifier: GPL-3.0-or-later
# Keeps a secret in Windows Credential Manager, for tools/feed. The secret
# is passed on standard input and returned on standard output, never as a
# command-line argument, which other programs can see.
#
#   credential.ps1 write <target>    secret on stdin; stored for this user, on this machine
#   credential.ps1 read <target>     secret on stdout; exit 2 if there is none
#   credential.ps1 exists <target>   exit 0 if stored, 2 if not
#   credential.ps1 delete <target>
param(
    [Parameter(Mandatory)][ValidateSet('write', 'read', 'exists', 'delete')][string]$Action,
    [Parameter(Mandatory)][string]$Target
)
$ErrorActionPreference = 'Stop'

Add-Type -TypeDefinition @"
using System;
using System.ComponentModel;
using System.Runtime.InteropServices;
using System.Text;

public static class HastenCredential {
    [StructLayout(LayoutKind.Sequential, CharSet = CharSet.Unicode)]
    struct Credential {
        public int Flags;
        public int Type;
        public string TargetName;
        public string Comment;
        public System.Runtime.InteropServices.ComTypes.FILETIME LastWritten;
        public int CredentialBlobSize;
        public IntPtr CredentialBlob;
        public int Persist;
        public int AttributeCount;
        public IntPtr Attributes;
        public string TargetAlias;
        public string UserName;
    }
    const int Generic = 1, LocalMachine = 2;

    [DllImport("advapi32.dll", CharSet = CharSet.Unicode, SetLastError = true)]
    static extern bool CredWrite(ref Credential credential, int flags);
    [DllImport("advapi32.dll", CharSet = CharSet.Unicode, SetLastError = true)]
    static extern bool CredRead(string target, int type, int flags, out IntPtr credential);
    [DllImport("advapi32.dll", CharSet = CharSet.Unicode, SetLastError = true)]
    static extern bool CredDelete(string target, int type, int flags);
    [DllImport("advapi32.dll")]
    static extern void CredFree(IntPtr buffer);

    public static void Write(string target, string secret) {
        byte[] bytes = Encoding.Unicode.GetBytes(secret);
        Credential credential = new Credential();
        credential.Type = Generic;
        credential.TargetName = target;
        credential.UserName = "hasten";
        credential.Persist = LocalMachine;
        credential.CredentialBlobSize = bytes.Length;
        credential.CredentialBlob = Marshal.AllocHGlobal(bytes.Length);
        try {
            Marshal.Copy(bytes, 0, credential.CredentialBlob, bytes.Length);
            if (!CredWrite(ref credential, 0))
                throw new Win32Exception();
        } finally {
            Marshal.Copy(new byte[bytes.Length], 0, credential.CredentialBlob, bytes.Length);
            Marshal.FreeHGlobal(credential.CredentialBlob);
            Array.Clear(bytes, 0, bytes.Length);
        }
    }

    public static string Read(string target) {
        IntPtr buffer;
        if (!CredRead(target, Generic, 0, out buffer))
            return null;
        try {
            Credential credential = (Credential)Marshal.PtrToStructure(buffer, typeof(Credential));
            return Marshal.PtrToStringUni(credential.CredentialBlob, credential.CredentialBlobSize / 2);
        } finally {
            CredFree(buffer);
        }
    }

    public static bool Delete(string target) {
        return CredDelete(target, Generic, 0);
    }
}
"@

switch ($Action) {
    'write' {
        $secret = [Console]::In.ReadToEnd().Trim()
        if (-not $secret) { throw 'Nothing to store.' }
        [HastenCredential]::Write($Target, $secret)
    }
    'read' {
        $secret = [HastenCredential]::Read($Target)
        if ($null -eq $secret) { exit 2 }
        [Console]::Out.Write($secret)
    }
    'exists' {
        if ($null -eq [HastenCredential]::Read($Target)) { exit 2 }
    }
    'delete' {
        [void][HastenCredential]::Delete($Target)
    }
}
