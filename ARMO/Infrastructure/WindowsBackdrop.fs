namespace ARMO.Infrastructure

open System
open System.Diagnostics
open System.Runtime.InteropServices

/// Windows owns the frame, caption buttons and backdrop. The UI keeps software rendering.
module WindowsBackdrop =
    [<Struct; StructLayout(LayoutKind.Sequential)>]
    type private FrameBounds =
        val Left: int
        val Top: int
        val Right: int
        val Bottom: int

    [<Struct; StructLayout(LayoutKind.Sequential)>]
    type private Margins =
        val Left: int
        val Right: int
        val Top: int
        val Bottom: int
        new(value) = { Left = value; Right = value; Top = value; Bottom = value }

    [<Struct; StructLayout(LayoutKind.Sequential)>]
    type private BlurBehind =
        val Flags: uint32
        val Enabled: int
        val Region: nativeint
        val Transition: int
        new(enabled) = { Flags = 1u; Enabled = (if enabled then 1 else 0); Region = 0n; Transition = 0 }

    [<DllImport("dwmapi.dll")>]
    extern int private DwmSetWindowAttribute(nativeint window, int attribute, int& value, int size)
    [<DllImport("dwmapi.dll")>]
    extern int private DwmExtendFrameIntoClientArea(nativeint window, Margins& margins)
    [<DllImport("dwmapi.dll")>]
    extern int private DwmEnableBlurBehindWindow(nativeint window, BlurBehind& blur)
    [<DllImport("dwmapi.dll")>]
    extern int private DwmGetWindowAttribute(nativeint window, int attribute, FrameBounds& bounds, int size)

    let visibleFrameSize handle scaling =
        if not (OperatingSystem.IsWindows()) || handle = 0n then None
        else
            let mutable bounds = Unchecked.defaultof<FrameBounds>
            if DwmGetWindowAttribute(handle, 9, &bounds, sizeof<FrameBounds>) <> 0 then None
            else Some (float (bounds.Right - bounds.Left) / scaling, float (bounds.Bottom - bounds.Top) / scaling)

    let private setAttribute handle attribute value =
        let mutable value = value
        DwmSetWindowAttribute(handle, attribute, &value, sizeof<int>)

    let setTheme handle dark =
        // 1.1.0 (GitHub 87, the Windows 10 fix): Windows 10 has a dark title bar too - DWMWA_USE_IMMERSIVE_DARK_MODE is 20
        // from build 18985 on, 19 before it (1809 - 1903). Only the title bar's darkness there: the caption colours and
        // the rounded corners below are Windows 11's.
        if handle <> 0n && OperatingSystem.IsWindowsVersionAtLeast(10, 0, 17763) && not (OperatingSystem.IsWindowsVersionAtLeast(10, 0, 22000)) then
            let attribute = if OperatingSystem.IsWindowsVersionAtLeast(10, 0, 18985) then 20 else 19
            setAttribute handle attribute (if dark then 1 else 0) |> ignore
        if handle <> 0n && OperatingSystem.IsWindowsVersionAtLeast(10, 0, 22000) then
            setAttribute handle 20 (if dark then 1 else 0) |> ignore
            // COLORREF is 0x00BBGGRR. These match the stable canvas palette.
            setAttribute handle 35 (if dark then 0x0028201B else 0x00FAF7F5) |> ignore
            setAttribute handle 36 (if dark then 0x00FAF8F5 else 0x00271A11) |> ignore
            setAttribute handle 33 2 |> ignore // DWMWCP_ROUND; Windows handles maximization.

    let trySet handle enabled dark =
        if handle = 0n || not (OperatingSystem.IsWindowsVersionAtLeast(10, 0, 22621)) then false
        else
            setTheme handle dark
            // Desktop Acrylic, with a subtle tint supplied by the canvas brush.
            let result = setAttribute handle 38 (if enabled then 3 else 1)
            let mutable blur = BlurBehind(false)
            DwmEnableBlurBehindWindow(handle, &blur) |> ignore
            let mutable margins = Margins(if enabled then -1 else 0)
            let extended = DwmExtendFrameIntoClientArea(handle, &margins) = 0
            result = 0 && extended && enabled

/// Keeps the app, its engine and Console Link players out of Windows' EcoQoS efficiency throttling and sets
/// high scheduling priority with boost enabled (without forcing GPU preferences that can break hybrid-GPU DXGI).
module WindowsPerformance =
    [<Struct; StructLayout(LayoutKind.Sequential)>]
    type private PowerThrottlingState =
        val Version: uint32
        val ControlMask: uint32
        val StateMask: uint32
        new(controlMask) = { Version = 1u; ControlMask = controlMask; StateMask = 0u }

    [<DllImport("kernel32.dll", SetLastError = true)>]
    extern bool private SetProcessInformation(nativeint hProcess, int processInformationClass, PowerThrottlingState& processInformation, uint32 processInformationSize)

    [<Struct; StructLayout(LayoutKind.Sequential, CharSet = CharSet.Unicode)>]
    type private ProcessEntry32W =
        val mutable dwSize: uint32
        val mutable cntUsage: uint32
        val mutable th32ProcessID: uint32
        val mutable th32DefaultHeapID: nativeint
        val mutable th32ModuleID: uint32
        val mutable cntThreads: uint32
        val mutable th32ParentProcessID: uint32
        val mutable pcPriClassBase: int
        val mutable dwFlags: uint32
        [<MarshalAs(UnmanagedType.ByValTStr, SizeConst = 260)>]
        val mutable szExeFile: string

    [<DllImport("kernel32.dll", SetLastError = true)>]
    extern nativeint private CreateToolhelp32Snapshot(uint32 dwFlags, uint32 th32ProcessID)
    [<DllImport("kernel32.dll", SetLastError = true, CharSet = CharSet.Unicode)>]
    extern bool private Process32FirstW(nativeint hSnapshot, ProcessEntry32W& lppe)
    [<DllImport("kernel32.dll", SetLastError = true, CharSet = CharSet.Unicode)>]
    extern bool private Process32NextW(nativeint hSnapshot, ProcessEntry32W& lppe)
    [<DllImport("kernel32.dll", SetLastError = true)>]
    extern bool private CloseHandle(nativeint hObject)

    let disableThrottling (handle: nativeint) =
        if OperatingSystem.IsWindows() && handle <> 0n then
            try
                let size = uint32 (Marshal.SizeOf<PowerThrottlingState>())
                // Separate calls: 0x1 (EXECUTION_SPEED) works on Win10+ and Win11;
                // 0x4 (IGNORE_TIMER_RESOLUTION) works on Win11 22H2+ (no-op if combined fails on Win10).
                let mutable execOff = PowerThrottlingState 0x1u
                SetProcessInformation(handle, 4, &execOff, size) |> ignore
                let mutable timerOff = PowerThrottlingState 0x4u
                SetProcessInformation(handle, 4, &timerOff, size) |> ignore
            with _ -> ()

    let applyToProcess (p: Process) (priority: ProcessPriorityClass) =
        if OperatingSystem.IsWindows() && not (isNull p) then
            try p.PriorityClass <- priority with _ -> ()
            try p.PriorityBoostEnabled <- true with _ -> ()
            try disableThrottling p.Handle with _ -> ()

    let applyToProcessTree (rootPid: int) (priority: ProcessPriorityClass) : int =
        if not (OperatingSystem.IsWindows()) || rootPid <= 0 then 0
        else
            try
                let snap = CreateToolhelp32Snapshot(2u, 0u)
                if snap = 0n || snap = -1n then 0
                else
                    try
                        let pairs = Collections.Generic.List<int * int>()
                        let mutable entry = Unchecked.defaultof<ProcessEntry32W>
                        entry.dwSize <- uint32 (Marshal.SizeOf<ProcessEntry32W>())
                        if Process32FirstW(snap, &entry) then
                            pairs.Add(int entry.th32ProcessID, int entry.th32ParentProcessID)
                            while Process32NextW(snap, &entry) do
                                pairs.Add(int entry.th32ProcessID, int entry.th32ParentProcessID)
                        let seen = Collections.Generic.HashSet<int>()
                        let queue = Collections.Generic.Queue<int>()
                        seen.Add rootPid |> ignore
                        queue.Enqueue rootPid
                        while queue.Count > 0 do
                            let cur = queue.Dequeue()
                            for (pid, ppid) in pairs do
                                if ppid = cur && seen.Add pid then
                                    queue.Enqueue pid
                        let mutable count = 0
                        for pid in seen do
                            try
                                use p = Process.GetProcessById pid
                                applyToProcess p priority
                                count <- count + 1
                            with _ -> ()
                        count
                    finally
                        CloseHandle snap |> ignore
            with _ -> 0

    let applyToCurrent () =
        if OperatingSystem.IsWindows() then
            try
                use p = Process.GetCurrentProcess()
                applyToProcess p ProcessPriorityClass.High
            with _ -> ()
