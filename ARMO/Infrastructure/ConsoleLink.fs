namespace ARMO.Infrastructure

open System
open System.Net
open System.Net.NetworkInformation
open System.Net.Sockets
open System.Runtime.InteropServices
open System.Text
open System.Threading.Tasks
open System.IO
open ARMO.Models
open ARMO.Localization

/// Console Link (2026-11-16, the owner): a PlayStation 5 / 4 or an Xbox Series S / X on the home network, its picture
/// shown here with frame generation on it. This part: the PlayStations on the network found, and how this PC is joined
/// to it. (The stream itself goes through Chiaki - the PlayStations' Remote Play protocol; Xbox's through
/// xbox-xcloud-player.)
type ConsoleKind =
    | PS5
    | PS4

/// Ready: on and waiting; Standby: in rest mode (it can be woken once the PC is registered with it).
type ConsoleState =
    | Ready
    | Standby
    | Unknown

type ConsoleInfo =
    { Kind: ConsoleKind
      Name: string
      HostId: string
      Address: string
      State: ConsoleState
      SystemVersion: string
      /// The port it takes the Remote Play session's requests on.
      RequestPort: int }

/// How this PC reaches the network: a cable is what Remote Play wants (less delay, no drops), Wi-Fi works.
type LinkKind =
    | Cable
    | WiFi
    | NoLink

type PcLink =
    { Kind: LinkKind
      /// The adapter's own words (e.g. "Intel(R) Ethernet Connection") and its speed, megabits a second.
      Adapter: string
      SpeedMbps: int64 }

module ConsoleLink =
    // The PlayStations' own device discovery (the one their Remote Play apps use): a request sent to every machine
    // of the network on the console's port; a console answers "200 Ok" when on, "620 Server Standby" in rest mode,
    // with its name, its id and its kind. PS5: port 9302, protocol 00030010; PS4: port 987, protocol 00020020.
    let private probes =
        [ PS5, 9302, "00030010"
          PS4, 987, "00020020" ]

    let private request (protocol: string) =
        Encoding.ASCII.GetBytes(sprintf "SRCH * HTTP/1.1\ndevice-discovery-protocol-version:%s\n" protocol)

    /// One answer read: its status line and its "key:value" lines. None: not a console's answer.
    let parseAnswer (kind: ConsoleKind) (address: string) (text: string) =
        let lines = text.Replace("\r", "").Split('\n', StringSplitOptions.RemoveEmptyEntries)
        if lines.Length = 0 || not (lines[0].StartsWith "HTTP/1.1") then None
        else
            let values =
                lines
                |> Array.skip 1
                |> Array.choose (fun line ->
                    match line.IndexOf ':' with
                    | -1 -> None
                    | at -> Some(line.Substring(0, at).Trim().ToLowerInvariant(), line.Substring(at + 1).Trim()))
                |> dict
            let value key = match values.TryGetValue key with | true, v -> v | _ -> ""
            let state =
                if lines[0].Contains " 200" then Ready
                elif lines[0].Contains " 620" then Standby
                else Unknown
            let kind =
                match value "host-type" with
                | t when t.Equals("PS5", StringComparison.OrdinalIgnoreCase) -> PS5
                | t when t.Equals("PS4", StringComparison.OrdinalIgnoreCase) -> PS4
                | _ -> kind
            let port = match Int32.TryParse(value "host-request-port") with | true, p -> p | _ -> 997
            Some { Kind = kind; Name = (match value "host-name" with "" -> string kind | n -> n); HostId = value "host-id"
                   Address = address; State = state; SystemVersion = value "system-version"; RequestPort = port }

    /// Active non-loopback/non-tunnel IPv4 adapter addresses paired with their directed subnet broadcast.
    let private adapterBroadcasts () =
        try
            NetworkInterface.GetAllNetworkInterfaces()
            |> Seq.filter (fun n ->
                n.OperationalStatus = OperationalStatus.Up
                && n.NetworkInterfaceType <> NetworkInterfaceType.Loopback
                && n.NetworkInterfaceType <> NetworkInterfaceType.Tunnel)
            |> Seq.collect (fun n -> n.GetIPProperties().UnicastAddresses)
            |> Seq.filter (fun a -> a.Address.AddressFamily = AddressFamily.InterNetwork && not (isNull a.IPv4Mask))
            |> Seq.map (fun a ->
                let ip = a.Address.GetAddressBytes()
                let mask = a.IPv4Mask.GetAddressBytes()
                let bcast = IPAddress(Array.init 4 (fun i -> ip[i] ||| (~~~mask[i])))
                a.Address, bcast)
            |> Seq.toList
        with _ -> []

    /// Every PlayStation that answers within `wait` (a console in rest mode answers too). Binds one UDP socket per
    /// active IPv4 adapter so virtual/VPN adapters (WSL, Hyper-V, VirtualBox) never steal broadcasts, plus an
    /// unbound socket for any manually typed address.
    let discover (wait: TimeSpan) (direct: string list) : Task<ConsoleInfo list> =
        task {
            let listeners = ResizeArray<UdpClient * IPAddress list>()
            try
                adapterBroadcasts () |> List.iter (fun (localIp, bcastIp) ->
                    try
                        let u = new UdpClient(IPEndPoint(localIp, 0))
                        u.EnableBroadcast <- true
                        let targets = [ bcastIp; IPAddress.Broadcast ] |> List.distinct
                        listeners.Add(u, targets)
                    with _ -> ())
                let directIps = direct |> List.choose (fun d -> match IPAddress.TryParse(d.Trim()) with | true, a -> Some a | _ -> None) |> List.distinct
                if listeners.Count = 0 || not directIps.IsEmpty then
                    try
                        let u = new UdpClient(AddressFamily.InterNetwork)
                        u.EnableBroadcast <- true
                        let targets = (if listeners.Count = 0 then [ IPAddress.Broadcast ] else []) @ directIps |> List.distinct
                        listeners.Add(u, targets)
                    with _ -> ()

                // Twice, a moment apart: a console waking its network answers the second.
                // (A plain function, not loops in the task: tuple loops keep the task from compiling statically.)
                let sendAll () =
                    for (_, port, protocol) in probes do
                        let bytes = request protocol
                        for (sock, targets) in listeners do
                            for target in targets do
                                try sock.Send(bytes, bytes.Length, IPEndPoint(target, port)) |> ignore with _ -> ()
                sendAll ()
                do! Task.Delay 250
                sendAll ()

                let found = Collections.Generic.Dictionary<string, ConsoleInfo>()
                let gate = obj ()
                let until = DateTime.UtcNow + wait
                let receiveLoop (sock: UdpClient) =
                    task {
                        while DateTime.UtcNow < until do
                            let left = until - DateTime.UtcNow
                            if left > TimeSpan.Zero then
                                try
                                    let receive = sock.ReceiveAsync()
                                    let! finished = Task.WhenAny(receive, Task.Delay left)
                                    if obj.ReferenceEquals(finished, receive) && receive.Status = TaskStatus.RanToCompletion then
                                        let answer = receive.Result
                                        let address = answer.RemoteEndPoint.Address.ToString()
                                        let kind = if answer.RemoteEndPoint.Port = 987 then PS4 else PS5
                                        match parseAnswer kind address (Encoding.ASCII.GetString answer.Buffer) with
                                        | Some console ->
                                            let key = if console.HostId <> "" then console.HostId else address
                                            lock gate (fun () -> found[key] <- console)
                                        | None -> ()
                                with _ -> ()
                    }
                do! Task.WhenAll([ for (sock, _) in listeners -> receiveLoop sock :> Task ])
                return found.Values |> Seq.sortBy (fun c -> c.Name) |> Seq.toList
            finally
                for (sock, _) in listeners do
                    try sock.Dispose() with _ -> ()
        }

    /// How this PC reaches its network: the adapter that holds the default way out (a gateway), cable or Wi-Fi.
    let pcLink () =
        try
            let adapters =
                NetworkInterface.GetAllNetworkInterfaces()
                |> Seq.filter (fun n ->
                    n.OperationalStatus = OperationalStatus.Up
                    && n.NetworkInterfaceType <> NetworkInterfaceType.Loopback
                    && n.NetworkInterfaceType <> NetworkInterfaceType.Tunnel
                    && n.GetIPProperties().GatewayAddresses |> Seq.exists (fun g -> g.Address.AddressFamily = AddressFamily.InterNetwork && not (g.Address.Equals IPAddress.Any)))
                |> Seq.toList
            let wired = adapters |> List.tryFind (fun n -> n.NetworkInterfaceType = NetworkInterfaceType.Ethernet || n.NetworkInterfaceType = NetworkInterfaceType.GigabitEthernet)
            let wireless = adapters |> List.tryFind (fun n -> n.NetworkInterfaceType = NetworkInterfaceType.Wireless80211)
            match wired, wireless with
            | Some n, _ -> { Kind = Cable; Adapter = n.Description; SpeedMbps = n.Speed / 1_000_000L }
            | None, Some n -> { Kind = WiFi; Adapter = n.Description; SpeedMbps = n.Speed / 1_000_000L }
            | None, None ->
                match adapters with
                | n :: _ -> { Kind = Cable; Adapter = n.Description; SpeedMbps = n.Speed / 1_000_000L }
                | [] -> { Kind = NoLink; Adapter = ""; SpeedMbps = 0L }
        with _ -> { Kind = NoLink; Adapter = ""; SpeedMbps = 0L }

/// Puts active Windows Wi-Fi adapters into low-latency media streaming mode (and 1 ms OS timer resolution) while a
/// Console Link stream runs, suppressing periodic background SSID scans that cause packet-loss spikes; restored on end.
module WifiStreaming =
    [<DllImport("wlanapi.dll")>]
    extern uint32 private WlanOpenHandle(uint32 dwClientVersion, IntPtr pReserved, uint32& pdwNegotiatedVersion, nativeint& phClientHandle)
    [<DllImport("wlanapi.dll")>]
    extern uint32 private WlanCloseHandle(nativeint hClientHandle, IntPtr pReserved)
    [<DllImport("wlanapi.dll")>]
    extern uint32 private WlanEnumInterfaces(nativeint hClientHandle, IntPtr pReserved, nativeint& ppInterfaceList)
    [<DllImport("wlanapi.dll")>]
    extern uint32 private WlanQueryInterface(nativeint hClientHandle, Guid& pInterfaceGuid, uint32 opCode, IntPtr pReserved, uint32& pdwDataSize, nativeint& ppData, uint32& pWlanOpcodeValueType)
    [<DllImport("wlanapi.dll")>]
    extern uint32 private WlanSetInterface(nativeint hClientHandle, Guid& pInterfaceGuid, uint32 opCode, uint32 dwDataSize, IntPtr pData, IntPtr pReserved)
    [<DllImport("wlanapi.dll")>]
    extern void private WlanFreeMemory(nativeint pMemory)
    [<DllImport("winmm.dll")>]
    extern uint32 private timeBeginPeriod(uint32 uPeriod)
    [<DllImport("winmm.dll")>]
    extern uint32 private timeEndPeriod(uint32 uPeriod)

    let private gate = obj ()
    let mutable private active = false
    let mutable private wlanHandle = 0n
    let private bgScanRestored = Collections.Generic.List<Guid>()

    let enable () =
        if OperatingSystem.IsWindows() then
            lock gate (fun () ->
                if not active then
                    active <- true
                    try timeBeginPeriod 1u |> ignore with _ -> ()
                    try
                        let mutable ver = 0u
                        let mutable h = 0n
                        if WlanOpenHandle(2u, IntPtr.Zero, &ver, &h) = 0u && h <> 0n then
                            wlanHandle <- h
                            let mutable listPtr = 0n
                            if WlanEnumInterfaces(h, IntPtr.Zero, &listPtr) = 0u && listPtr <> 0n then
                                let ptrOne = Marshal.AllocHGlobal 4
                                let ptrZero = Marshal.AllocHGlobal 4
                                try
                                    Marshal.WriteInt32(ptrOne, 1)
                                    Marshal.WriteInt32(ptrZero, 0)
                                    let count = min 32 (max 0 (Marshal.ReadInt32(listPtr, 0)))
                                    for i in 0 .. count - 1 do
                                        // sizeof(WLAN_INTERFACE_INFO) = 532 bytes; InterfaceInfo[0] starts at byte offset 8.
                                        let mutable guid = Marshal.PtrToStructure<Guid>(IntPtr.Add(listPtr, 8 + i * 532))
                                        // Opcode 7 = wlan_intf_opcode_media_streaming_mode (stays active while handle is open).
                                        WlanSetInterface(h, &guid, 7u, 4u, ptrOne, IntPtr.Zero) |> ignore
                                        // Opcode 2 = wlan_intf_opcode_background_scan_enabled (best-effort; may require admin).
                                        let mutable ds = 0u
                                        let mutable dp = 0n
                                        let mutable vt = 0u
                                        if WlanQueryInterface(h, &guid, 2u, IntPtr.Zero, &ds, &dp, &vt) = 0u && dp <> 0n then
                                            let bgVal = Marshal.ReadInt32 dp
                                            WlanFreeMemory dp
                                            if bgVal <> 0 && WlanSetInterface(h, &guid, 2u, 4u, ptrZero, IntPtr.Zero) = 0u then
                                                bgScanRestored.Add guid
                                finally
                                    Marshal.FreeHGlobal ptrOne
                                    Marshal.FreeHGlobal ptrZero
                                    WlanFreeMemory listPtr
                    with _ -> ())

    let disable () =
        if OperatingSystem.IsWindows() then
            lock gate (fun () ->
                if active then
                    active <- false
                    try
                        if wlanHandle <> 0n then
                            if bgScanRestored.Count > 0 then
                                let ptrOne = Marshal.AllocHGlobal 4
                                try
                                    Marshal.WriteInt32(ptrOne, 1)
                                    for guid in bgScanRestored do
                                        let mutable g = guid
                                        WlanSetInterface(wlanHandle, &g, 2u, 4u, ptrOne, IntPtr.Zero) |> ignore
                                finally
                                    bgScanRestored.Clear()
                                    Marshal.FreeHGlobal ptrOne
                            WlanCloseHandle(wlanHandle, IntPtr.Zero) |> ignore
                            wlanHandle <- 0n
                    with _ -> wlanHandle <- 0n
                    try timeEndPeriod 1u |> ignore with _ -> ())

    do AppDomain.CurrentDomain.ProcessExit.Add(fun _ -> disable ())

/// Snapshot of whether this PC can share its internet connection directly over a physical Ethernet port to a console.
type DirectLanStatus =
    { Available: bool
      Enabled: bool
      CableUp: bool
      SpeedMbps: int64
      UpstreamGuid: string
      UpstreamName: string
      EthernetGuid: string
      EthernetName: string
      EthernetDesc: string
      PeerIp: string }

/// Manages Windows Internet Connection Sharing (ICS via HNetCfg.HNetShare) so the PC shares its Wi-Fi/internet
/// directly over an Ethernet cable to Xbox or PlayStation, keeping video/audio traffic on the Gigabit cable.
module DirectLanLink =
    let empty =
        { Available = false
          Enabled = false
          CableUp = false
          SpeedMbps = 0L
          UpstreamGuid = ""
          UpstreamName = ""
          EthernetGuid = ""
          EthernetName = ""
          EthernetDesc = ""
          PeerIp = "" }

    [<DllImport("iphlpapi.dll")>]
    extern uint32 private GetIpNetTable(nativeint pIpNetTable, uint32& pdwSize, bool bOrder)

    let private virtualTokens =
        [| "vethernet"; "hyper-v"; "wsl"; "virtual"; "vmware"; "vbox"; "virtualbox"; "bluetooth"
           "nordlynx"; "openvpn"; "wireguard"; "wintun"; "tap-"; "tun"; "tailscale"; "zerotier"
           "hamachi"; "radmin"; "vpn"; "teredo"; "isatap"; "miniport"; "npcap"; "km-test" |]

    let private isVirtualAdapter (n: NetworkInterface) =
        match n.NetworkInterfaceType with
        | NetworkInterfaceType.Loopback
        | NetworkInterfaceType.Tunnel
        | NetworkInterfaceType.Unknown -> true
        | _ ->
            let label = ((if isNull n.Name then "" else n.Name) + " " + (if isNull n.Description then "" else n.Description)).ToLowerInvariant()
            virtualTokens |> Array.exists label.Contains

    let private normalizeGuid (s: string) =
        if String.IsNullOrWhiteSpace s then ""
        else
            match Guid.TryParse(s.Trim()) with
            | true, g -> g.ToString("B").ToUpperInvariant()
            | _ -> s.Trim().ToUpperInvariant()

    let private hasIp137 (n: NetworkInterface) =
        try
            n.GetIPProperties().UnicastAddresses
            |> Seq.exists (fun a -> a.Address.AddressFamily = AddressFamily.InterNetwork && a.Address.ToString() = "192.168.137.1")
        with _ -> false

    let private hasIpv4Gateway (n: NetworkInterface) =
        try
            n.GetIPProperties().GatewayAddresses
            |> Seq.exists (fun g -> g.Address.AddressFamily = AddressFamily.InterNetwork && not (g.Address.Equals IPAddress.Any))
        with _ -> false

    let private ifaceIndex (n: NetworkInterface) =
        try n.GetIPProperties().GetIPv4Properties().Index with _ -> -1

    let private readIcsState () : string option * string option =
        if not (OperatingSystem.IsWindows()) then None, None
        else
            try
                let t = Type.GetTypeFromProgID("HNetCfg.HNetShare")
                if isNull t then None, None
                else
                    let mgr = Activator.CreateInstance t
                    if isNull mgr then None, None
                    else
                        let flags = Reflection.BindingFlags.GetProperty ||| Reflection.BindingFlags.InvokeMethod
                        let mutable pubGuid: string option = None
                        let mutable privGuid: string option = None
                        try
                            let conns = mgr.GetType().InvokeMember("EnumEveryConnection", flags, null, mgr, null)
                            match conns with
                            | :? Collections.IEnumerable as list ->
                                for conn in list do
                                    try
                                        let props = mgr.GetType().InvokeMember("NetConnectionProps", flags, null, mgr, [| conn |])
                                        let cfg = mgr.GetType().InvokeMember("INetSharingConfigurationForINetConnection", flags, null, mgr, [| conn |])
                                        try
                                            let enabled = props <> null && cfg <> null && unbox<bool> (cfg.GetType().InvokeMember("SharingEnabled", flags, null, cfg, null))
                                            if enabled then
                                                let sType = unbox<int> (cfg.GetType().InvokeMember("SharingConnectionType", flags, null, cfg, null))
                                                let guidStr = props.GetType().InvokeMember("Guid", flags, null, props, null) |> string |> normalizeGuid
                                                if guidStr <> "" then
                                                    if sType = 0 then pubGuid <- Some guidStr
                                                    elif sType = 1 then privGuid <- Some guidStr
                                        finally
                                            if cfg <> null && Marshal.IsComObject cfg then (try Marshal.ReleaseComObject cfg |> ignore with _ -> ())
                                            if props <> null && Marshal.IsComObject props then (try Marshal.ReleaseComObject props |> ignore with _ -> ())
                                            if conn <> null && Marshal.IsComObject conn then (try Marshal.ReleaseComObject conn |> ignore with _ -> ())
                                    with _ -> ()
                                if conns <> null && Marshal.IsComObject conns then (try Marshal.ReleaseComObject conns |> ignore with _ -> ())
                            | _ -> ()
                        finally
                            if Marshal.IsComObject mgr then (try Marshal.ReleaseComObject mgr |> ignore with _ -> ())
                        pubGuid, privGuid
            with _ -> None, None

    let private findDirectPeerIp (ethIfIndex: int) =
        if not (OperatingSystem.IsWindows()) then ""
        else
            try
                let mutable size = 0u
                GetIpNetTable(0n, &size, false) |> ignore
                if size < 4u || size > 1_048_576u then ""
                else
                    let buf = Marshal.AllocHGlobal(int size)
                    try
                        if GetIpNetTable(buf, &size, false) <> 0u then ""
                        else
                            let maxRows = max 0 ((int size - 4) / 24)
                            let count = min maxRows (max 0 (Marshal.ReadInt32(buf, 0)))
                            let mutable preferred = ""
                            let mutable fallback = ""
                            for i in 0 .. count - 1 do
                                let row = IntPtr.Add(buf, 4 + i * 24)
                                let dwIndex = Marshal.ReadInt32(row, 0)
                                let dwType = uint32 (Marshal.ReadInt32(row, 20))
                                if dwType = 3u || dwType = 4u then
                                    let b0 = Marshal.ReadByte(row, 16)
                                    let b1 = Marshal.ReadByte(row, 17)
                                    let b2 = Marshal.ReadByte(row, 18)
                                    let b3 = Marshal.ReadByte(row, 19)
                                    if b0 = 192uy && b1 = 168uy && b2 = 137uy && b3 >= 2uy && b3 <= 254uy then
                                        let ip = sprintf "%d.%d.%d.%d" b0 b1 b2 b3
                                        if ethIfIndex > 0 && dwIndex = ethIfIndex then
                                            if preferred = "" then preferred <- ip
                                        elif fallback = "" then
                                            fallback <- ip
                            if preferred <> "" then preferred else fallback
                    finally
                        Marshal.FreeHGlobal buf
            with _ -> ""

    let probe () : DirectLanStatus =
        if not (OperatingSystem.IsWindows()) then empty
        else
            try
                let all = NetworkInterface.GetAllNetworkInterfaces()
                let physical = all |> Array.filter (fun n -> not (isVirtualAdapter n))
                let icsPubGuid, icsPrivGuid = readIcsState ()
                let isEth (n: NetworkInterface) =
                    n.NetworkInterfaceType = NetworkInterfaceType.Ethernet
                    || n.NetworkInterfaceType = NetworkInterfaceType.GigabitEthernet
                let upWithGateway = physical |> Array.filter (fun n -> n.OperationalStatus = OperationalStatus.Up && hasIpv4Gateway n)
                let upstream =
                    match icsPubGuid with
                    | Some g ->
                        physical
                        |> Array.tryFind (fun n -> normalizeGuid n.Id = g && n.OperationalStatus = OperationalStatus.Up)
                        |> Option.orElseWith (fun () ->
                            upWithGateway |> Array.tryFind (fun n -> n.NetworkInterfaceType = NetworkInterfaceType.Wireless80211)
                            |> Option.orElse (Array.tryHead upWithGateway))
                    | None ->
                        upWithGateway
                        |> Array.tryFind (fun n -> n.NetworkInterfaceType = NetworkInterfaceType.Wireless80211)
                        |> Option.orElseWith (fun () -> upWithGateway |> Array.tryFind isEth)
                        |> Option.orElse (Array.tryHead upWithGateway)
                let upstreamGuid = match upstream with Some u -> normalizeGuid u.Id | None -> ""
                let ethCandidates =
                    physical
                    |> Array.filter (fun n ->
                        let g = normalizeGuid n.Id
                        (upstreamGuid = "" || g <> upstreamGuid) && (isEth n || icsPrivGuid = Some g))
                let eth =
                    match icsPrivGuid with
                    | Some g ->
                        ethCandidates
                        |> Array.tryFind (fun n -> normalizeGuid n.Id = g)
                        |> Option.orElseWith (fun () ->
                            ethCandidates |> Array.tryFind hasIp137
                            |> Option.orElseWith (fun () -> ethCandidates |> Array.tryFind (fun n -> n.OperationalStatus = OperationalStatus.Up))
                            |> Option.orElse (Array.tryHead ethCandidates))
                    | None ->
                        ethCandidates
                        |> Array.tryFind hasIp137
                        |> Option.orElseWith (fun () -> ethCandidates |> Array.tryFind (fun n -> n.OperationalStatus = OperationalStatus.Up))
                        |> Option.orElse (Array.tryHead ethCandidates)
                match upstream, eth with
                | Some up, Some enet ->
                    let ethGuid = normalizeGuid enet.Id
                    let enabled =
                        match icsPrivGuid with
                        | Some g -> g = ethGuid
                        | None -> hasIp137 enet
                    let cableUp = enet.OperationalStatus = OperationalStatus.Up && (enabled || hasIp137 enet)
                    let speedMbps = if enet.OperationalStatus = OperationalStatus.Up then max 0L (enet.Speed / 1_000_000L) else 0L
                    let peerIp = if enabled && cableUp then findDirectPeerIp (ifaceIndex enet) else ""
                    { Available = true
                      Enabled = enabled
                      CableUp = cableUp
                      SpeedMbps = speedMbps
                      UpstreamGuid = upstreamGuid
                      UpstreamName = (if String.IsNullOrWhiteSpace up.Name then up.Description else up.Name)
                      EthernetGuid = ethGuid
                      EthernetName = (if String.IsNullOrWhiteSpace enet.Name then enet.Description else enet.Name)
                      EthernetDesc = enet.Description
                      PeerIp = peerIp }
                | _ ->
                    // Still surface active ICS disable capability even if upstream dropped cleanly.
                    match icsPrivGuid, Array.tryFind (fun (n: NetworkInterface) -> icsPrivGuid = Some (normalizeGuid n.Id)) physical with
                    | Some g, Some enet ->
                        let cableUp = enet.OperationalStatus = OperationalStatus.Up
                        { Available = true
                          Enabled = true
                          CableUp = cableUp
                          SpeedMbps = (if cableUp then max 0L (enet.Speed / 1_000_000L) else 0L)
                          UpstreamGuid = (Option.defaultValue "" icsPubGuid)
                          UpstreamName = "Internet"
                          EthernetGuid = g
                          EthernetName = (if String.IsNullOrWhiteSpace enet.Name then enet.Description else enet.Name)
                          EthernetDesc = enet.Description
                          PeerIp = (if cableUp then findDirectPeerIp (ifaceIndex enet) else "") }
                    | _ -> empty
            with _ -> empty

    let isDirectLinkUp () =
        let s = probe ()
        s.Enabled && s.CableUp, s.PeerIp

    let private runElevatedScript (script: string) : Task<Result<unit, string>> =
        task {
            if not (OperatingSystem.IsWindows()) then return Error "Windows only"
            else
                let encoded = Convert.ToBase64String(Encoding.Unicode.GetBytes script)
                let psi =
                    Diagnostics.ProcessStartInfo(
                        FileName = "powershell.exe",
                        Arguments = "-NoProfile -NonInteractive -WindowStyle Hidden -EncodedCommand " + encoded,
                        UseShellExecute = true,
                        Verb = "runas",
                        WindowStyle = Diagnostics.ProcessWindowStyle.Hidden)
                try
                    use p = Diagnostics.Process.Start psi
                    if isNull p then return Error "could not launch elevated helper"
                    else
                        use cts = new Threading.CancellationTokenSource(TimeSpan.FromSeconds 35.0)
                        try
                            do! p.WaitForExitAsync(cts.Token)
                            return Ok ()
                        with :? OperationCanceledException ->
                            try p.Kill() with _ -> ()
                            return Error "timed out"
                with
                | :? ComponentModel.Win32Exception as ex when ex.NativeErrorCode = 1223 -> return Error "CANCELLED"
                | ex -> return Error ex.Message
        }

    let private psQuote (s: string) = "'" + (if isNull s then "" else s.Replace("'", "''")) + "'"

    let private nicBackupPath =
        Path.Combine(Environment.GetFolderPath Environment.SpecialFolder.LocalApplicationData, "MFG SUPER MOTION", "Console", "direct-lan-nic.json")

    let enable (st: DirectLanStatus) : Task<Result<unit, string>> =
        task {
            if not (OperatingSystem.IsWindows()) then return Error "Windows only"
            elif st.UpstreamGuid = "" || st.EthernetGuid = "" then return Error "missing network adapter"
            else
                let outFile = Path.Combine(Path.GetTempPath(), "mfgsm-ics-" + Guid.NewGuid().ToString("N") + ".txt")
                let script =
                    "$ErrorActionPreference = 'Stop'\n" +
                    "$out = " + psQuote outFile + "\n" +
                    "$pubGuid = " + psQuote st.UpstreamGuid + "\n" +
                    "$privGuid = " + psQuote st.EthernetGuid + "\n" +
                    "$backupFile = " + psQuote nicBackupPath + "\n" +
                    "try {\n" +
                    "  $eth = Get-NetAdapter | Where-Object { $_.InterfaceGuid -ieq $privGuid } | Select-Object -First 1\n" +
                    "  if ($eth) {\n" +
                    "    $saved = @{}\n" +
                    "    $changed = $false\n" +
                    "    $disableKeys = @('*EEE','*InterruptModeration','EnableGreenEthernet','PowerSavingMode','EEELinkAdvertisement','UltraLowPowerMode')\n" +
                    "    $props = Get-NetAdapterAdvancedProperty -Name $eth.Name -ErrorAction SilentlyContinue\n" +
                    "    foreach ($prop in $props) {\n" +
                    "      if ($disableKeys -contains $prop.RegistryKeyword) {\n" +
                    "        $cur = [string](@($prop.RegistryValue)[0])\n" +
                    "        if ($cur -ne '' -and $cur -ne '0') {\n" +
                    "          $saved[$prop.RegistryKeyword] = $cur\n" +
                    "          try { Set-NetAdapterAdvancedProperty -Name $eth.Name -RegistryKeyword $prop.RegistryKeyword -RegistryValue '0' -NoRestart -ErrorAction SilentlyContinue; $changed = $true } catch {}\n" +
                    "        }\n" +
                    "      } elseif ($prop.RegistryKeyword -eq '*ReceiveBuffers') {\n" +
                    "        $maxVal = 0\n" +
                    "        if ([int]::TryParse([string]$prop.NumericParameterMaxValue, [ref]$maxVal) -and $maxVal -gt 0) {\n" +
                    "          $target = [Math]::Min(2048, $maxVal)\n" +
                    "          $curInt = 0\n" +
                    "          if ([int]::TryParse([string](@($prop.RegistryValue)[0]), [ref]$curInt) -and $curInt -lt $target) {\n" +
                    "            $saved['*ReceiveBuffers'] = [string]$curInt\n" +
                    "            try { Set-NetAdapterAdvancedProperty -Name $eth.Name -RegistryKeyword '*ReceiveBuffers' -RegistryValue $target -NoRestart -ErrorAction SilentlyContinue; $changed = $true } catch {}\n" +
                    "          }\n" +
                    "        }\n" +
                    "      }\n" +
                    "    }\n" +
                    "    if ($saved.Count -gt 0 -and -not (Test-Path $backupFile)) {\n" +
                    "      $bdir = Split-Path $backupFile -Parent\n" +
                    "      if (-not (Test-Path $bdir)) { New-Item -ItemType Directory -Force -Path $bdir | Out-Null }\n" +
                    "      $saved | ConvertTo-Json | Set-Content -Path $backupFile -Encoding UTF8\n" +
                    "    }\n" +
                    "    if ($changed) {\n" +
                    "      try { Restart-NetAdapter -Name $eth.Name -ErrorAction SilentlyContinue } catch {}\n" +
                    "      Start-Sleep -Milliseconds 1200\n" +
                    "    }\n" +
                    "  }\n" +
                    "  $svc = Get-Service SharedAccess -ErrorAction Stop\n" +
                    "  if ($svc.StartType -eq 'Disabled') { Set-Service SharedAccess -StartupType Manual -ErrorAction Stop }\n" +
                    "  if ($svc.Status -ne 'Running') { try { Start-Service SharedAccess -ErrorAction SilentlyContinue } catch {} }\n" +
                    "  $mgr = New-Object -ComObject HNetCfg.HNetShare\n" +
                    "  $pub = $null; $priv = $null; $toDisable = @()\n" +
                    "  foreach ($c in $mgr.EnumEveryConnection) {\n" +
                    "    $p = $mgr.NetConnectionProps($c)\n" +
                    "    $cfg = $mgr.INetSharingConfigurationForINetConnection($c)\n" +
                    "    if ($cfg.SharingEnabled) { $toDisable += $cfg }\n" +
                    "    if ($p.Guid -ieq $pubGuid) { $pub = $cfg }\n" +
                    "    elseif ($p.Guid -ieq $privGuid) { $priv = $cfg }\n" +
                    "  }\n" +
                    "  if ($null -eq $pub) { throw 'Upstream adapter not found for ICS' }\n" +
                    "  if ($null -eq $priv) { throw 'Ethernet adapter not found for ICS' }\n" +
                    "  foreach ($d in $toDisable) { try { $d.DisableSharing() } catch {} }\n" +
                    "  $pub.EnableSharing(0)\n" +
                    "  $priv.EnableSharing(1)\n" +
                    "  Set-Content -Path $out -Value 'OK' -Encoding UTF8\n" +
                    "} catch {\n" +
                    "  Set-Content -Path $out -Value ('ERR:' + $_.Exception.Message) -Encoding UTF8\n" +
                    "}\n"
                try
                    let! res = runElevatedScript script
                    match res with
                    | Error e -> return Error e
                    | Ok () ->
                        let txt = if File.Exists outFile then File.ReadAllText(outFile).Trim() else "ERR:no helper output"
                        if txt = "OK" then return Ok ()
                        elif txt.StartsWith "ERR:" then return Error (txt.Substring 4)
                        else return Error txt
                finally
                    try if File.Exists outFile then File.Delete outFile with _ -> ()
        }

    let disable (st: DirectLanStatus) : Task<Result<unit, string>> =
        task {
            if not (OperatingSystem.IsWindows()) then return Error "Windows only"
            else
                let outFile = Path.Combine(Path.GetTempPath(), "mfgsm-ics-" + Guid.NewGuid().ToString("N") + ".txt")
                let script =
                    "$ErrorActionPreference = 'Stop'\n" +
                    "$out = " + psQuote outFile + "\n" +
                    "$ethGuid = " + psQuote st.EthernetGuid + "\n" +
                    "$backupFile = " + psQuote nicBackupPath + "\n" +
                    "try {\n" +
                    "  $mgr = New-Object -ComObject HNetCfg.HNetShare\n" +
                    "  foreach ($c in $mgr.EnumEveryConnection) {\n" +
                    "    $cfg = $mgr.INetSharingConfigurationForINetConnection($c)\n" +
                    "    if ($cfg.SharingEnabled) { $cfg.DisableSharing() }\n" +
                    "  }\n" +
                    "  if ($ethGuid) {\n" +
                    "    $a = Get-NetAdapter | Where-Object { $_.InterfaceGuid -ieq $ethGuid } | Select-Object -First 1\n" +
                    "    if ($a) {\n" +
                    "      Set-NetIPInterface -InterfaceIndex $a.ifIndex -Dhcp Enabled -ErrorAction SilentlyContinue\n" +
                    "      Remove-NetIPAddress -InterfaceIndex $a.ifIndex -IPAddress '192.168.137.1' -Confirm:$false -ErrorAction SilentlyContinue\n" +
                    "      Set-DnsClientServerAddress -InterfaceIndex $a.ifIndex -ResetServerAddresses -ErrorAction SilentlyContinue\n" +
                    "      if (Test-Path $backupFile) {\n" +
                    "        $restored = $false\n" +
                    "        try {\n" +
                    "          $obj = Get-Content -Path $backupFile -Raw -Encoding UTF8 | ConvertFrom-Json\n" +
                    "          foreach ($prop in $obj.PSObject.Properties) {\n" +
                    "            try { Set-NetAdapterAdvancedProperty -Name $a.Name -RegistryKeyword $prop.Name -RegistryValue ([string]$prop.Value) -NoRestart -ErrorAction SilentlyContinue; $restored = $true } catch {}\n" +
                    "          }\n" +
                    "        } catch {}\n" +
                    "        if ($restored) { try { Restart-NetAdapter -Name $a.Name -ErrorAction SilentlyContinue } catch {} }\n" +
                    "        try { Remove-Item -Path $backupFile -Force -ErrorAction SilentlyContinue } catch {}\n" +
                    "      }\n" +
                    "    }\n" +
                    "  }\n" +
                    "  Set-Content -Path $out -Value 'OK' -Encoding UTF8\n" +
                    "} catch {\n" +
                    "  Set-Content -Path $out -Value ('ERR:' + $_.Exception.Message) -Encoding UTF8\n" +
                    "}\n"
                try
                    let! res = runElevatedScript script
                    match res with
                    | Error e -> return Error e
                    | Ok () ->
                        let txt = if File.Exists outFile then File.ReadAllText(outFile).Trim() else "ERR:no helper output"
                        if txt = "OK" then return Ok ()
                        elif txt.StartsWith "ERR:" then return Error (txt.Substring 4)
                        else return Error txt
                finally
                    try if File.Exists outFile then File.Delete outFile with _ -> ()
        }

/// The PSN account id a PS5's link needs (8 bytes, base64): the person signs in to their own PlayStation account on
/// Sony's page, as PlayStation's own Remote Play app does (chiaki-ng's flow and its Remote Play client id); the page
/// they land on afterwards carries a code, which is exchanged here for their account's id. Nothing is kept but the id.
module Psn =
    let private clientId = "ba495a24-818c-472b-b12d-ff231c1b5745"
    let private clientSecret = "mvaiZkRsAsI1IBkY"
    let private scope = "psn:clientapp referenceDataService:countryConfig.read pushNotification:webSocket.desktop.connect sessionManager:remotePlaySession.system.update"
    let private redirect = "https://remoteplay.dl.playstation.net/remoteplay/redirect"
    let private tokenUrl = "https://auth.api.sonyentertainmentnetwork.com/2.0/oauth/token"
    let loginUrl =
        "https://auth.api.sonyentertainmentnetwork.com/2.0/oauth/authorize?service_entity=urn:service-entity:psn&response_type=code&client_id="
        + clientId + "&redirect_uri=" + Uri.EscapeDataString redirect + "&scope=" + Uri.EscapeDataString scope
        + "&request_locale=en_US&ui=pr&service_logo=ps&layout_type=popup&smcid=remoteplay&prompt=always&PlatformPrivacyWs1=minimal&"

    /// The code from what was pasted: the whole address of the page landed on, or the code alone.
    let codeOf (pasted: string) =
        let text = if isNull pasted then "" else pasted.Trim()
        match text.IndexOf "code=" with
        | -1 -> if text.Length >= 6 && text |> Seq.forall Char.IsLetterOrDigit then Some text else None
        | at ->
            let rest = text.Substring(at + 5)
            let stop = rest.IndexOfAny [| '&'; '#' |]
            Some (if stop < 0 then rest else rest.Substring(0, stop))

    /// An id typed as it is (base64 of 8 bytes) is taken as it is.
    let isAccountId (text: string) =
        not (String.IsNullOrWhiteSpace text) && (try Convert.FromBase64String(text.Trim()).Length = 8 with _ -> false)

    let accountId (pasted: string) : Task<Result<string, string>> =
        task {
            match codeOf pasted with
            | None -> return Error "no code"
            | Some code ->
                try
                    use http = new Http.HttpClient(Timeout = TimeSpan.FromSeconds 20.0)
                    let basic = Convert.ToBase64String(Encoding.ASCII.GetBytes(clientId + ":" + clientSecret))
                    http.DefaultRequestHeaders.Authorization <- Http.Headers.AuthenticationHeaderValue("Basic", basic)
                    use content =
                        new Http.FormUrlEncodedContent([|
                            Collections.Generic.KeyValuePair("grant_type", "authorization_code")
                            Collections.Generic.KeyValuePair("code", code)
                            Collections.Generic.KeyValuePair("scope", scope)
                            Collections.Generic.KeyValuePair("redirect_uri", redirect) |])
                    let! answer = http.PostAsync(tokenUrl, content)
                    let! text = answer.Content.ReadAsStringAsync()
                    if not answer.IsSuccessStatusCode then return Error (sprintf "sign-in refused (%d)" (int answer.StatusCode))
                    else
                        use token = Json.JsonDocument.Parse(text)
                        let access = token.RootElement.GetProperty("access_token").GetString()
                        let! info = http.GetStringAsync(tokenUrl + "/" + access)
                        use who = Json.JsonDocument.Parse(info)
                        let userId = UInt64.Parse(who.RootElement.GetProperty("user_id").GetString())
                        return Ok (Convert.ToBase64String(BitConverter.GetBytes userId))     // (little-endian, as the console takes it)
                with ex -> return Error ex.Message
        }

/// The player (Console\mfgsm-console.exe beside the app: libchiaki, FFmpeg) run for one task; its "@" lines read.
module ConsolePlayer =
    let path = Path.Combine(AppContext.BaseDirectory, "Console", "mfgsm-console.exe")
    let isThere () = File.Exists path

    /// The app's words (1.1.6): what the stream's window says while it connects, in the app's language - ConsoleLinkModel sets it.
    let mutable words: unit -> UiText = fun () -> UiText.forLanguage 0

    let private startSaying (said: (string * string) list) (arguments: string) (onLine: string -> unit) =
        let info = Diagnostics.ProcessStartInfo(FileName = path, Arguments = arguments, WorkingDirectory = Path.GetDirectoryName path,
                                                UseShellExecute = false, CreateNoWindow = true, RedirectStandardOutput = true, StandardOutputEncoding = Encoding.UTF8,
                                                RedirectStandardInput = true, StandardInputEncoding = UTF8Encoding(false))     // (the stream takes the app's commands there: quality, front, status, quit)
        for name, value in said do info.Environment[name] <- UiText.windowLine value
        let p = new Diagnostics.Process(StartInfo = info, EnableRaisingEvents = true)
        p.OutputDataReceived.Add(fun a -> if not (isNull a.Data) && a.Data.StartsWith "@" then onLine a.Data)
        p.Start() |> ignore
        p.BeginOutputReadLine()
        p
    let private start = startSaying []

    let private quote (s: string) = "\"" + s.Replace("\"", "") + "\""

    /// Linked with a console by its PIN (Settings > System > Remote Play > Link Device on it).
    let register (console: ConsoleInfo) (accountId: string) (pin: string) : Task<Result<LinkedConsole, string>> =
        task {
            let mutable result = Error "the console did not answer"
            let kind = match console.Kind with PS5 -> "ps5" | PS4 -> "ps4"
            use p = start (sprintf "register %s %s %s %s" console.Address kind (quote accountId) pin) (fun line ->
                if line.StartsWith "@registered " then
                    try
                        use doc = Json.JsonDocument.Parse(line.Substring 12)
                        let r = doc.RootElement
                        let key = r.GetProperty("regist_key").GetString()
                        result <- Ok { HostId = console.HostId; Name = (match r.GetProperty("name").GetString() with "" -> console.Name | n -> n)
                                       Address = console.Address; Ps5 = (console.Kind = PS5); RegistKey = key; Morning = r.GetProperty("morning").GetString() }
                    with ex -> result <- Error ex.Message
                elif line.StartsWith "@error " then result <- Error (line.Substring 7))
            do! p.WaitForExitAsync()
            return result
        }

    /// A console in rest mode woken (its link's key is the credential).
    let wake (linked: LinkedConsole) : Task<bool> =
        task {
            let mutable woken = false
            use p = start (sprintf "wake %s %s %s" linked.Address (if linked.Ps5 then "ps5" else "ps4") linked.RegistKey) (fun line -> if line = "@woken" then woken <- true)
            do! p.WaitForExitAsync()
            return woken
        }

    /// The stream: its window and its lines (@window, @connected, @fg, @quality, @quit, @ended, @error ...).
    let stream (linked: LinkedConsole) (c: ConsoleOptions) (onLine: string -> unit) =
        let heights = [| 720; 1080 |]
        let widths = [| 1280; 1920 |]
        let res = min 1 (max 0 c.Resolution)
        let args =
            sprintf "stream %s %s %s %s %d %d %d %d %d %d %s %s %d" linked.Address (if linked.Ps5 then "ps5" else "ps4") linked.RegistKey (quote linked.Morning)
                widths[res] heights[res] (if c.Fps = 0 then 30 else 60) c.Bitrate c.Codec c.Multiplier
                (quote c.Passcode) (quote linked.Name) c.AudioBuffer
        let t = words ()
        let said =
            [ "MFGSM_SAY_CONNECTING", String.Format(t.PsConnecting, (if String.IsNullOrWhiteSpace linked.Name then (if linked.Ps5 then "PS5" else "PS4") else linked.Name))
              "MFGSM_SAY_WAITING", t.PsWaiting
              "MFGSM_SAY_PASSCODE", t.PsPasscode ]
        let p = startSaying said args onLine
        WindowsPerformance.applyToProcess p Diagnostics.ProcessPriorityClass.High
        p

    /// One command to a running stream (quality r f b c | front | status <words for its window> | quit).
    let tell (p: Diagnostics.Process) (line: string) =
        try (if not (isNull p) && not p.HasExited then p.StandardInput.WriteLine line; p.StandardInput.Flush()) with _ -> ()

    [<Runtime.InteropServices.DllImport("user32.dll")>]
    extern bool AllowSetForegroundWindow(int processId)

    /// Back to the game: the stream's window may come in front (it is the one asking).
    let front (p: Diagnostics.Process) =
        if not (isNull p) && not p.HasExited then
            (try AllowSetForegroundWindow p.Id |> ignore with _ -> ())
            tell p "front"
