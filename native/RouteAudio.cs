// RouteAudio.cs — переключение устройства вывода для конкретного процесса.
// Использует внутренний WinRT-класс Windows.Media.Internal.AudioPolicyConfig
// (тот же, что применяет «Микшер громкости» Windows 11).
//
// Сборка: csc /target:exe /platform:x64 /out:route.exe RouteAudio.cs
// Запуск:  route.exe set <pid> <deviceId>
//          route.exe clear
//          route.exe get <pid>

using System;
using System.Runtime.InteropServices;

class RouteAudio
{
    [DllImport("combase.dll", ExactSpelling = true, PreserveSig = true)]
    static extern int RoGetActivationFactory(IntPtr activatableClassId, ref Guid iid,
        [MarshalAs(UnmanagedType.IUnknown)] out object factory);

    [DllImport("combase.dll", ExactSpelling = true, CharSet = CharSet.Unicode, PreserveSig = true)]
    static extern int WindowsCreateString(string src, int len, out IntPtr hstring);

    [DllImport("combase.dll", ExactSpelling = true, PreserveSig = true)]
    static extern int WindowsDeleteString(IntPtr hstring);

    // Vtable WinRT-интерфейса: 19 заглушек, затем Set, Get, Clear.
    [ComImport, Guid("ab3d4648-e242-459f-b02f-541c70306324"),
     InterfaceType((ComInterfaceType)3)]  // InterfaceIsIInspectable
    interface IAudioPolicyConfigFactory
    {
        int __incomplete__add_CtxVolumeChange();
        int __incomplete__remove_CtxVolumeChanged();
        int __incomplete__add_RingerVibrateStateChanged();
        int __incomplete__remove_RingerVibrateStateChange();
        int __incomplete__SetVolumeGroupGainForId();
        int __incomplete__GetVolumeGroupGainForId();
        int __incomplete__GetActiveVolumeGroupForEndpointId();
        int __incomplete__GetVolumeGroupsForEndpoint();
        int __incomplete__GetCurrentVolumeContext();
        int __incomplete__SetVolumeGroupMuteForId();
        int __incomplete__GetVolumeGroupMuteForId();
        int __incomplete__SetRingerVibrateState();
        int __incomplete__GetRingerVibrateState();
        int __incomplete__SetPreferredChatApplication();
        int __incomplete__ResetPreferredChatApplication();
        int __incomplete__GetPreferredChatApplication();
        int __incomplete__GetCurrentChatApplications();
        int __incomplete__add_ChatContextChanged();
        int __incomplete__remove_ChatContextChanged();

        [PreserveSig] int SetPersistedDefaultAudioEndpoint(uint processId, int flow, int role,
                                                           IntPtr deviceId);
        [PreserveSig] int GetPersistedDefaultAudioEndpoint(uint processId, int flow, int role,
                                                            [MarshalAs(UnmanagedType.HString)] out string deviceId);
        [PreserveSig] int ClearAllPersistedApplicationDefaultEndpoints();
    }

    static IAudioPolicyConfigFactory Factory()
    {
        const string className = "Windows.Media.Internal.AudioPolicyConfig";
        IntPtr hstr;
        int hr = WindowsCreateString(className, className.Length, out hstr);
        if (hr != 0) throw new COMException("WindowsCreateString", hr);
        try
        {
            Guid iid = typeof(IAudioPolicyConfigFactory).GUID;
            object obj;
            hr = RoGetActivationFactory(hstr, ref iid, out obj);
            if (hr != 0) throw new COMException("RoGetActivationFactory", hr);
            return (IAudioPolicyConfigFactory)obj;
        }
        finally
        {
            WindowsDeleteString(hstr);
        }
    }

    static int Main(string[] args)
    {
        if (args.Length < 1)
        {
            Console.Error.WriteLine("usage: route.exe set <pid> <deviceId> | get <pid> | clear");
            return 2;
        }

        try
        {
            var factory = Factory();
            switch (args[0].ToLowerInvariant())
            {
                case "set":
                {
                    uint pid = uint.Parse(args[1]);
                    string devId = args[2];
                    int flow = args.Length > 3 ? int.Parse(args[3]) : 0;
                    int role = args.Length > 4 ? int.Parse(args[4]) : 1;
                    // Native API wants the PnP device interface path, not the
                    // bare MMDevice id returned by IMMDevice::GetId().
                    const string token = @"\\?\SWD#MMDEVAPI#";
                    const string renderSuffix = "#{e6327cad-dcec-4949-ae8a-991e976a79d2}";
                    const string captureSuffix = "#{2eef81be-33fa-4800-9670-1cd474972c3f}";
                    if (!devId.StartsWith(token, StringComparison.OrdinalIgnoreCase)) {
                        devId = token + devId + (flow == 0 ? renderSuffix : captureSuffix);
                    }
                    IntPtr hdev;
                    int hr = WindowsCreateString(devId, devId.Length, out hdev);
                    if (hr != 0)
                    {
                        Console.Error.WriteLine("WindowsCreateString(device): 0x" + hr.ToString("X8"));
                        return 1;
                    }
                    try
                    {
                        hr = factory.SetPersistedDefaultAudioEndpoint(pid, flow, role, hdev);
                        Console.WriteLine("set pid=" + pid + " flow=" + flow + " role=" + role +
                                          " -> " + devId + " : 0x" + hr.ToString("X8"));
                        return hr == 0 ? 0 : 1;
                    }
                    finally { WindowsDeleteString(hdev); }
                }
                case "get":
                {
                    uint pid = uint.Parse(args[1]);
                    string dev;
                    int hr = factory.GetPersistedDefaultAudioEndpoint(pid, 0, 1, out dev);
                    if (!string.IsNullOrEmpty(dev)) {
                        const string token = @"\\?\SWD#MMDEVAPI#";
                        int at = dev.IndexOf(token, StringComparison.OrdinalIgnoreCase);
                        if (at >= 0) dev = dev.Substring(at + token.Length);
                        int suffix = dev.IndexOf("#{e6327cad", StringComparison.OrdinalIgnoreCase);
                        if (suffix >= 0) dev = dev.Substring(0, suffix);
                    }
                    Console.WriteLine("get pid=" + pid + " : 0x" + hr.ToString("X8") + " -> " + dev);
                    return hr == 0 ? 0 : 1;
                }
                case "clear":
                {
                    uint pid = uint.Parse(args[1]);
                    int flow = args.Length > 2 ? int.Parse(args[2]) : 0;
                    int role = args.Length > 3 ? int.Parse(args[3]) : -1;
                    int firstFailure = 0;
                    bool any = false;
                    for (int r = 0; r < 3; ++r) {
                        if (role >= 0 && r != role) continue;
                        int rhr = factory.SetPersistedDefaultAudioEndpoint(pid, flow, r, IntPtr.Zero);
                        if (rhr == 0) any = true;
                        else if (firstFailure == 0) firstFailure = rhr;
                    }
                    Console.WriteLine("clear pid=" + pid + " flow=" + flow + " : 0x" +
                                      (any ? 0 : firstFailure).ToString("X8"));
                    return any ? 0 : 1;
                }
                case "clearall":
                {
                    int hr = factory.ClearAllPersistedApplicationDefaultEndpoints();
                    Console.WriteLine("clearall : 0x" + hr.ToString("X8"));
                    return hr == 0 ? 0 : 1;
                }
                default:
                    Console.Error.WriteLine("unknown command");
                    return 2;
            }
        }
        catch (Exception exc)
        {
            Console.Error.WriteLine("ошибка: " + exc.Message);
            return 1;
        }
    }
}
