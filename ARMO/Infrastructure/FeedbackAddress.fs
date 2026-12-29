namespace ARMO.Infrastructure

/// Where Help's messages go. The published source has no address: Help's Send says so, unless one is given for a
/// build of your own in MFGSM_FEEDBACK_URL (a Discord webhook, or any server that takes the same multipart post).
module internal FeedbackAddress =
    /// The address, or "" when this build has none.
    let get () = ""
