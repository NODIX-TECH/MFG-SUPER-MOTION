namespace ARMO.Localization

type Language =
    { Code: string
      Name: string
      RightToLeft: bool
      FontFamily: string }

module Languages =
    let private latin code name = { Code = code; Name = name; RightToLeft = false; FontFamily = "Segoe UI" }
    let private script code name rtl = { Code = code; Name = name; RightToLeft = rtl; FontFamily = "Segoe UI" }
    // (1.1.6: Chinese, Japanese and Korean share characters that each writes in shapes of its own. Left to the system's choice,
    // Japanese and Simplified Chinese came in Traditional Chinese's on a PC whose Windows is in English. Windows' own page font of
    // each - its Latin letters are Segoe UI's - then Linux'; first in the list, for Avalonia asks the system about a missing character
    // and not the rest of the list.)
    let private ideographs code name fonts = { Code = code; Name = name; RightToLeft = false; FontFamily = fonts + ", Segoe UI" }

    // Indices are persisted. Keep existing entries in this order.
    let all =
        [| latin "en" "English"; script "ar" "العربية" true; latin "fr" "Français"
           latin "de" "Deutsch"; latin "es" "Español"; latin "it" "Italiano"
           latin "pt-BR" "Português (Brasil)"; script "ru" "Русский" false
           script "uk" "Українська" false; latin "pl" "Polski"; latin "nl" "Nederlands"
           latin "sv" "Svenska"; latin "da" "Dansk"; latin "nb" "Norsk"; latin "fi" "Suomi"
           latin "cs" "Čeština"; latin "sk" "Slovenčina"; latin "hu" "Magyar"
           latin "ro" "Română"; latin "el" "Ελληνικά"; latin "tr" "Türkçe"
           script "fa" "فارسی" true; script "he" "עברית" true; script "hi" "हिन्दी" false
           script "bn" "বাংলা" false; ideographs "zh-Hans" "简体中文" "Microsoft YaHei UI, Microsoft YaHei, Noto Sans CJK SC"
           ideographs "zh-Hant" "繁體中文" "Microsoft JhengHei UI, Microsoft JhengHei, Noto Sans CJK TC"; ideographs "ja" "日本語" "Yu Gothic UI, Meiryo UI, Meiryo, Noto Sans CJK JP"
           ideographs "ko" "한국어" "Malgun Gothic, Noto Sans CJK KR"; latin "id" "Bahasa Indonesia" |]

    let count = all.Length
    let at index = all[if index >= 0 && index < count then index else 0]
    let names = all |> Array.map _.Name
