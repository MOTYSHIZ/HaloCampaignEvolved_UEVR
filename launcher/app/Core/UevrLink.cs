using System;
using System.IO.MemoryMappedFiles;
using System.Runtime.InteropServices;

namespace HaloCEVR {
    // UEVR's "UnrealVRMod" shared memory: says which game it runs in, and takes a few commands. The layout and the
    // messages are UEVR's own (UEVRSharedMemory.cs in praydog/uevr-frontend).
    static class UevrLink {
        [StructLayout(LayoutKind.Sequential, CharSet = CharSet.Unicode, Pack = 1)]
        public struct Data {
            [MarshalAs(UnmanagedType.ByValTStr, SizeConst = 260)]
            public string Path;
            public int Pid;
            public int MainThreadId;
            public int CommandThreadId;
            [MarshalAs(UnmanagedType.I1)]
            public bool SignalFrontendConfigSetup;
        }

        public enum Command { ReloadConfig, ConfigSetupAcknowledged, Quit }

        public static Data? Read() {
            try {
                using var mapping = MemoryMappedFile.OpenExisting("UnrealVRMod", MemoryMappedFileRights.Read);
                using var view = mapping.CreateViewAccessor(0, 0, MemoryMappedFileAccess.Read);
                var raw = new byte[Marshal.SizeOf<Data>()];
                view.ReadArray(0, raw, 0, raw.Length);
                var pinned = GCHandle.Alloc(raw, GCHandleType.Pinned);

                try {
                    return Marshal.PtrToStructure<Data>(pinned.AddrOfPinnedObject());
                } finally {
                    pinned.Free();
                }
            } catch (Exception ex) when (ex is System.IO.IOException or UnauthorizedAccessException) {
                return null; // UEVR is not running
            }
        }

        public static void Send(Command command) {
            if (Read() is { CommandThreadId: not 0 } data) {
                PostThreadMessage((uint)data.CommandThreadId, 0x400 /* WM_USER */, (IntPtr)0x4F4D5256 /* "VRMO" */, (IntPtr)(int)command);
            }
        }

        [DllImport("user32.dll", SetLastError = true)]
        static extern bool PostThreadMessage(uint threadId, uint message, IntPtr wParam, IntPtr lParam);
    }
}
