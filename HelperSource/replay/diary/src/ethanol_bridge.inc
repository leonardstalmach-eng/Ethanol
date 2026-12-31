// Ethanol live replay integration. Modified version based on Dear Diary by githmagl.
// https://github.com/githmagl/dear-diary · GPL-3.0-only, see NOTICE.md.
// Only used in a private replay run. No socket, hot-loading or command execution.
// The worker and script fiber share only the phase. All save operations use the
// existing replay UI's storage API on its normal worker thread.
enum class SwitchPhase { idle, loadingBase, ready, launching };
static std::atomic<SwitchPhase> g_switchPhase{SwitchPhase::idle};

static void ethanolWorker(uint64_t now) {
    static uint64_t checked = 0, accepted = 0;
    if (now - checked < 225) return;
    checked = now;
    static std::string base;
    static uint32_t last = 0;
    static deardiary_replay_ui::LaunchRequest request;
    if (base.empty()) {
        std::vector<deardiary_storage::SaveEntry> entries;
        std::vector<deardiary_storage::CheckpointRec> checkpoints;
        deardiary_storage::PageState page;
        deardiary_storage::ArmedRec armed;
        deardiary_storage::MapBounds bounds;
        g_storage.getSnapshot(entries,checkpoints,armed,page,bounds);
        for (const auto& entry : entries) {
            if (entry.inVault && !entry.id.empty() && entry.id == page.liveAutosaveId) { base = entry.id; break; }
        }
        if (base.empty() && !entries.empty() && now > 0) {
            for (const auto &entry:entries) if (entry.inVault && entry.kind == "manual") { base=entry.id; break; }
        }
        if (!base.empty()) logf("Ethanol live: ready");
    }
    const auto phase = g_switchPhase.load();
    if (phase != SwitchPhase::idle && now-accepted > 180000) {
        logf("Ethanol live: timeout %08X", last);
        g_switchPhase.store(SwitchPhase::idle);
        return;
    }
    if (phase == SwitchPhase::ready) {
        if (g_directSlOp.load() != 0 || g_directLoadPending.load()) return;
        std::string toast;
        g_switchPhase.store(SwitchPhase::launching);
        logf("Ethanol live: arming %08X %08X %08X", last,request.missionScript,request.checkpointHash);
        if (!onReplayUiLaunch(request,toast)) {
            logf("Ethanol live: refused %08X",last);
            g_switchPhase.store(SwitchPhase::idle);
        }
        return;
    }
    if (phase != SwitchPhase::idle) return;
    const auto path = diaryDir() + L"ethanol.request";
    const auto file = CreateFileW(path.c_str(), GENERIC_READ, FILE_SHARE_READ | FILE_SHARE_DELETE, nullptr,
                                  OPEN_EXISTING, FILE_FLAG_OPEN_REPARSE_POINT, nullptr);
    if (file == INVALID_HANDLE_VALUE) return;
    char data[28]={};
    DWORD n=0;
    const bool read = ReadFile(file,data,sizeof(data),&n,nullptr);
    CloseHandle(file);
    if (!read || n!=26 || data[8]!=':' || data[17]!=':') return;
    auto hex = [](const char *bytes) -> uint32_t {
        uint32_t x=0;
        for(int i=0;i<8;i++){
            const char c=bytes[i];
            if (c>='0' && c<='9') x=x*16+c-'0';
            else if (c>='A' && c<='F') x=x*16+c-'A'+10;
            else return 0;
        }
        return x;
    };
    const uint32_t token=hex(data), script=hex(data+9), cp=hex(data+18);
    if (!token || token==last) return;
    last=token;
    bool valid=false;
    request={};
    for (const auto &m:g_storage.getCatalogMissions()) {
        if (!script || !cp || !m.replayable || !m.replayId || m.scriptHash!=script) continue;
        for (const auto &p:m.checkpoints) if (p.hash==cp) {
            request.missionScript=script;
            request.checkpointHash=cp;
            request.ord=p.ord;
            request.missionTitle=m.titleEn;
            valid=true;
            break;
        }
        break;
    }
    std::string toast;
    if (!valid || base.empty() || !g_storage.savesRootFound() || g_directSlOp.load() || g_directLoadPending.load() ||
        !onReplayUiLoadSave(base,false,toast)) {
        logf("Ethanol live: refused %08X",token);
        return;
    }
    accepted=now;
    logf("Ethanol live: switching %08X %08X %08X",token,script,cp);
    g_switchPhase.store(SwitchPhase::loadingBase);
}
