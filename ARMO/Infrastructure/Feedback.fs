namespace ARMO.Infrastructure

open System
open System.IO
open System.IO.Compression
open System.Net.Http
open System.Net.Http.Headers
open System.Reflection
open System.Security.Cryptography
open System.Text
open System.Text.Json

/// A message to the developer (round 47, Help): the person's own words, the app's and Windows' versions and - only
/// when they tick it - the engine's logs, posted once to the developer's Discord channel. Nothing is ever sent but by
/// the Send button.
/// (1.1.4: every message has its own number, and its logs go as ONE zip named after it - MFGSM-<number>.zip, with
/// report.txt inside - so the developer downloads one file per report and the person can say which one is theirs.)
module Feedback =
    // Where it goes: FeedbackAddress.fs (kept scrambled there). MFGSM_FEEDBACK_URL: another address, for tests.
    let private webhook () =
        match Environment.GetEnvironmentVariable "MFGSM_FEEDBACK_URL" with
        | null | "" -> FeedbackAddress.get ()
        | other -> other

    // Discord takes 2000 characters of text and 10 MB of files: the message is cut to fit, and the zip is made again
    // with less of each log until it fits (of a long log its last part is kept - what happened last is what was wrong).
    let private mostText = 1900
    let private mostZip = 9L * 1024L * 1024L
    let private firstTake = 8L * 1024L * 1024L

    let private version () =
        let v = Assembly.GetEntryAssembly() |> Option.ofObj |> Option.map (fun a -> a.GetName().Version)
        match v with
        | Some v when not (isNull v) -> sprintf "%d.%d.%d" v.Major v.Minor v.Build
        | _ -> "?"

    /// What goes with the message besides the person's words (shown on the page as it is).
    let about () = sprintf "MFG SUPER MOTION %s · Windows %s" (version ()) (Environment.OSVersion.Version.ToString())

    /// A report's own number: the day and five letters (no 0/O or 1/I to mix up), e.g. 261211-K7Q4M.
    let newNumber () =
        let letters = "ABCDEFGHJKLMNPQRSTUVWXYZ23456789"
        let pick = String(Array.init 5 (fun _ -> letters.[RandomNumberGenerator.GetInt32 letters.Length]))
        sprintf "%s-%s" (DateTime.Now.ToString "yyMMdd") pick

    // The last `most` bytes of a file the engine may still be writing.
    let private tail (path: string) (most: int64) =
        use file = new FileStream(path, FileMode.Open, FileAccess.Read, FileShare.ReadWrite ||| FileShare.Delete)
        let take = min file.Length most
        file.Seek(file.Length - take, SeekOrigin.Begin) |> ignore
        let bytes = Array.zeroCreate<byte> (int take)
        let mutable read = 0
        while read < bytes.Length do
            let n = file.Read(bytes, read, bytes.Length - read)
            read <- if n <= 0 then bytes.Length else read + n
        bytes, file.Length

    // The person's own folder name is no business of the report: C:\Users\<name> becomes %USERPROFILE%.
    let private strict = UTF8Encoding(false, true)
    let private clean (bytes: byte[]) =
        let home = Environment.GetFolderPath Environment.SpecialFolder.UserProfile
        if String.IsNullOrEmpty home then bytes
        else
            let text, encoding =
                try strict.GetString bytes, (strict :> Encoding)
                with _ -> Encoding.Latin1.GetString bytes, Encoding.Latin1
            if text.IndexOf(home, StringComparison.OrdinalIgnoreCase) < 0 then bytes
            else encoding.GetBytes(text.Replace(home, "%USERPROFILE%", StringComparison.OrdinalIgnoreCase))

    // One zip: report.txt (number, time, versions, the person's whole message, what is in it) and each file under its
    // name in the zip. take: how much of each file at most.
    let private makeZip (number: string) (words: string) (files: (string * string) list) (take: int64) =
        use memory = new MemoryStream()
        do
            use zip = new ZipArchive(memory, ZipArchiveMode.Create, true)
            let listed = StringBuilder()
            for name, path in files do
                try
                    let bytes, whole = tail path take
                    let entry = zip.CreateEntry(name, CompressionLevel.SmallestSize)
                    entry.LastWriteTime <- DateTimeOffset(File.GetLastWriteTime path)
                    use stream = entry.Open()
                    let kb (n: int64) = (n + 1023L) / 1024L
                    let cut = if int64 bytes.Length < whole then sprintf " (its last %d KB)" (kb (int64 bytes.Length)) else ""
                    let bytes = clean bytes
                    stream.Write(bytes, 0, bytes.Length)
                    listed.AppendLine(sprintf "  %s - %d KB%s, written %s" name (kb whole) cut ((File.GetLastWriteTime path).ToString "yyyy-MM-dd HH:mm:ss")) |> ignore
                with e -> listed.AppendLine(sprintf "  %s - could not be read: %s" name e.Message) |> ignore
            let report =
                StringBuilder()
                    .AppendLine(sprintf "Report %s" number)
                    .AppendLine(sprintf "Sent %s (UTC %s)" (DateTime.Now.ToString "yyyy-MM-dd HH:mm:ss") (DateTime.UtcNow.ToString "yyyy-MM-dd HH:mm:ss"))
                    .AppendLine(about ())
                    .AppendLine()
                    .AppendLine("Message:")
                    .AppendLine(if words = "" then "  (none)" else words)
                    .AppendLine()
                    .AppendLine("Files:")
                    .Append(if listed.Length = 0 then "  (none)\n" else listed.ToString())
                    .ToString()
            let entry = zip.CreateEntry("report.txt", CompressionLevel.SmallestSize)
            use stream = entry.Open()
            let bytes = Encoding.UTF8.GetBytes report
            stream.Write(bytes, 0, bytes.Length)
        memory.ToArray()

    /// Posted once. Ok with the report's number, or Error with what went wrong (no connection, Discord said no).
    /// files: (name in the zip, path) - only the ones that are there are taken; none, and only the message goes.
    let send (message: string) (files: (string * string) list) : Async<Result<string, string>> =
        async {
            let address = webhook ()
            if String.IsNullOrWhiteSpace address then return Error "this build has no address to send to"
            else
                try
                    use client = new HttpClient(Timeout = TimeSpan.FromSeconds 60.0)
                    use form = new MultipartFormDataContent()
                    let number = newNumber ()
                    let words = if isNull message then "" else message.Trim()
                    let files = files |> List.filter (fun (_, path) -> File.Exists path)
                    let text =
                        let all = sprintf "**#%s** · %s\n%s" number (about ()) words
                        if all.Length > mostText then all.Substring(0, mostText) + "…" else all
                    let payload = JsonSerializer.Serialize({| username = "MFG SUPER MOTION"; content = text |})
                    form.Add(new StringContent(payload, Encoding.UTF8, "application/json"), "payload_json")
                    if not (List.isEmpty files) then
                        let mutable take = firstTake
                        let mutable zip = makeZip number words files take
                        while int64 zip.Length > mostZip && take > 128L * 1024L do
                            take <- take / 2L
                            zip <- makeZip number words files take
                        let file = new ByteArrayContent(zip)
                        file.Headers.ContentType <- MediaTypeHeaderValue("application/zip")
                        form.Add(file, "files[0]", sprintf "MFGSM-%s.zip" number)
                    let! answer = client.PostAsync(address, form) |> Async.AwaitTask
                    if answer.IsSuccessStatusCode then return Ok number
                    else return Error(sprintf "%d %s" (int answer.StatusCode) answer.ReasonPhrase)
                with e -> return Error e.Message
        }
