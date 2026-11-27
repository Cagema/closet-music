// CaptureStream.cs — непрерывный перехват звука процесса в stdout (raw PCM).
// Формат на выходе: signed 16-bit little-endian, stereo, 44100 Hz.
//
// Сборка: csc /target:exe /platform:x64 /out:capture.exe CaptureStream.cs
// Запуск: capture.exe <pid> [секунды]  > audio.raw
//
// stdio: сырые сэмплы идут в stdout, служебные сообщения — в stderr.

using System;
using System.Diagnostics;
using System.IO;
using System.Runtime.InteropServices;
using System.Threading;

class CaptureStream
{
    const string VAD_PROCESS_LOOPBACK = "VAD\\Process_Loopback";
    const int AUDCLNT_SHAREMODE_SHARED = 0;
    const int AUDCLNT_STREAMFLAGS_LOOPBACK = 0x00020000;
    const int AUDCLNT_STREAMFLAGS_AUTOCONVERTPCM = unchecked((int)0x80000000);
    const int SAMPLE_RATE = 44100;
    const int CHANNELS = 2;
    const int BLOCK_ALIGN = 8; // 32-bit float stereo

    [ComImport, Guid("1CB9AD4C-DBFA-4C32-B178-C2F568A703B2"),
     InterfaceType(ComInterfaceType.InterfaceIsIUnknown)]
    interface IAudioClient
    {
        [PreserveSig] int Initialize(int shareMode, int streamFlags, long hnsBufferDuration,
                                     long hnsPeriodicity, IntPtr pFormat, IntPtr audioSessionGuid);
        [PreserveSig] int GetBufferSize(out uint frames);
        [PreserveSig] int GetStreamLatency(out long latency);
        [PreserveSig] int GetCurrentPadding(out uint padding);
        [PreserveSig] int IsFormatSupported(int share, IntPtr pFormat, out IntPtr closest);
        [PreserveSig] int GetMixFormat(out IntPtr format);
        [PreserveSig] int GetDevicePeriod(out long def, out long min);
        [PreserveSig] int Start();
        [PreserveSig] int Stop();
        [PreserveSig] int Reset();
        [PreserveSig] int SetEventHandle(IntPtr handle);
        [PreserveSig] int GetService(ref Guid iid, [MarshalAs(UnmanagedType.IUnknown)] out object svc);
    }

    [ComImport, Guid("C8ADBD64-E71E-48a0-A4DE-185C395CD317"),
     InterfaceType(ComInterfaceType.InterfaceIsIUnknown)]
    interface IAudioCaptureClient
    {
        [PreserveSig] int GetBuffer(out IntPtr data, out uint frames, out uint flags,
                                    out ulong devicePos, out ulong qpcPos);
        [PreserveSig] int ReleaseBuffer(uint frames);
        [PreserveSig] int GetNextPacketSize(out uint frames);
    }

    [ComImport, Guid("41D949AB-9862-444A-80F6-C261334DA5EB"),
     InterfaceType(ComInterfaceType.InterfaceIsIUnknown)]
    interface IActivateAudioInterfaceCompletionHandler
    {
        [PreserveSig] int ActivateCompleted(IActivateAudioInterfaceAsyncOperation op);
    }

    [ComImport, Guid("72A22D78-CDE4-431D-B8CC-843A71199B6D"),
     InterfaceType(ComInterfaceType.InterfaceIsIUnknown)]
    interface IActivateAudioInterfaceAsyncOperation
    {
        [PreserveSig] int GetActivateResult(out int activateResult,
            [MarshalAs(UnmanagedType.IUnknown)] out object activatedInterface);
    }

    // Обработчик обязан быть agile, иначе E_ILLEGAL_METHOD_CALL.
    [ComImport, Guid("94EA2B94-E9CC-49E0-C0FF-EE64CA8F5B90"),
     InterfaceType(ComInterfaceType.InterfaceIsIUnknown)]
    interface IAgileObject { }

    [DllImport("Mmdevapi.dll", ExactSpelling = true, PreserveSig = true)]
    static extern int ActivateAudioInterfaceAsync(
        [MarshalAs(UnmanagedType.LPWStr)] string deviceInterfacePath,
        ref Guid riid,
        IntPtr activationParams,
        IActivateAudioInterfaceCompletionHandler completionHandler,
        out IActivateAudioInterfaceAsyncOperation activationOperation);

    class Handler : IActivateAudioInterfaceCompletionHandler, IAgileObject
    {
        public readonly ManualResetEventSlim Done = new ManualResetEventSlim(false);
        public int Hr = -1;
        public object Iface;

        public int ActivateCompleted(IActivateAudioInterfaceAsyncOperation op)
        {
            int hrActivate = -1;
            object iface = null;
            int hr = op.GetActivateResult(out hrActivate, out iface);
            Hr = hr == 0 ? hrActivate : hr;
            Iface = iface;
            Done.Set();
            return 0;
        }
    }

    [MTAThread]
    static int Main(string[] args)
    {
        if (args.Length < 1)
        {
            Console.Error.WriteLine("usage: capture.exe <pid> [seconds]");
            return 2;
        }
        int pid = int.Parse(args[0]);
        double seconds = args.Length > 1 ? double.Parse(args[1], System.Globalization.CultureInfo.InvariantCulture) : 0;

        IntPtr pParams = Marshal.AllocHGlobal(12);
        Marshal.WriteInt32(pParams, 0, 1);   // PROCESS_LOOPBACK
        Marshal.WriteInt32(pParams, 4, pid); // TargetProcessId
        Marshal.WriteInt32(pParams, 8, 0);   // INCLUDE_TARGET_PROCESS_TREE

        IntPtr pProp = Marshal.AllocHGlobal(24);
        for (int i = 0; i < 24; i++) Marshal.WriteByte(pProp, i, 0);
        Marshal.WriteInt16(pProp, 0, 65);        // VT_BLOB
        Marshal.WriteInt32(pProp, 8, 12);        // cbSize
        Marshal.WriteIntPtr(pProp, 16, pParams);

        Guid iid = new Guid("1CB9AD4C-DBFA-4C32-B178-C2F568A703B2");
        var handler = new Handler();
        IActivateAudioInterfaceAsyncOperation asyncOp;
        int hr = ActivateAudioInterfaceAsync(VAD_PROCESS_LOOPBACK, ref iid, pProp, handler, out asyncOp);
        if (hr != 0)
        {
            Console.Error.WriteLine("ActivateAudioInterfaceAsync: 0x" + hr.ToString("X8"));
            return 1;
        }
        if (!handler.Done.Wait(5000) || handler.Hr != 0)
        {
            Console.Error.WriteLine("activation failed: 0x" + handler.Hr.ToString("X8"));
            return 1;
        }

        var client = (IAudioClient)handler.Iface;

        // WAVEFORMATEXTENSIBLE, 32-bit float: тихий источник не теряет разрядность
        // при последующем усилении.
        IntPtr pFmt = Marshal.AllocHGlobal(40);
        for (int i = 0; i < 40; i++) Marshal.WriteByte(pFmt, i, 0);
        Marshal.WriteInt16(pFmt, 0, unchecked((short)0xFFFE)); // WAVE_FORMAT_EXTENSIBLE
        Marshal.WriteInt16(pFmt, 2, CHANNELS);
        Marshal.WriteInt32(pFmt, 4, SAMPLE_RATE);
        Marshal.WriteInt32(pFmt, 8, SAMPLE_RATE * BLOCK_ALIGN);
        Marshal.WriteInt16(pFmt, 12, BLOCK_ALIGN);
        Marshal.WriteInt16(pFmt, 14, 32);                     // wBitsPerSample
        Marshal.WriteInt16(pFmt, 16, 22);                     // cbSize
        Marshal.WriteInt16(pFmt, 18, 32);                     // wValidBitsPerSample
        Marshal.WriteInt32(pFmt, 20, 3);                      // FL | FR
        // KSDATAFORMAT_SUBTYPE_IEEE_FLOAT
        byte[] floatGuid = { 0x03, 0x00, 0x00, 0x00, 0x00, 0x00, 0x10, 0x00,
                             0x80, 0x00, 0x00, 0xAA, 0x00, 0x38, 0x9B, 0x71 };
        for (int i = 0; i < 16; i++) Marshal.WriteByte(pFmt, 24 + i, floatGuid[i]);

        hr = client.Initialize(AUDCLNT_SHAREMODE_SHARED,
            AUDCLNT_STREAMFLAGS_LOOPBACK | AUDCLNT_STREAMFLAGS_AUTOCONVERTPCM,
            0, 0, pFmt, IntPtr.Zero);
        if (hr != 0)
        {
            Console.Error.WriteLine("Initialize: 0x" + hr.ToString("X8"));
            return 1;
        }

        Guid iidCap = new Guid("C8ADBD64-E71E-48a0-A4DE-185C395CD317");
        object capObj;
        hr = client.GetService(ref iidCap, out capObj);
        if (hr != 0)
        {
            Console.Error.WriteLine("GetService: 0x" + hr.ToString("X8"));
            return 1;
        }
        var capture = (IAudioCaptureClient)capObj;

        hr = client.Start();
        if (hr != 0)
        {
            Console.Error.WriteLine("Start: 0x" + hr.ToString("X8"));
            return 1;
        }

        Console.Error.WriteLine("capture: pid=" + pid + " 44100/float32/2");
        Console.Error.Flush();

        Stream stdout = Console.OpenStandardOutput();
        byte[] buffer = new byte[BLOCK_ALIGN * 8192];
        var sw = Stopwatch.StartNew();
        long totalFrames = 0;

        try
        {
            while (seconds <= 0 || sw.Elapsed.TotalSeconds < seconds)
            {
                bool got = false;
                uint avail;
                while (capture.GetNextPacketSize(out avail) == 0 && avail > 0)
                {
                    IntPtr pData;
                    uint frames, flags;
                    ulong dpos, qpos;
                    if (capture.GetBuffer(out pData, out frames, out flags, out dpos, out qpos) != 0) break;
                    if (frames > 0 && pData != IntPtr.Zero)
                    {
                        int bytes = (int)frames * BLOCK_ALIGN;
                        if (bytes > buffer.Length)
                        {
                            buffer = new byte[bytes];
                        }
                        Marshal.Copy(pData, buffer, 0, bytes);
                        stdout.Write(buffer, 0, bytes);
                        totalFrames += frames;
                        got = true;
                    }
                    capture.ReleaseBuffer(frames);
                }
                if (got)
                {
                    stdout.Flush();
                }
                else
                {
                    Thread.Sleep(8);
                }
            }
        }
        catch (IOException)
        {
            // читатель закрыл пайп — штатный выход
        }

        try { client.Stop(); } catch { }
        Console.Error.WriteLine("capture: done, frames=" + totalFrames);
        return 0;
    }
}
