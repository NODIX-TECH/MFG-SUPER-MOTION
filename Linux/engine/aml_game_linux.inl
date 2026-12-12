// aml_game_linux.inl - round 74, MFG SUPER MOTION for Linux: Adaptive Motion Learning's game (Engine\sm_learn.inl,
// LearnGame - Windows asks the window's process; here the layer is in the game, and the layer says who it is).
// What is learnt is kept where the app's Settings list it, as on Windows: ~/.local/share/MFG SUPER MOTION/Learned/
// <name>.aml (XDG_DATA_HOME when set) - the folder the app's own data is in on Linux.
static void LearnGame(const char *program, unsigned w, unsigned h)
{
    LearnState &g = g_learn;
    std::string name = program && *program ? program : "game";
    const size_t slash = name.find_last_of("/\\");
    if (slash != std::string::npos) name = name.substr(slash + 1);
    if (name.size() > 4 && strcasecmp(name.c_str() + name.size() - 4, ".exe") == 0) name.resize(name.size() - 4);
    for (char &c : name) if (strchr("<>:\"/\\|?*", c) || static_cast<unsigned char>(c) < 32) c = '_';
    if (name.empty()) name = "game";
    std::string folder;
    if (const char *xdg = getenv("XDG_DATA_HOME"); xdg && *xdg) folder = xdg;
    else folder = std::string(getenv("HOME") ? getenv("HOME") : ".") + "/.local/share";
    folder += "/MFG SUPER MOTION";
    mkdir(folder.c_str(), 0755);
    folder += "/Learned";
    mkdir(folder.c_str(), 0755);
    wchar_t next[MAX_PATH] = L"";
    if (folder.size() + name.size() < MAX_PATH - 8)
        MultiByteToWideChar(CP_UTF8, 0, (folder + "/" + name + ".aml").c_str(), -1, next, MAX_PATH);
    g.w = w; g.h = h;
    if (wcscmp(next, g.file) == 0) return;
    LearnSave();
    wcscpy_s(g.file, next);
    snprintf(g.game, sizeof(g.game), "%s", name.c_str());
    snprintf(g.title, sizeof(g.title), "%s", name.c_str());
    LearnLoad();
    g.changed = false;
    g.told_state = -1;
    Trace("[aml] %s: %s", g.game, LearnKnown(g.model[0]) || LearnKnown(g.model[1]) ? "learnt before - taken up" :
          (g.model[0].seen || g.model[1].seen) ? "partly learnt before - going on" : "not learnt yet");
}
