// ProcessLoopbackProbe.cs — проверка per-process loopback (WASAPI) на Windows 11.
// Снимает звук конкретного процесса через ActivateAudioInterfaceAsync + VAD\Process_Loopback
// и печатает RMS по окнам, чтобы можно было сравнить уровни до/после mute сессии.
//
// Сборка: csc /target:exe /platform:x64 /out:probe.exe ProcessLoopbackProbe.cs
// Запуск: probe.exe <pid> <секунды>

using System;
using System.Diagnostics;
using System.Runtime.InteropServices;
using System.Threading;

class ProcessLoopbackProbe
{
    const string VAD_PROCESS_LOOPBACK = "VAD\\Process_Loopback";
    const int AUDCLNT_SHAREMODE_SHARED = 0;
    const int AUDCLNT_STREAMFLAGS_LOOPBACK = 0x00020000;
    const int AUDCLNT_STREAMFLAGS_AUTOCONVERTPCM = unchecked((int)0x80000000);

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

    [DllImport("Mmdevapi.dll", ExactSpelling = true, PreserveSig = true)]
    static extern int ActivateAudioInterfaceAsync(
        [MarshalAs(UnmanagedType.LPWStr)] string deviceInterfacePath,
        ref Guid riid,
        IntPtr activationParams,
        IActivateAudioInterfaceCompletionHandler completionHandler,
        out IActivateAudioInterfaceAsyncOperation activationOperation);

    [ComImport, Guid("94EA2B94-E9CC-49E0-C0FF-EE64CA8F5B90"),
     InterfaceType(ComInterfaceType.InterfaceIsIUnknown)]
    interface IAgileObject { }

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
        if (args.Length < 2)
        {
            Console.WriteLine("usage: probe.exe <pid> <seconds>");
            return 2;
        }
        int pid = int.Parse(args[0]);
        double seconds = double.Parse(args[1], System.Globalization.CultureInfo.InvariantCulture);
        Console.WriteLine("apartment: " + Thread.CurrentThread.GetApartmentState());

        // --- AUDIOCLIENT_ACTIVATION_PARAMS (12 байт: type + pid + mode) ---
        IntPtr pParams = Marshal.AllocHGlobal(12);
        Marshal.WriteInt32(pParams, 0, 1);        // AUDIOCLIENT_ACTIVATION_TYPE_PROCESS_LOOPBACK
        Marshal.WriteInt32(pParams, 4, pid);      // TargetProcessId
        Marshal.WriteInt32(pParams, 8, 0);        // PROCESS_LOOPBACK_MODE_INCLUDE_TARGET_PROCESS_TREE

        // --- PROPVARIANT (VT_BLOB) ---
        IntPtr pProp = Marshal.AllocHGlobal(24);
        for (int i = 0; i < 24; i++) Marshal.WriteByte(pProp, i, 0);
        Marshal.WriteInt16(pProp, 0, 65);                 // VT_BLOB
        Marshal.WriteInt32(pProp, 8, 12);                 // cbSize
        Marshal.WriteIntPtr(pProp, 16, pParams);          // pBlobData

        Guid iid = new Guid("1CB9AD4C-DBFA-4C32-B178-C2F568A703B2"); // IID_IAudioClient
        var handler = new Handler();
        IActivateAudioInterfaceAsyncOperation asyncOp;
        int hr = ActivateAudioInterfaceAsync(VAD_PROCESS_LOOPBACK, ref iid, pProp, handler, out asyncOp);
        if (hr != 0)
        {
            Console.WriteLine("ActivateAudioInterfaceAsync failed: 0x" + hr.ToString("X8"));
            Console.WriteLine("(если 0x800401F3/0x80070057 — проверь Windows build >= 20348)");
            return 1;
        }
        if (!handler.Done.Wait(5000))
        {
            Console.WriteLine("activation timeout");
            return 1;
        }
        if (handler.Hr != 0)
        {
            Console.WriteLine("activation result: 0x" + handler.Hr.ToString("X8"));
            throw new COMException("activation failed", handler.Hr);
        }

        var client = (IAudioClient)handler.Iface;

        // 16-bit stereo 44.1k + AUTOCONVERTPCM: движок сам приведёт формат
        short channels = 2, blockAlign = 4, bits = 16;
        short cbSize = 0;
        IntPtr pFmt = Marshal.AllocHGlobal(18);
        Marshal.WriteInt16(pFmt, 0, 1);            // WAVE_FORMAT_PCM
        Marshal.WriteInt16(pFmt, 2, channels);
        Marshal.WriteInt32(pFmt, 4, 44100);
        Marshal.WriteInt32(pFmt, 8, 44100 * 4);
        Marshal.WriteInt16(pFmt, 12, blockAlign);
        Marshal.WriteInt16(pFmt, 14, bits);
        Marshal.WriteInt16(pFmt, 16, cbSize);

        hr = client.Initialize(AUDCLNT_SHAREMODE_SHARED,
            AUDCLNT_STREAMFLAGS_LOOPBACK | AUDCLNT_STREAMFLAGS_AUTOCONVERTPCM,
            0, 0, pFmt, IntPtr.Zero);
        if (hr != 0)
        {
            Console.WriteLine("Initialize failed: 0x" + hr.ToString("X8"));
            return 1;
        }

        Guid iidCap = new Guid("C8ADBD64-E71E-48a0-A4DE-185C395CD317");
        object capObj;
        hr = client.GetService(ref iidCap, out capObj);
        if (hr != 0)
        {
            Console.WriteLine("GetService failed: 0x" + hr.ToString("X8"));
            return 1;
        }
        var capture = (IAudioCaptureClient)capObj;

        hr = client.Start();
        if (hr != 0)
        {
            Console.WriteLine("Start failed: 0x" + hr.ToString("X8"));
            return 1;
        }

        Console.WriteLine("capturing pid=" + pid + " for " + seconds.ToString("0.0") + "s ...");

        var sw = Stopwatch.StartNew();
        double windowSum = 0;
        long windowSamples = 0;
        double windowStart = 0;
        double overallSum = 0, overallPeak = 0;
        long overallSamples = 0;
        int packets = 0;

        while (sw.Elapsed.TotalSeconds < seconds)
        {
            uint avail;
            while (capture.GetNextPacketSize(out avail) == 0 && avail > 0)
            {
                IntPtr pData;
                uint frames, flags;
                ulong dpos, qpos;
                if (capture.GetBuffer(out pData, out frames, out flags, out dpos, out qpos) != 0) break;
                if (frames > 0 && pData != IntPtr.Zero)
                {
                    for (int i = 0; i < frames * 2; i++)
                    {
                        short s = Marshal.ReadInt16(pData, i * 2);
                        double v = s / 32768.0;
                        windowSum += v * v;
                        overallSum += v * v;
                        double a = Math.Abs(v);
                        if (a > overallPeak) overallPeak = a;
                    }
                    windowSamples += frames * 2;
                    overallSamples += frames * 2;
                }
                capture.ReleaseBuffer(frames);
                packets++;
            }

            if (sw.Elapsed.TotalSeconds - windowStart >= 0.5)
            {
                double rms = windowSamples > 0 ? Math.Sqrt(windowSum / windowSamples) : 0;
                Console.WriteLine(string.Format("  t={0,4:0.0}s  RMS {1,7:0.0} dBFS  ({2} сэмплов)",
                    windowStart, rms > 0 ? 20 * Math.Log10(rms) : -120, windowSamples));
                windowSum = 0; windowSamples = 0; windowStart = sw.Elapsed.TotalSeconds;
            }
            Thread.Sleep(20);
        }

        client.Stop();
        double totalRms = overallSamples > 0 ? Math.Sqrt(overallSum / overallSamples) : 0;
        Console.WriteLine(string.Format("ИТОГО: RMS {0:0.0} dBFS, пик {1:0.0} dBFS, пакетов {2}, сэмплов {3}",
            totalRms > 0 ? 20 * Math.Log10(totalRms) : -120,
            overallPeak > 0 ? 20 * Math.Log10(overallPeak) : -120,
            packets, overallSamples));
        return totalRms > 1e-6 ? 0 : 3;
    }
}
