param(
    [int]$Index = -1,
    [switch]$RawInput,
    [switch]$UntilComboReleased,
    [string]$RawInputTarget = 'VID_046D&PID_C08B&MI_00',
    [string]$LogPath = '',
    [ValidateRange(5, 180)]
    [int]$Seconds = 60
)

$ErrorActionPreference = 'Stop'

# Uses only Windows' built-in SetupAPI and HID APIs. No driver, service, or
# third-party package is installed. First run lists HID mouse collections;
# choose one with -Index to watch its raw input reports.
Add-Type -ReferencedAssemblies @('System.Windows.Forms', 'System.Drawing') -TypeDefinition @'
using System;
using System.Collections.Generic;
using System.IO;
using System.Runtime.InteropServices;
using System.Text;
using System.Threading;
using System.Windows.Forms;
using Microsoft.Win32.SafeHandles;

public sealed class HidMouseInfo
{
    public int Index;
    public string Path;
    public ushort Vid;
    public ushort Pid;
    public ushort Version;
    public ushort UsagePage;
    public ushort Usage;
    public ushort InputReportBytes;
    public string Product;
    public bool IsMouse { get { return UsagePage == 0x01 && Usage == 0x02; } }
}

public static class MouseProbeNative
{
    private const uint DIGCF_PRESENT = 0x00000002;
    private const uint DIGCF_DEVICEINTERFACE = 0x00000010;
    private const uint GENERIC_READ = 0x80000000;
    private const uint FILE_SHARE_READ = 0x00000001;
    private const uint FILE_SHARE_WRITE = 0x00000002;
    private const uint OPEN_EXISTING = 3;
    private const int ERROR_INSUFFICIENT_BUFFER = 122;

    [StructLayout(LayoutKind.Sequential)]
    private struct SP_DEVICE_INTERFACE_DATA
    {
        public int cbSize;
        public Guid InterfaceClassGuid;
        public int Flags;
        public IntPtr Reserved;
    }

    [StructLayout(LayoutKind.Sequential)]
    private struct HIDD_ATTRIBUTES
    {
        public int Size;
        public ushort VendorID;
        public ushort ProductID;
        public ushort VersionNumber;
    }

    [StructLayout(LayoutKind.Sequential)]
    private struct HIDP_CAPS
    {
        public ushort Usage;
        public ushort UsagePage;
        public ushort InputReportByteLength;
        public ushort OutputReportByteLength;
        public ushort FeatureReportByteLength;
        [MarshalAs(UnmanagedType.ByValArray, SizeConst = 17)]
        public ushort[] Reserved;
        public ushort NumberLinkCollectionNodes;
        public ushort NumberInputButtonCaps;
        public ushort NumberInputValueCaps;
        public ushort NumberInputDataIndices;
        public ushort NumberOutputButtonCaps;
        public ushort NumberOutputValueCaps;
        public ushort NumberOutputDataIndices;
        public ushort NumberFeatureButtonCaps;
        public ushort NumberFeatureValueCaps;
        public ushort NumberFeatureDataIndices;
    }

    [DllImport("hid.dll")]
    private static extern void HidD_GetHidGuid(out Guid hidGuid);

    [DllImport("hid.dll", SetLastError = true)]
    [return: MarshalAs(UnmanagedType.Bool)]
    private static extern bool HidD_GetAttributes(SafeFileHandle deviceObject, ref HIDD_ATTRIBUTES attributes);

    [DllImport("hid.dll", SetLastError = true)]
    [return: MarshalAs(UnmanagedType.Bool)]
    private static extern bool HidD_GetPreparsedData(SafeFileHandle deviceObject, out IntPtr preparsedData);

    [DllImport("hid.dll")]
    private static extern int HidP_GetCaps(IntPtr preparsedData, out HIDP_CAPS capabilities);

    [DllImport("hid.dll")]
    [return: MarshalAs(UnmanagedType.Bool)]
    private static extern bool HidD_FreePreparsedData(IntPtr preparsedData);

    [DllImport("hid.dll", CharSet = CharSet.Unicode, SetLastError = true)]
    [return: MarshalAs(UnmanagedType.Bool)]
    private static extern bool HidD_GetProductString(SafeFileHandle deviceObject, IntPtr buffer, int bufferLength);

    [DllImport("setupapi.dll", SetLastError = true)]
    private static extern IntPtr SetupDiGetClassDevs(ref Guid classGuid, IntPtr enumerator, IntPtr hwndParent, uint flags);

    [DllImport("setupapi.dll", SetLastError = true)]
    [return: MarshalAs(UnmanagedType.Bool)]
    private static extern bool SetupDiEnumDeviceInterfaces(IntPtr deviceInfoSet, IntPtr deviceInfoData, ref Guid interfaceClassGuid, int memberIndex, ref SP_DEVICE_INTERFACE_DATA deviceInterfaceData);

    [DllImport("setupapi.dll", CharSet = CharSet.Auto, SetLastError = true)]
    [return: MarshalAs(UnmanagedType.Bool)]
    private static extern bool SetupDiGetDeviceInterfaceDetail(IntPtr deviceInfoSet, ref SP_DEVICE_INTERFACE_DATA deviceInterfaceData, IntPtr deviceInterfaceDetailData, int deviceInterfaceDetailDataSize, out int requiredSize, IntPtr deviceInfoData);

    [DllImport("setupapi.dll", SetLastError = true)]
    [return: MarshalAs(UnmanagedType.Bool)]
    private static extern bool SetupDiDestroyDeviceInfoList(IntPtr deviceInfoSet);

    [DllImport("kernel32.dll", CharSet = CharSet.Unicode, SetLastError = true)]
    private static extern SafeFileHandle CreateFile(string fileName, uint desiredAccess, uint shareMode, IntPtr securityAttributes, uint creationDisposition, uint flagsAndAttributes, IntPtr templateFile);

    private static string ProductName(SafeFileHandle handle)
    {
        IntPtr buffer = Marshal.AllocHGlobal(256);
        try {
            return HidD_GetProductString(handle, buffer, 256) ? Marshal.PtrToStringUni(buffer) : "";
        } finally {
            Marshal.FreeHGlobal(buffer);
        }
    }

    private static HidMouseInfo ReadInfo(int index, string path)
    {
        using (SafeFileHandle handle = CreateFile(path, GENERIC_READ, FILE_SHARE_READ | FILE_SHARE_WRITE, IntPtr.Zero, OPEN_EXISTING, 0, IntPtr.Zero)) {
            if (handle.IsInvalid) return null;
            HIDD_ATTRIBUTES attributes = new HIDD_ATTRIBUTES();
            attributes.Size = Marshal.SizeOf(typeof(HIDD_ATTRIBUTES));
            if (!HidD_GetAttributes(handle, ref attributes)) return null;

            IntPtr preparsed;
            if (!HidD_GetPreparsedData(handle, out preparsed)) return null;
            try {
                HIDP_CAPS caps;
                // HIDP_STATUS_SUCCESS is 0x00110000 (not the Win32 value 0).
                if (HidP_GetCaps(preparsed, out caps) != 0x00110000) return null;
                return new HidMouseInfo {
                    Index = index, Path = path, Vid = attributes.VendorID, Pid = attributes.ProductID,
                    Version = attributes.VersionNumber, UsagePage = caps.UsagePage, Usage = caps.Usage,
                    InputReportBytes = caps.InputReportByteLength, Product = ProductName(handle)
                };
            } finally {
                HidD_FreePreparsedData(preparsed);
            }
        }
    }

    public static HidMouseInfo[] Enumerate()
    {
        Guid hidGuid;
        HidD_GetHidGuid(out hidGuid);
        IntPtr deviceInfoSet = SetupDiGetClassDevs(ref hidGuid, IntPtr.Zero, IntPtr.Zero, DIGCF_PRESENT | DIGCF_DEVICEINTERFACE);
        if (deviceInfoSet == new IntPtr(-1)) throw new IOException("SetupAPI could not enumerate HID devices.");
        List<HidMouseInfo> results = new List<HidMouseInfo>();
        try {
            for (int index = 0; ; index++) {
                SP_DEVICE_INTERFACE_DATA interfaceData = new SP_DEVICE_INTERFACE_DATA();
                interfaceData.cbSize = Marshal.SizeOf(typeof(SP_DEVICE_INTERFACE_DATA));
                if (!SetupDiEnumDeviceInterfaces(deviceInfoSet, IntPtr.Zero, ref hidGuid, index, ref interfaceData)) {
                    if (Marshal.GetLastWin32Error() == 259) break;
                    continue;
                }
                int required;
                SetupDiGetDeviceInterfaceDetail(deviceInfoSet, ref interfaceData, IntPtr.Zero, 0, out required, IntPtr.Zero);
                if (required <= 0 || Marshal.GetLastWin32Error() != ERROR_INSUFFICIENT_BUFFER) continue;
                IntPtr detail = Marshal.AllocHGlobal(required);
                try {
                    Marshal.WriteInt32(detail, IntPtr.Size == 8 ? 8 : 6);
                    if (!SetupDiGetDeviceInterfaceDetail(deviceInfoSet, ref interfaceData, detail, required, out required, IntPtr.Zero)) continue;
                    string path = Marshal.PtrToStringUni(IntPtr.Add(detail, 4));
                    HidMouseInfo info = ReadInfo(index, path);
                    if (info != null) results.Add(info);
                } finally {
                    Marshal.FreeHGlobal(detail);
                }
            }
        } finally {
            SetupDiDestroyDeviceInfoList(deviceInfoSet);
        }
        return results.ToArray();
    }

    public static void Capture(HidMouseInfo info)
    {
        SafeFileHandle handle = CreateFile(info.Path, GENERIC_READ, FILE_SHARE_READ | FILE_SHARE_WRITE, IntPtr.Zero, OPEN_EXISTING, 0, IntPtr.Zero);
        if (handle.IsInvalid) throw new IOException("Cannot open the selected HID collection for input. Win32 error " + Marshal.GetLastWin32Error());
        using (handle)
        using (FileStream input = new FileStream(handle, FileAccess.Read, info.InputReportBytes, false)) {
            byte[] report = new byte[info.InputReportBytes];
            Console.WriteLine("Listening to raw reports. Move or click the mouse; press Ctrl+C to stop.");
            while (true) {
                int count = input.Read(report, 0, report.Length);
                if (count <= 0) continue;
                Console.Write(DateTime.Now.ToString("HH:mm:ss.fff") + "  [" + count + "] ");
                for (int i = 0; i < count; i++) Console.Write(report[i].ToString("X2") + (i + 1 == count ? "" : " "));
                Console.WriteLine();
            }
        }
    }
}

public sealed class RawMouseWatcher : NativeWindow, IDisposable
{
    private const int WM_INPUT = 0x00FF;
    private const uint RID_INPUT = 0x10000003;
    private const uint RIDI_DEVICENAME = 0x20000007;
    private const uint RIM_TYPEMOUSE = 0;
    private const uint RIM_TYPEKEYBOARD = 1;
    private const uint RIM_TYPEHID = 2;
    private const uint RIDEV_INPUTSINK = 0x00000100;
    private const ushort RI_MOUSE_LEFT_BUTTON_DOWN = 0x0001;
    private const ushort RI_MOUSE_LEFT_BUTTON_UP = 0x0002;
    private const ushort RI_MOUSE_RIGHT_BUTTON_DOWN = 0x0004;
    private const ushort RI_MOUSE_RIGHT_BUTTON_UP = 0x0008;
    private readonly string deviceNeedle;
    private readonly StreamWriter log;
    private readonly bool untilComboReleased;
    private ushort buttonState;
    private bool comboStarted;
    private bool comboFinished;

    [StructLayout(LayoutKind.Sequential)]
    private struct RAWINPUTDEVICE
    {
        public ushort usUsagePage;
        public ushort usUsage;
        public uint dwFlags;
        public IntPtr hwndTarget;
    }

    [StructLayout(LayoutKind.Sequential)]
    private struct RAWINPUTHEADER
    {
        public uint dwType;
        public uint dwSize;
        public IntPtr hDevice;
        public IntPtr wParam;
    }

    [StructLayout(LayoutKind.Explicit)]
    private struct RAWMOUSEBUTTONS
    {
        [FieldOffset(0)] public uint ulButtons;
        [FieldOffset(0)] public ushort usButtonFlags;
        [FieldOffset(2)] public ushort usButtonData;
    }

    [StructLayout(LayoutKind.Sequential)]
    private struct RAWMOUSE
    {
        public ushort usFlags;
        public RAWMOUSEBUTTONS buttons;
        public uint ulRawButtons;
        public int lLastX;
        public int lLastY;
        public uint ulExtraInformation;
    }

    [StructLayout(LayoutKind.Sequential)]
    private struct RAWINPUT
    {
        public RAWINPUTHEADER header;
        public RAWMOUSE mouse;
    }

    [DllImport("user32.dll", SetLastError = true)]
    [return: MarshalAs(UnmanagedType.Bool)]
    private static extern bool RegisterRawInputDevices(RAWINPUTDEVICE[] rawInputDevices, uint numDevices, uint size);

    [DllImport("user32.dll", SetLastError = true)]
    private static extern uint GetRawInputData(IntPtr rawInput, uint command, IntPtr data, ref uint size, uint headerSize);

    [DllImport("user32.dll", SetLastError = true)]
    private static extern uint GetRawInputDeviceList(
        [In, Out] RAWINPUTDEVICELIST[] devices, ref uint deviceCount,
        uint deviceSize);

    [DllImport("user32.dll", CharSet = CharSet.Unicode, SetLastError = true)]
    private static extern uint GetRawInputDeviceInfo(IntPtr device, uint command, StringBuilder data, ref uint size);

    [DllImport("kernel32.dll")]
    private static extern ulong GetTickCount64();

    private void PrintMatchingDevices()
    {
        uint count = 0;
        GetRawInputDeviceList(null, ref count,
            (uint)Marshal.SizeOf(typeof(RAWINPUTDEVICELIST)));
        if (count == 0) return;
        RAWINPUTDEVICELIST[] devices = new RAWINPUTDEVICELIST[count];
        if (GetRawInputDeviceList(devices, ref count,
                (uint)Marshal.SizeOf(typeof(RAWINPUTDEVICELIST))) == uint.MaxValue) return;
        for (int index = 0; index < count; index++) {
            string name = DeviceName(devices[index].hDevice);
            if (deviceNeedle.Length == 0 || name.ToUpperInvariant().Contains(deviceNeedle)) {
                string type = devices[index].dwType == RIM_TYPEMOUSE ? "mouse" :
                    (devices[index].dwType == RIM_TYPEKEYBOARD ? "keyboard" :
                    (devices[index].dwType == RIM_TYPEHID ? "hid" : "other"));
                Console.WriteLine("Raw input device ({0}): {1}", type, name);
            }
        }
    }

    public RawMouseWatcher(string vidPid, string logPath, bool stopAfterCombo)
    {
        deviceNeedle = (vidPid ?? "").ToUpperInvariant();
        untilComboReleased = stopAfterCombo;
        log = string.IsNullOrWhiteSpace(logPath)
            ? null
            : new StreamWriter(logPath, false, new UTF8Encoding(false)) { AutoFlush = true };
        if (log != null) {
            log.WriteLine("timestamp_local,tick_ms,device_path,dx,dy,button_flags,button_data,raw_buttons");
        }
        PrintMatchingDevices();
        CreateParams parameters = new CreateParams();
        parameters.Caption = "Peripheral Manager Raw Mouse Probe";
        CreateHandle(parameters);
        RAWINPUTDEVICE[] devices = { new RAWINPUTDEVICE {
            usUsagePage = 0x01, usUsage = 0x02, dwFlags = RIDEV_INPUTSINK, hwndTarget = Handle
        }};
        if (!RegisterRawInputDevices(devices, 1, (uint)Marshal.SizeOf(typeof(RAWINPUTDEVICE)))) {
            throw new IOException("RegisterRawInputDevices failed: " + Marshal.GetLastWin32Error());
        }
    }

    private bool ShouldRecord(ushort flags)
    {
        if ((flags & RI_MOUSE_LEFT_BUTTON_DOWN) != 0) buttonState |= 0x01;
        if ((flags & RI_MOUSE_LEFT_BUTTON_UP) != 0) buttonState = (ushort)(buttonState & ~0x01);
        if ((flags & RI_MOUSE_RIGHT_BUTTON_DOWN) != 0) buttonState |= 0x02;
        if ((flags & RI_MOUSE_RIGHT_BUTTON_UP) != 0) buttonState = (ushort)(buttonState & ~0x02);
        if (!comboStarted && (buttonState & 0x03) == 0x03) {
            comboStarted = true;
            Console.WriteLine("COMBO_START: RMB+LMB pressed");
        }
        if (!comboStarted) return !untilComboReleased;
        if ((buttonState & 0x03) == 0) comboFinished = true;
        return true;
    }

    private static string DeviceName(IntPtr device)
    {
        uint chars = 0;
        GetRawInputDeviceInfo(device, RIDI_DEVICENAME, null, ref chars);
        if (chars == 0) return "";
        StringBuilder name = new StringBuilder((int)chars);
        return GetRawInputDeviceInfo(device, RIDI_DEVICENAME, name, ref chars) == uint.MaxValue ? "" : name.ToString();
    }

    protected override void WndProc(ref Message message)
    {
        if (message.Msg == WM_INPUT) {
            uint bytes = 0;
            uint headerSize = (uint)Marshal.SizeOf(typeof(RAWINPUTHEADER));
            if (GetRawInputData(message.LParam, RID_INPUT, IntPtr.Zero, ref bytes, headerSize) == 0 && bytes > 0) {
                IntPtr buffer = Marshal.AllocHGlobal((int)bytes);
                try {
                    if (GetRawInputData(message.LParam, RID_INPUT, buffer, ref bytes, headerSize) == bytes) {
                        RAWINPUT input = (RAWINPUT)Marshal.PtrToStructure(buffer, typeof(RAWINPUT));
                        string name = DeviceName(input.header.hDevice).ToUpperInvariant();
                        if (deviceNeedle.Length == 0 || name.Contains(deviceNeedle)) {
                            RAWMOUSE mouse = input.mouse;
                            if (!ShouldRecord(mouse.buttons.usButtonFlags)) return;
                            DateTime timestamp = DateTime.Now;
                            ulong tick = GetTickCount64();
                            Console.WriteLine("{0:HH:mm:ss.fff}  device={1} dx={2,5} dy={3,5}  buttons=0x{4:X4}  wheel={5,6}  raw=0x{6:X8}",
                                timestamp, name, mouse.lLastX, mouse.lLastY, mouse.buttons.usButtonFlags,
                                unchecked((short)mouse.buttons.usButtonData), mouse.ulRawButtons);
                            if (log != null) {
                                log.WriteLine("{0:O},{1},{2},{3},{4},0x{5:X4},{6},0x{7:X8}",
                                    timestamp, tick, name.Replace(",", "_"), mouse.lLastX, mouse.lLastY,
                                    mouse.buttons.usButtonFlags,
                                    unchecked((short)mouse.buttons.usButtonData), mouse.ulRawButtons);
                            }
                        }
                    }
                } finally {
                    Marshal.FreeHGlobal(buffer);
                }
            }
        }
        base.WndProc(ref message);
    }

    public void Listen(int seconds)
    {
        Console.WriteLine("Listening to Windows Raw Input for {0} seconds. Move, click, scroll, and use side buttons on the target mouse.", seconds);
        DateTime until = DateTime.Now.AddSeconds(seconds);
        while (DateTime.Now < until) {
            Application.DoEvents();
            if (untilComboReleased && comboFinished) break;
            Thread.Sleep(5);
        }
        if (untilComboReleased && !comboStarted) {
            Console.WriteLine("COMBO_TIMEOUT: RMB+LMB was not observed");
        } else if (untilComboReleased && comboFinished) {
            Console.WriteLine("COMBO_END: RMB+LMB released");
        }
    }

    public void Dispose()
    {
        if (log != null) log.Dispose();
        DestroyHandle();
    }

    [StructLayout(LayoutKind.Sequential)]
    private struct RAWINPUTDEVICELIST
    {
        public IntPtr hDevice;
        public uint dwType;
    }
}
'@

if ($RawInput) {
    $target = $RawInputTarget
    Write-Host "Raw Input target filter: $target" -ForegroundColor Cyan
    if ($UntilComboReleased) {
        Write-Host 'Capture mode: wait for RMB+LMB, stop on release' -ForegroundColor Yellow
    }
    if ([string]::IsNullOrWhiteSpace($target)) {
        Write-Host 'Target filter: all Windows Raw Input mouse devices' -ForegroundColor Yellow
    }
    if (-not [string]::IsNullOrWhiteSpace($LogPath)) {
        Write-Host "CSV log: $LogPath" -ForegroundColor Cyan
    }
    $watcher = [RawMouseWatcher]::new($target, $LogPath, [bool]$UntilComboReleased)
    try { $watcher.Listen($Seconds) } finally { $watcher.Dispose() }
    exit 0
}

$allDevices = @( [MouseProbeNative]::Enumerate() )
$devices = @( $allDevices | Where-Object { $_.IsMouse } )
if ($devices.Count -eq 0) {
    if ($allDevices.Count -gt 0) {
        Write-Host 'Readable HID collections found (usage-page / usage):' -ForegroundColor Yellow
        foreach ($device in $allDevices) {
            Write-Host ('  {0:X4} / {1:X4}   VID:PID {2:X4}:{3:X4}   {4}' -f $device.UsagePage, $device.Usage, $device.Vid, $device.Pid, $device.Path)
        }
    }
    Write-Host 'No HID collections with Usage Page 0x01 / Usage 0x02 (Mouse) are currently connected.' -ForegroundColor Yellow
    exit 1
}

Write-Host 'Detected HID mouse collections:' -ForegroundColor Cyan
for ($i = 0; $i -lt $devices.Count; $i++) {
    $device = $devices[$i]
    $product = if ([string]::IsNullOrWhiteSpace($device.Product)) { '(no product string)' } else { $device.Product }
    Write-Host ('[{0}]  VID:PID {1:X4}:{2:X4}  v{3:X4}  report {4} B  {5}  {6}' -f $i, $device.Vid, $device.Pid, $device.Version, $device.InputReportBytes, $product, $device.Path)
}

if ($Index -lt 0) {
    $Index = [int](Read-Host 'Enter collection number to capture')
}
if ($Index -lt 0 -or $Index -ge $devices.Count) {
    throw "There is no mouse collection with index $Index."
}

$chosen = $devices[$Index]
Write-Host ('Using VID:PID {0:X4}:{1:X4}, report length {2} B.' -f $chosen.Vid, $chosen.Pid, $chosen.InputReportBytes) -ForegroundColor Green
[MouseProbeNative]::Capture($chosen)
