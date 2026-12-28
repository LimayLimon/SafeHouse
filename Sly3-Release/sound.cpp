// The game's sound module (see sound.h). Ported from the reference port's readable C++ (Sly2-Reference
// game/sound.cpp, sound_c.cpp, sound_p3.cpp: verified ports of 0x1FAF70..0x1FF390) and the original's code for
// the rest (0x1FB0C0, 0x1FC270, 0x1FBEE0, 0x1FBF00, 0x1FBFB0, 0x1FE310, 0x1FE3F8, 0x1FE5B8, 0x1FE9C8).
// The 989snd / spiop commands are direct calls (snd989.h, spiop.h); their asynchronous callbacks run at once.

#include "sound.h"
#include "game/sly3.h"
#include "region.h"
#include "../platform/platform.h"
#include <execinfo.h>
extern int g_iframeMain;  // (game.cpp: debug prints)

#include "audio.h"
#include "flacfile.h"
#include "bis.h"
#include "clock.h"
#include "loadtrace.h"
#include "snd989.h"
#include "spiop.h"
#include "langstore.h"
#include "splicetypes.h"

#include <unordered_set>
#include <algorithm>
#include <chrono>
#include <cmath>
#include <cstdio>
#include <cstring>
#include <cstdlib>
#include <fstream>
#include <filesystem>
#include <functional>
#include <thread>

constinit SNDHOOKS g_sndhooks;
DIALOGSUB g_dialogsub;
SOUNDMGR g_sound;
SOUNDMGR* g_psoundKeptLoad = nullptr;   // (PC addition, pcloader.h: a kept world's music block goes here)

namespace
{
// The previous world's streams, kept while sound objects may still point at them.
std::deque<SNDSTREAM> s_adialogOld, s_amusicOld;
std::vector<std::unique_ptr<SNDSTREAM>> s_apresidentOld;

float GLimit01(float g) { return std::clamp(g, 0.0f, 1.0f); }

// Optional player-controlled Carmelita barks, independent of the mission dialog stream.
std::unique_ptr<CPcmStream> s_pcCarmVoice;
// A separate PCM voice: no native dialog ID, speaker binding, bank or script.
struct ENCOUNTERVOICE3 {
    void* owner=nullptr; // identity only; never dereferenced by the sound thread
    bool defeated=false;
    bool defeatStarted=false;
    bool paused=false;
    int priority=-1;
    glm::vec3 position{0.f};
    std::unique_ptr<CPcmStream> stream;
};
ENCOUNTERVOICE3 s_encounterVoice;
// Independent input-driven voice channel. It never uses the native dialog ID table.
struct GUESTSONGVOICE3{
    void* owner=nullptr;
    glm::vec3 position{0.f};
    bool paused=false;
    std::unique_ptr<CPcmStream> stream;
} s_guestSongVoice;
void StopGuestSongVoiceLocked(){s_guestSongVoice={};}

void StopEncounterClipLocked()
{
    s_encounterVoice.stream.reset();
    s_encounterVoice.priority=-1;
    s_encounterVoice.paused=false;
}
void ResetEncounterVoiceLocked()
{
    StopEncounterClipLocked();
    s_encounterVoice={};
}

void StopPcCarmVoiceLocked()
{
    s_pcCarmVoice.reset();
}

void UpdatePcCarmVoiceLocked(bool fRunning)
{
    if (!s_pcCarmVoice) return;
    if (!fRunning || g_sound.sndDialog || s_pcCarmVoice->CBufferQueued() == 0)
    {
        StopPcCarmVoiceLocked();
        return;
    }
    const float g = GLimit01(g_sound.agChannel[2]);
    s_pcCarmVoice->SetLevels(kStreamGain * g * g, kStreamGain * g * g);
}

// ps2_cvt_w: float to int, truncating (the volume compares at 1/1024)
int CvtW(float g) { return static_cast<int>(g); }

bool FNearOrigin(const glm::vec3& v)
{
    return std::fabs(v.x) < 0.0001f && std::fabs(v.y) < 0.0001f && std::fabs(v.z) < 0.0001f;
}

// Sly1-Release util.cpp GSmooth / CSolveQuadratic (0x11D018 in Sly 2). (Moves to util.cpp when it exists.)
int CSolveQuadraticSnd(float a, float b, float c, float* solutions)
{
    const float delta = b * b - a * c * 4.0f;
    if (delta < 0.0f) return 0;
    const float sqrtOver2a = std::sqrt(delta) / (a + a);
    const float bOver2a = b / (a + a);
    if (std::fabs(sqrtOver2a) < 0.0001f)
    {
        solutions[0] = -bOver2a;
        return 1;
    }
    solutions[0] = -bOver2a + sqrtOver2a;
    solutions[1] = -bOver2a - sqrtOver2a;
    return 2;
}

float GSmoothSnd(float gCur, float gTarget, float dt, const SMP* psmp)
{
    float delta = gCur - gTarget;
    const bool isNegative = delta < 0.0f;
    if (isNegative) delta = -delta;
    const float acc = psmp->svFast, vSlow = psmp->svSlow, dtFast = psmp->dtFast;
    const float accelDist = (vSlow + acc) * dtFast * 0.5f;
    bool finalStepHandled = false;
    if (accelDist <= delta)
    {
        const float accelTime = (delta - accelDist) / acc;
        if (dt <= accelTime)
        {
            delta -= acc * dt;
            finalStepHandled = true;
        }
        else
        {
            dt -= accelTime;
            delta = accelDist;
        }
    }
    if (!finalStepHandled)
    {
        float t2[2] = {0.0f, 0.0f};
        const float a = (acc - vSlow) / (2.0f * dtFast), b = vSlow, c = -delta;
        if (CSolveQuadraticSnd(a, b, c, t2) && t2[0] > dt)
        {
            const float t = t2[0] - dt;
            const float accelRate = (acc - vSlow) / dtFast;
            delta = (vSlow * t) + (0.5f * accelRate * t * t);
        }
        else
            delta = 0.0f;
    }
    return isNegative ? gTarget - delta : gTarget + delta;
}

bool FBusy(const CSnd* p) { return p->m_cbusy != 0 || (p->m_grfDirty & 1) != 0; }

CSndVoice* PvoiceTop()
{
    return g_sound.asndMusic.empty() ? nullptr : static_cast<CSndVoice*>(g_sound.asndMusic.back().get());
}

// orig: 0x1FD080 (where a stream is: 1 the music list, 0 the resident one, 2 a dialog line): spiop's track index (orig3: 0x246EF0, the same C in the Sly 3 decomp)
int ItrackFromStream(const SNDSTREAM* p)
{
    for (const SNDSTREAM& m : g_sound.amusic)
        if (&m == p) return 1;
    return p == g_sound.president.get() && p ? 0 : 2;
}

// The 3D attenuation of a point (0x1FB778): the falloff of its distance to the listener over [sStart, sEnd],
// the pan in degrees (0 when inaudible).
void Attenuate(const glm::vec3& pos, float sStart, float sEnd, float* pg, int* ppan, float* ps = nullptr)
{
    // orig3 0x245440's two-player branch (SW +0x4FA4): the louder of the two players' falloffs (their characters'
    // positions); the pan centred when both hear it, else to the side of the one who does (player 1 -90, player 2 +90)
    if (glm::vec3 apos[2]; g_sndhooks.pfnListeners2p)
        if (bool afHave[2] = {false, false}; g_sndhooks.pfnListeners2p(apos, afHave))
        {
            float ag[2] = {0.0f, 0.0f};
            for (int i = 0; i < 2; ++i)
                if (afHave[i]) ag[i] = GLimit01((sEnd - glm::length(pos - apos[i])) / (sEnd - sStart));
            if (pg) *pg = std::max(ag[0], ag[1]);
            if (ps) *ps = std::min(afHave[0] ? glm::length(pos - apos[0]) : 3.4e38f, afHave[1] ? glm::length(pos - apos[1]) : 3.4e38f);
            if (ppan) *ppan = ag[0] > 0.0f && ag[1] > 0.0f ? 0 : ag[0] > 0.0f ? -90 : ag[1] > 0.0f ? 90 : 0;
            return;
        }
    glm::vec3 posEar{};
    glm::mat3 mat(1.0f);
    if (!g_sndhooks.pfnListener || !g_sndhooks.pfnListener(&posEar, &mat))
    {
        if (pg) *pg = 1.0f;
        if (ppan) *ppan = 0;
        return;
    }
    const glm::vec3 d = pos - posEar;
    const float len = std::sqrt(glm::dot(d, d));
    if (ps) *ps = len;
    const float g = GLimit01((sEnd - len) / (sEnd - sStart));
    if (pg) *pg = g;
    if (!ppan) return;
    if (g > 0.0f)
    {
        const glm::vec3 r = mat * d;
        float ang = std::atan2(-r.y, r.x);
        if (sEnd < sStart) ang += 3.14159265f;
        *ppan = CvtW(ang * 57.29578f);
    }
    else
        *ppan = 0;
}
// Gain and position are supplied by the existing listener logic (single or split).
void SetPositionalVoiceLevelsLocked(CPcmStream& stream,const glm::vec3& position)
{
    float gain=0.f;
    int pan=0;
    Attenuate(position,600.f,6000.f,&gain,&pan);
    const float channel=GLimit01(g_sound.agChannel[2]);
    const float volume=kStreamGain*channel*channel*GLimit01(g_sound.gMaster)*gain;
    const float side=std::clamp(std::sin(float(pan)*0.01745329252f),-1.f,1.f);
    stream.SetLevels(volume*(1.f-std::max(0.f,side)),
                     volume*(1.f+std::min(0.f,side)));
}
void SetEncounterLevelsLocked(CPcmStream& stream){SetPositionalVoiceLevelsLocked(stream,s_encounterVoice.position);}
void UpdateGuestSongVoiceLocked(bool running){
    auto& v=s_guestSongVoice;
    if(!v.stream)return;
    if(g_sound.sndDialog||v.stream->CBufferQueued()==0){StopGuestSongVoiceLocked();return;}
    if(!running){
        if(!v.paused)v.stream->Stop();
        v.paused=true;return;
    }
    SetPositionalVoiceLevelsLocked(*v.stream,v.position);
    if(v.paused)v.stream->Start();
    v.paused=false;
}
void UpdateEncounterVoiceLocked(bool running)
{
    if(!s_encounterVoice.stream) return;
    if(g_sound.sndDialog || s_encounterVoice.stream->CBufferQueued()==0) {
        StopEncounterClipLocked(); return;
    }
    if(!running) {
        if(!s_encounterVoice.paused) s_encounterVoice.stream->Stop();
        s_encounterVoice.paused=true; return;
    }
    SetEncounterLevelsLocked(*s_encounterVoice.stream);
    if(s_encounterVoice.paused) s_encounterVoice.stream->Start();
    s_encounterVoice.paused=false;
}
}  // namespace

// ---------------------------------------------------------------------------------------------------------
// References

CSndRef::CSndRef(CSnd* p) : m_p(p)
{
    if (m_p) m_p->AddRef();
}

CSndRef& CSndRef::operator=(const CSndRef& o)
{
    if (o.m_p) o.m_p->AddRef();
    CSnd* pOld = m_p;
    m_p = o.m_p;
    if (pOld) pOld->Release();
    return *this;
}

CSndRef::~CSndRef()
{
    if (m_p) m_p->Release();
}

// ---------------------------------------------------------------------------------------------------------
// CSnd

// orig: 0x1FC0A0 / 0x1FCCA0 (the last reference destroys the object)
void CSnd::Release()
{
    if (--m_cref == 0) delete this;
}

bool CSnd::FPlaying() const { return m_h != 0 || m_cbusy != 0 || (m_grfDirty & 1) != 0; }

// orig: 0x1FB0C0 (start unless playing: start + volume / pan / pitch, paused when locked, 3D when attached or
// away from the origin)
void CSnd::Start()
{
    if (FPlaying()) return;
    uint32_t m = m_cpause > 0 ? 0x1F3u : 0x1F1u;
    if (m_psrc || !FNearOrigin(m_pos)) m |= 0x200;
    SetDirty(m, m);
}

// orig: 0x1FB018 (orig3: 0x244C28, the same C in the Sly 3 decomp)
void CSnd::Pause()
{
    if (++m_cpause == 1) SetDirty(6, 2);
}

// orig: 0x1FB060 (orig3: 0x244C70, the same C in the Sly 3 decomp)
void CSnd::Resume()
{
    if (--m_cpause == 0) SetDirty(6, 4);
}

// orig: 0x1FB098 (every dirty bit cleared but stop)
void CSnd::Stop(float tFade)
{
    m_tFade = tFade;
    SetDirty(0x1FFF, 8);
}

// orig: 0x1FB1F8 (orig3: 0x244E08, the same C in the Sly 3 decomp)
void CSnd::SetVolume(float x)
{
    const float g = GLimit01(x);
    if (CvtW(g * 1024.0f) != CvtW(m_gVol * 1024.0f))
    {
        m_gVol = g;
        SetDirty(0x10, 0x10);
    }
}

// orig: 0x1FB268
void CSnd::SetPan(int n)
{
    const int m = n % 360;
    const int d = m > -1 ? m : m + 360;
    if (d != m_pan)
    {
        m_pan = d;
        SetDirty(0x20, 0x20);
    }
}

// orig: 0x1FB2C0 (orig3: 0x244ED0, the same code in Sly 3)
void CSnd::SetPitch(float g)
{
    if (g == m_pitch) return;
    m_pitch = g;
    SetDirty(0x40, 0x40);
}

// orig: 0x1FB2F8
void CSnd::SetSource(void* psrc)
{
    m_psrc = psrc;
    if (psrc)
    {
        SetDirty(0x200, 0x200);
        return;
    }
    if (FNearOrigin(m_pos)) SetDirty(0x200, 0);
}

// orig: 0x1FB3F0 (orig3: 0x245000, the same code in Sly 3)
void CSnd::SetPosition(const glm::vec3& v)
{
    m_pos = v;
    if (!FNearOrigin(v)) SetDirty(0x200, 0x200);
    else if (!m_psrc) SetDirty(0x200, 0);
}

// orig: 0x1FB4F0 (orig3: 0x245100, the same C in the Sly 3 decomp)
void CSnd::SetFalloff(float a, float b)
{
    if (b <= a) b = a + 1.0f;
    m_sEnd = b;
    m_sStart = a;
}

// orig: 0x1FB658 (+ 0x1FB6A8 / 0x1FB710: on the active list while any bit is set, holding a reference) (orig3: 0x245320, the same C in the Sly 3 decomp)
void CSnd::SetDirty(uint32_t m, uint32_t v)
{
    m &= 0xFFFF;
    v &= 0xFFFF;
    m_grfDirty = static_cast<uint16_t>((m_grfDirty & ~m) | (v & m));
    auto& a = g_sound.apsndActive;
    const auto it = std::find(a.begin(), a.end(), this);
    if (m_grfDirty)
    {
        if (it == a.end())
        {
            AddRef();
            a.push_back(this);
        }
    }
    else if (it != a.end())
    {
        *it = nullptr;  // (removed after the frame's walk: UpdateSoundMgr compacts the list)
        Release();
    }
}

// orig: 0x1FB710 (off the active list, its bits kept) (orig3: 0x2453D8, the same C in the Sly 3 decomp)
void CSnd::RemoveActive()
{
    auto& a = g_sound.apsndActive;
    const auto it = std::find(a.begin(), a.end(), this);
    if (it == a.end()) return;
    *it = nullptr;  // (compacted after the frame's walk)
    Release();
}

// orig: 0x1FB528 (the 3D update of a sound attached to a source or at a position)
void CSnd::Update3D()
{
    if (m_psrc && g_sndhooks.pfnFSourceAlive && !g_sndhooks.pfnFSourceAlive(m_psrc))
    {
        Stop(0.0f);
        return;
    }
    const glm::vec3 v = m_psrc && g_sndhooks.pfnSourcePosWorld ? g_sndhooks.pfnSourcePosWorld(m_psrc, m_pos) : m_pos;
    float g = 1.0f, s = m_sPrev;
    int pan = 0;
    Attenuate(v, m_sStart, m_sEnd, &g, &pan, &s);
    const float r = m_gVol * g;
    if (const char* selected = std::getenv("SLY2N_SNDSCRIPT"); selected && (m_grfDirty & 1))
        if (auto* plain = dynamic_cast<CSndPlain*>(this); plain && plain->m_sfxid == std::atoi(selected))
        {
            glm::vec3 listener(0.0f);
            glm::mat3 camera(1.0f);
            if (g_sndhooks.pfnListener) g_sndhooks.pfnListener(&listener, &camera);
            std::printf("sndscript attenuate id %d sound %p source %.2f %.2f %.2f listener %.2f %.2f %.2f "
                        "range %.1f %.1f gain %.6f pan %d\n", plain->m_sfxid, static_cast<void*>(this),
                        v.x, v.y, v.z, listener.x, listener.y, listener.z, m_sStart, m_sEnd, r, pan);
        }
    if (CvtW(r * 1024.0f) != CvtW(m_gVolCur * 1024.0f))
    {
        if (m_gVolCur == 0.0f) OnAudible(0);
        else if (r == 0.0f) OnAudible(1);
        m_gVolCur = r;
        SetDirty(0x10, 0x10);
    }
    SetPan(pan);
    // orig3 0x245138's Doppler (Sly 3): with a source and a strength, the approach speed (the distance's drop over the
    // frame's dt, cm/s -> mph x 0.0223694) through 989snd's snd_GetDopplerPitchMod (0x291DD0: x 1524 / 741) times the
    // strength; 0 while the start is pending
    if (m_psrc && m_gDoppler != 0.0f)
    {
        if (m_grfDirty & 1) m_dpmDoppler = 0;
        else if (const float dt = g_sndhooks.pfnDtGame ? g_sndhooks.pfnDtGame() : 0.0f; dt > 0.0f)
        {
            const int mph = static_cast<int>((m_sPrev - s) / dt * 0.02236936241388321f);
            const int n = static_cast<int>(m_gDoppler * static_cast<float>(mph * 1524 / 741));
            if (n != m_dpmDoppler)
            {
                m_dpmDoppler = n;
                SetDirty(0x40, 0x40);
            }
        }
    }
    m_sPrev = s;
}

// orig: 0x1FB8E0 (the frame update of an active sound)
void CSnd::UpdateFrame()
{
    CSndRef lock(this);
    if (m_grfDirty & 0x200) Update3D();
    else m_gVolCur = m_gVol;
    uint32_t fl = m_grfDirty;
    if (fl & 1)
    {
        StartIop();
        if (Kind() == 1) SetDirty(0x400, 0x400);
    }
    else if (m_h)
    {
        if (fl & 8)
        {
            StopIop();
            m_h = 0;
            SetDirty(0x1DFF, 0);
        }
        else
        {
            if (fl & 0x1C00) Requests();
            if (m_cbusy) return;
            if (m_grfDirty & 0x1F0)
            {
                SendChanges();
                SetDirty(0x1F0, 0);
            }
            fl = m_grfDirty;
            if (fl & 2)
            {
                PauseIop();
                SetDirty(2, 0);
            }
            else if (fl & 4)
            {
                ResumeIop();
                SetDirty(4, 0);
            }
        }
    }
    else if (!m_cbusy && !(fl & 0x200))
        SetDirty(0x1FFF, 0);
}

// ---------------------------------------------------------------------------------------------------------
// CSndPlain

// orig: 0x1FBBC8 (+ the base constructor 0x1FAFD0): starts at once
CSndPlain::CSndPlain(int sfxid) : m_sfxid(sfxid) { SetDirty(1, 1); }

// orig: 0x1FBC20 (the sound's bank entry: 2 a looper)
constinit bool (*g_pfnPcSndBank)(const void* psrc, int sfxid, uint32_t* phbank, int* pisound, int* pkind) = nullptr;

// (PC addition, pcloader.h: a kept world's sound plays from its own bank; the running world's otherwise)
bool CSndPlain::FResolve(uint32_t* phbank, int* pisound, int* pkind) const
{
    if (m_hbankPc)
    {
        *phbank = m_hbankPc;
        *pisound = m_isoundPc;
        *pkind = m_kindPc;
        return true;
    }
    return g_pfnPcSndBank && m_psrc && g_pfnPcSndBank(m_psrc, m_sfxid, phbank, pisound, pkind);
}

CSndPlain* PsndNewPlainBank(int sfxid, uint32_t hbank, int isound, int kind)
{
    CSndPlain* p = PsndNewPlain(sfxid);
    p->m_hbankPc = hbank;
    p->m_isoundPc = isound;
    p->m_kindPc = kind;
    return p;
}

void UsePcCopyBank(CSnd* psnd, const void* pcopy)
{
    CSndPlain* p = dynamic_cast<CSndPlain*>(psnd);
    if (!p || !pcopy || !g_pfnPcSndBank) return;
    uint32_t hbank = 0;
    int isound = -1, kind = 0;
    if (!g_pfnPcSndBank(pcopy, p->m_sfxid, &hbank, &isound, &kind)) return;
    p->m_hbankPc = hbank;
    p->m_isoundPc = isound;
    p->m_kindPc = kind;
}

int CSndPlain::Kind()
{
    uint32_t hbank = 0;
    int isound = -1, kind = 0;
    if (FResolve(&hbank, &isound, &kind)) return isound < 0 ? -1 : kind;
    const int i = IsoundFromSfxid(m_sfxid);
    return i < 0 ? -1 : g_sound.aflagsSound[i];
}

// orig: 0x1FBC58 (the 0x30-byte SndPlayParams; a looper keeps its handle (asynchronous, callback 0x1FBAF8),
// a one-shot is fire and forget; then the mood check of sounds 0x6F / 0x73 / 0x15)
void CSndPlain::StartIop()
{
    uint32_t hbankPc = 0;
    int isoundPc = -1, kindPc = 0;
    const bool fPc = FResolve(&hbankPc, &isoundPc, &kindPc);   // (PC addition: a kept world's bank)
    const int isound = fPc ? isoundPc : IsoundFromSfxid(m_sfxid);
    const uint32_t hbank = fPc ? hbankPc : g_sound.hbank;
    if (static const char* s_sz = std::getenv("SLY2N_SNDSTART"); s_sz && std::atoi(s_sz) == m_sfxid)   // (debug: why a sound starts or not)
        std::printf("sndstart: sfx %d isound %d bank %u dirty 0x%X vol %.3f kind %d frame %d\n", m_sfxid, isound, hbank, m_grfDirty, m_gVolCur,
                    fPc ? kindPc : isound >= 0 && isound < int(g_sound.aflagsSound.size()) ? g_sound.aflagsSound[isound] : -1, g_iframeMain);
    if (static const bool s_fSrc = std::getenv("SLY2N_SNDSRC") != nullptr; s_fSrc)   // (debug: the bank each start resolves to)
        std::printf("sndsrc: sfx %d -> %s bank sound %d src %p frame %d\n", m_sfxid, fPc ? "kept" : "running", isound, m_psrc, g_iframeMain);
    if (isound < 0 || !hbank)
    {
        SetDirty(0x1FFF, 0);
        return;
    }
    if (m_grfDirty & 2)  // started paused: 0x1FB710, off the active list with its bits kept (a later Resume's
    {                    // SetDirty(6, 4) puts it back and it starts then; natively it was dropped: audit 2026-11 S1)
        RemoveActive();
        return;
    }
    SNDPLAYPARAMS m;
    m.mask = 3;
    m.hbank = hbank;
    m.isound = isound;
    if (m_grfDirty & 0x10)
    {
        m.mask |= SNDPPM_Vol;
        m.vol = CvtW(m_gVolCur * 1024.0f);
    }
    if (m_grfDirty & 0x20)
    {
        m.mask |= SNDPPM_Pan;
        m.pan = m_pan;
    }
    if (m_grfDirty & 0x40)
    {
        m.mask |= SNDPPM_PitchMod;
        m.pm = static_cast<int16_t>(CvtW(m_pitch * 1524.0f));
    }
    if ((fPc ? kindPc : g_sound.aflagsSound[isound]) == 2)
    {
        m_cbusy = 1;
        CSndRef keep(this);
        const uint32_t h = snd_PlaySoundEx(m);
        SetDirty(0x7F, 0);
        // orig: 0x1FBAF8 (the callback: the handle, not busy)
        m_h = h;
        m_cbusy = 0;
        return;
    }
    snd_PlaySoundEx(m);
    SetDirty(0x1FFF, 0);
    // a footstep of the player character (0x6F Sly / 0x73 Bentley / 0x15 Murray): the mood sound (0x1FEED0: the
    // sneak stem's "bing" on each step, R32)
    // (orig3 0x245AC0: also 0x93 / 0x94 / 0x95, the Guru, the Panda King, Penelope)
    if ((m_sfxid == 0x6F || m_sfxid == 0x73 || m_sfxid == 0x15 || m_sfxid == 0x93 || m_sfxid == 0x94 || m_sfxid == 0x95) && g_sndhooks.pfnFMoodStep &&
        g_sndhooks.pfnFMoodStep(m_sfxid))
        StepSoundMood();
}

// orig: 0x1FBE80 (a fade over +0x48 s with AutoVol -4 in 240ths, or at once) (orig3: 0x245D40, the same C in the Sly 3 decomp)
void CSndPlain::StopIop()
{
    if (m_tFade > 0.0f) snd_AutoVol(m_h, -4, CvtW(m_tFade * 240.0f), 2);
    else snd_StopSound(m_h);
}

void CSndPlain::PauseIop() { snd_PauseSound(m_h); }      // orig: 0x1FBEE0
void CSndPlain::ResumeIop() { snd_ContinueSound(m_h); }  // orig: 0x1FBF00

// orig: 0x1FBF20 (volume in 1024ths, pan, pitch in 12ths)
void CSndPlain::SendChanges()
{
    const uint32_t fl = m_grfDirty;
    if (!(fl & 0x70)) return;
    uint32_t m = 0;
    int vol = 0, pm = 0;
    if (fl & 0x10)
    {
        m = 1;
        vol = CvtW(m_gVolCur * 1024.0f);
    }
    if (fl & 0x20) m |= 4;
    if (fl & 0x40)
    {
        m |= 8;
        pm = CvtW(m_pitch * 1524.0f) + m_dpmDoppler;   // (orig3 0x245DE0: x 1524 as the start, plus the Doppler; Sly 2's x 12)
    }
    snd_SetSoundParams(m_h, m, vol, m_pan, pm, 0);
}

// orig: 0x1FBFB0 (poll "still playing": callback 0x1FBB30, at once here) (orig3: 0x245E78, the same C in the Sly 3 decomp)
void CSndPlain::Requests()
{
    if (!(m_grfDirty & 0x400)) return;
    CSndRef keep(this);
    const uint32_t f = snd_SoundIsStillPlaying(m_h);
    SetDirty(0x400, 0);
    // orig: 0x1FBB30
    if (!f) Stop(0.0f);
    else SetDirty(0x400, 0x400);
}

// orig: 0x1FC018 (audible again: start; inaudible: a looper stops but keeps its 3D update, others stop) (orig3: 0x245EE0, the same code in Sly 3)
void CSndPlain::OnAudible(int fInaudible)
{
    if (!fInaudible)
    {
        Start();
        return;
    }
    SetDirty(Kind() == 2 ? 0x1FFu : 0x3FFu, 8);
}

// ---------------------------------------------------------------------------------------------------------
// CSndVoice

// orig: 0x1FC190 (six voice volumes 1; paused when its channel's kind-2 volume is 0 or the manager is paused)
CSndVoice::CSndVoice(SNDSTREAM* pstream, uint32_t flags) : m_pstream(pstream), m_flags(flags)
{
    m_agVoice.fill(1.0f);
    SetDirty(0x801, 0x801);
    const int k = ItrackFromStream(pstream);
    if (g_sound.agVol[2][k] == 0.0f) Pause();
    if (g_sound.fMusicPaused) Pause();
}

// orig: 0x1FC270 (orig3: 0x246120, the same C in the Sly 3 decomp)
void CSndVoice::Start()
{
    if (FPlaying()) return;
    CSnd::Start();
    m_tPlay = 0.0;
    m_grfVoiceChanged = 0xF;
}

int CSndVoice::Kind() { return (m_flags & 4) ? 2 : 1; }  // orig: 0x1FC4F8 (orig3: 0x2463A0, the same code in Sly 3)

// orig: 0x1FC510 ('SUKR' 1 {sector, vol, pan, track, flags | 1 (paused), headset}; callback 0x1FCBA8)
void CSndVoice::StartIop()
{
    const int n = ItrackFromStream(m_pstream);
    if (!m_pstream || m_pstream->fk.cb == 0)
    {
        SetDirty(0x1FFF, 0);
        return;
    }
    Pause();
    const bool fHeadset = n == 2 && (FControllerSpeakerOutputReady() ||
                                   (g_sound.fEffect && !m_pstream->fNoHeadset));
    m_cbusy = 1;
    CSndRef keep(this);
    const uint32_t id = SpiopStart(m_pstream->fk.isector, CvtW(m_gVolCur * 1024.0f), m_pan, n, m_flags | 1, fHeadset);
    SetDirty(0x3F, 0);
    // orig: 0x1FCBA8 (the callback: its id, or failed: resumed and stopped)
    m_h = id;
    if (id) SetDirty(0x1000, 0x1000);
    else
    {
        Resume();
        m_cbusy = 0;
        if (!(m_grfDirty & 8)) Start();
    }
}

void CSndVoice::StopIop() { SpiopStop(m_h); }        // orig: 0x1FC698
void CSndVoice::PauseIop() { SpiopPause(m_h); }      // orig: 0x1FC6D0
void CSndVoice::ResumeIop() { SpiopContinue(m_h); }  // orig: 0x1FC708

// orig: 0x1FC740 ('SUKR' 5: volume / pan / pitch; 'SUKR' 6 per changed voice)
void CSndVoice::SendChanges()
{
    const uint32_t fl = m_grfDirty;
    if (fl & 0x70)
    {
        uint32_t f = 0;
        int vol = 0, pitch = 0;
        if (fl & 0x10)
        {
            f = 1;
            vol = CvtW(m_gVolCur * 1024.0f);
        }
        if (fl & 0x20) f |= 4;
        if (fl & 0x40)
        {
            f |= 8;
            pitch = CvtW(m_pitch * 1524.0f);   // (orig3 0x2465E0: x 1524; Sly 2's 0x1FC740 x 12)
        }
        SpiopSetParams(m_h, f, vol, m_pan, pitch);
    }
    if (m_grfDirty & 0x180)
    {
        for (int i = 0; i < 6; ++i)
            if (m_grfVoiceChanged & (1u << i)) SpiopSetChannel(m_h, i, CvtW(m_agVoice[i] * 1024.0f), m_apanVoice[i]);
        m_grfVoiceChanged = 0;
    }
}

// orig: 0x1FC878 (poll "started" ('SUKR' 7, callback 0x1FCC30) and "active" ('SUKR' 8, callback 0x1FBB30); the
// play clock runs by the manager's raw elapsed time while not paused)
void CSndVoice::Requests()
{
    if (m_grfDirty & 0x1000)
    {
        CSndRef keep(this);
        const int f = SpiopFStarted(m_h);
        SetDirty(0x1000, 0);
        // orig: 0x1FCC30
        if (f)
        {
            m_cbusy = 0;
            Resume();
        }
        else
            SetDirty(0x1000, 0x1000);
    }
    if (m_cbusy) return;
    if (m_grfDirty & 0x400)
    {
        CSndRef keep(this);
        const int f = SpiopFActive(m_h);
        SetDirty(0x400, 0);
        // orig: 0x1FBB30
        if (!f) Stop(0.0f);
        else SetDirty(0x400, 0x400);
    }
    if (!(m_grfDirty & 0x800)) return;
    if (m_cpause > 0) return;
    m_tPlay += g_sound.tClock - g_sound.tClockPrev;
}

// orig: 0x1FC2E0 (orig3: 0x246190, the same C in the Sly 3 decomp)
void CSndVoice::SetVoiceVolume(int k, float g)
{
    if (k < 0 || k >= 6) return;
    const float f = GLimit01(g);
    if (CvtW(f * 1024.0f) != CvtW(m_agVoice[k] * 1024.0f))
    {
        m_grfVoiceChanged |= 1u << k;
        m_agVoice[k] = f;
        SetDirty(0x80, 0x80);
    }
}

// orig: 0x1FC380 (orig3: 0x246230, the same C in the Sly 3 decomp)
void CSndVoice::SetVoicePan(int k, int deg)
{
    if (k < 0 || k >= 6) return;
    const int m = deg % 360;
    const int n = m > -1 ? m : m + 360;
    if (n == m_apanVoice[k]) return;
    m_grfVoiceChanged |= 1u << k;
    m_apanVoice[k] = n;
    SetDirty(0x100, 0x100);
}

// orig: 0x1FC408
void CSndVoice::AddVoiceFalloff(int k, void* psrc, float sStart, float sEnd, float g)
{
    if (k < 0 || k >= 6 || m_aafalloff[k].size() >= 8) return;
    SetDirty(0x200, 0x200);
    FALLOFF f{psrc, sStart, sEnd, g};
    if (f.sStart == f.sEnd) f.sEnd += 1.0f;
    m_aafalloff[k].push_back(f);
}

// orig: 0x1FC9B0 (its own source unless at the origin without one; each voice's loudest falloff entry, the pan
// of the only live one)
void CSndVoice::Update3D()
{
    if (m_psrc || !FNearOrigin(m_pos)) CSnd::Update3D();
    for (int i = 0; i < 6; ++i)
    {
        if (m_aafalloff[i].empty()) continue;
        float g = 0.0f;
        int pan = 0;
        bool fFirst = true;
        int cLive = 0;
        for (const FALLOFF& f : m_aafalloff[i])
        {
            if (!f.psrc) continue;
            if (g_sndhooks.pfnFSourceAlive && !g_sndhooks.pfnFSourceAlive(f.psrc)) continue;
            if (!g_sndhooks.pfnSourcePosWorld) continue;
            cLive++;
            float gf = 0.0f;
            Attenuate(g_sndhooks.pfnSourcePosWorld(f.psrc, glm::vec3(0.0f)), f.sStart, f.sEnd, &gf,
                      fFirst ? &pan : nullptr);
            fFirst = false;
            g = std::max(gf * f.g, g);
        }
        if (cLive != 1) pan = 0;
        SetVoicePan(i, pan);
        SetVoiceVolume(i, g);
    }
}

// ---------------------------------------------------------------------------------------------------------
// The manager

// orig: 0x1FBB90

CSndPlain* PsndNewPlain(int sfxid)
{
    static const bool s_fLog = std::getenv("SLY2N_SNDLOG") != nullptr;
    if (s_fLog) std::printf("sound: sfx %d (bank sound %d) frame %d\n", sfxid, IsoundFromSfxid(sfxid), g_iframeMain);
    if (static const char* s_sz = std::getenv("SLY2N_SNDBT"); s_sz && std::atoi(s_sz) == sfxid)   // (debug: who makes the sound)
    {
        static int s_c = 0;
        if (s_c++ < 3)
        {
            void* a[10];
            std::fflush(stdout);
            backtrace_symbols_fd(a, backtrace(a, 10), 1);
        }
    }
    return new CSndPlain(sfxid);
}

// orig: 0x1FC138 (orig3: 0x245FE8, the same C in the Sly 3 decomp)
CSndVoice* PsndNewVoice(SNDSTREAM* pstream, uint32_t flags)
{
    if (!pstream) return nullptr;
    return new CSndVoice(pstream, flags);
}

CSnd* PsndStartSound(int sfxid, float gVol, int pan, void* psrc, const glm::vec3* ppos)
{
    std::lock_guard<std::recursive_mutex> lock(g_mtxSound);
    CSndPlain* p = PsndNewPlain(sfxid);
    p->SetVolume(gVol);
    if (pan) p->SetPan(pan);
    if (ppos) p->SetPosition(*ppos);
    p->SetSource(psrc);
    return p;
}

SNDSTREAM* PstreamFindDialog(int id)  // orig: 0x1FCFA0 (newest first) (orig3: 0x246E10, the same code in Sly 3)
{
    for (auto it = g_sound.adialog.rbegin(); it != g_sound.adialog.rend(); ++it)
        if (it->id == id) return &*it;
    return nullptr;
}

SNDSTREAM* PstreamFindMusic(int id)  // orig: 0x1FCFF8 (newest first) (orig3: 0x246E68, the same code in Sly 3)
{
    for (auto it = g_sound.amusic.rbegin(); it != g_sound.amusic.rend(); ++it)
        if (it->id == id) return &*it;
    return nullptr;
}

// orig: 0x1FE990 (orig3: 0x2489A0, the same C in the Sly 3 decomp)
int IvoiceFromTarget(int id)
{
    for (std::size_t i = 0; i < g_sound.aidTarget.size() && i < 6; ++i)
        if (g_sound.aidTarget[i] == id) return static_cast<int>(i);
    return -1;
}

// orig: 0x1FD028 (orig3: 0x246E98, the same code in Sly 3)
int IsoundFromSfxid(int n)
{
    if (n < 0 || n >= static_cast<int>(g_sound.aisoundFromId.size())) return -1;
    const int i = g_sound.aisoundFromId[n];
    return i >= 0 && i < static_cast<int>(g_sound.aflagsSound.size()) ? i : -1;
}

// orig: 0x1FCD38 (the constructor's defaults) + 0x1FCEA0 StartupSound
void StartupSound()
{
    std::lock_guard<std::recursive_mutex> lock(g_mtxSound);
    snd_StartSoundSystem();
    SpiopInit();  // ('SUKR' 0: spiop's entry)
    g_sound.gMaster = 1.0f;
    for (int ichan = 0; ichan < 4; ++ichan)
    {
        g_sound.agChannel[ichan] = 1.0f;
        for (int kind = 0; kind < 8; ++kind) g_sound.agVol[kind][ichan] = 1.0f;
    }
    // PC: the launcher's volume sliders (no change at their 100% defaults)
    for (int ichan = 0; ichan < 4; ++ichan) SendSoundChannelVolume(ichan);
    g_sound.grfState = 3;
    // orig: 0x1FCEA0 initializes both stamps from the same 0x14D240 raw tick sample.
    g_sound.tClock = g_sound.tClockPrev = static_cast<double>(TickNow()) / 294912000.0;
}

void ShutdownSound()
{
    ResetSoundMgr();
    snd_StopSoundSystem();
    ShutdownAudio();
}

// Every sound object alive (natively: the world change lets go of their sources, see ResetSoundMgr)
namespace
{
struct SNDLIVE
{
    std::recursive_mutex mutex;
    std::unordered_set<CSnd*> sounds;
};
SNDLIVE& LiveSounds()
{
    // Global sounds can be destroyed after the audio backend and its mutex.
    static auto* p = new SNDLIVE();
    return *p;
}
}
CSnd::CSnd()
{
    auto& live = LiveSounds();
    std::lock_guard<std::recursive_mutex> lock(live.mutex);
    live.sounds.insert(this);
}
CSnd::~CSnd()
{
    auto& live = LiveSounds();
    std::lock_guard<std::recursive_mutex> lock(live.mutex);
    live.sounds.erase(this);
}

// A movie that leads to a world change plays after the old world's sounds are gone (the original plays it inside
// the transition, after 0x1FD700); native plays queued movies before the transition, so they are stopped here, and
// the volumes reset as 0x1FD700 ends (0x1FEDF0: every factor 1, kind 1 excepted). The movie's voices play through
// group 2, the dialog channel: a job's end stops the clock, and UpdateSound's pause factor (kind 2, 0 while the
// clock is stopped) had left that channel at 0, so the movies after a job were silent (R25).
void StopSoundsForMovie()
{
    std::lock_guard<std::recursive_mutex> lock(g_mtxSound);
    ResetEncounterVoiceLocked();
    StopGuestSongVoiceLocked();
    snd_StopAllSounds();
    SpiopStopAll();
    ResetSoundVolumes();
}

// Called with the sound lock held. A reset discards the line without firing its remaining gestures
// on the next attempt. Release the mouth and eye targets while the speaker still belongs to this world.
static void ReleaseDialogLine()
{
    SOUNDMGR& s = g_sound;
    if (s.sndDialog)
    {
        if (g_sndhooks.pfnDialogUnbind) g_sndhooks.pfnDialogUnbind();
        s.sndDialog->Stop(0.0f);
        s.sndDialog = CSndRef();
    }
    s.tDialog = 0.0f;
    s.ievent = 0;
    s.tEvent = 0.0f;
    s.aoidTarget = {};
    s.oidDialogSpeaker = -1;
}

// orig3: 0x247588 (the in-place world reset 0x25BDD0; no world change): the microphone's noise let go, every active
// sound stopped but the resident one (+0x260) and the top of the music stack, the alert / sneak modes and the mood
// cleared, the state bits 3. The bank, the streams and the sounds' sources stay (the world's objects are kept).
void ResetSoundMgrInPlace3()
{
    std::lock_guard<std::recursive_mutex> lock(g_mtxSound);
    ResetEncounterVoiceLocked();
    StopGuestSongVoiceLocked();
    StopPcCarmVoiceLocked();
    SOUNDMGR& s = g_sound;
    if (s.pnoiseMic && g_sndhooks.pfnHoldMicNoise) g_sndhooks.pfnHoldMicNoise(&s.pnoiseMic, nullptr, glm::vec3(0.0f), 0.0f, 0.0f);
    s.pnoiseMic = nullptr;
    const CSnd* psndMusic = s.asndMusic.empty() ? nullptr : s.asndMusic.back().get();
    for (CSnd* p : std::vector<CSnd*>(s.apsndActive))
        if (p && p != s.sndResident.get() && p != psndMusic && p != s.sndDialog.get()) p->Stop(0.0f);
    ReleaseDialogLine();
    ResetDialogSubtitle();
    s.fModeAlert = s.fModeSneak = 0;
    s.mood = 0;
    s.grfState = 3;
}

// orig: 0x1FD700 (before a world loads)
void ResetSoundMgr()
{
    std::lock_guard<std::recursive_mutex> lock(g_mtxSound);
    ResetEncounterVoiceLocked();
    StopGuestSongVoiceLocked();
    ReleaseDialogLine();
    StopPcCarmVoiceLocked();
    snd_StopAllSounds();
    SpiopStopAll();
    SOUNDMGR& s = g_sound;
    // (0x1FD700: the microphone's held noise let go (0x156BE0 with no template))
    if (s.pnoiseMic && g_sndhooks.pfnHoldMicNoise) g_sndhooks.pfnHoldMicNoise(&s.pnoiseMic, nullptr, glm::vec3(0.0f), 0.0f, 0.0f);
    s.pnoiseMic = nullptr;
    s.aisoundFromId.clear();
    s.aidTarget.clear();
    s.fModeAlert = s.fModeSneak = 0;
    s.mood = 0;
    s_adialogOld = std::move(s.adialog);
    s_amusicOld = std::move(s.amusic);
    s.adialog.clear();
    s.amusic.clear();
    if (s.president) s_apresidentOld.push_back(std::move(s.president));
    if (s_apresidentOld.size() > 2) s_apresidentOld.erase(s_apresidentOld.begin());
    s.aflagsSound.clear();
    s.agStem = {};
    s.asndMusic.clear();
    s.sndResident = CSndRef();
    s.grfState = 3;
    ResetDialogSubtitle();
    // the old world's objects are about to be freed: no sound may keep one as its source (the original's pools
    // are reset with the world; natively a sound still referenced elsewhere, e.g. a voice's falloff list
    // m_aafalloff, read a freed object in PosSourceWorld after a job restart's reload)
    g_sndhooks.apsrcMusic = {};  // (the music stems' characters: found again in the new world, soundglue.cpp)
    ++g_sndhooks.cReset;
    {
        auto& live = LiveSounds();
        std::lock_guard<std::recursive_mutex> lock(live.mutex);
        for (CSnd* p : live.sounds)
        {
            p->m_psrc = nullptr;
            if (CSndVoice* pv = dynamic_cast<CSndVoice*>(p))
                for (auto& a : pv->m_aafalloff) a.clear();
        }
    }
    // (the sound object pools reset: whatever is still active goes)
    std::vector<CSnd*> a;
    a.swap(s.apsndActive);
    for (CSnd* p : a)
        if (p)
        {
            p->m_grfDirty = 0;
            p->Release();
        }
    ResetSoundVolumes();
}

// orig: 0x1FD0E8 (the music controller's block of the world file)
void LoadMusicFromBrx(CBinaryInputStream* pbis)
{
    LOAD_SCOPE(0x1FD0E8, pbis);
    std::lock_guard<std::recursive_mutex> lock(g_mtxSound);
    // (PC addition: a kept world's load, pcloader.h, reads its block into its own record: the running world's bank,
    // streams and sound table are not touched)
    const bool fKept = g_psoundKeptLoad != nullptr;
    SOUNDMGR& s = fKept ? *g_psoundKeptLoad : g_sound;
    uint8_t key[0x40];
    pbis->ReadRecord64(key, KEYK_Bank);  // 0x118458
    uint32_t a8, a38, b8, b38;
    std::memcpy(&a8, key + 8, 4);
    std::memcpy(&a38, key + 0x38, 4);
    std::memcpy(&b8, s.keyBank + 8, 4);
    std::memcpy(&b38, s.keyBank + 0x38, 4);
    if ((a8 ^ a38) != (b8 ^ b38))  // another bank (by id): the old one goes
    {
        std::memcpy(s.keyBank, key, sizeof(key));
        if (s.hbank && !fKept)
        {
            snd_UnloadBank(s.hbank);
            s.hbank = 0;
        }
    }
    const int n = pbis->S16Read();
    s.aflagsSound.assign(std::max(n, 0), 0);
    for (int i = 0; i < n; ++i) s.aflagsSound[i] = pbis->S8Read();
    const int m = pbis->S16Read();
    s.aisoundFromId.assign(std::max(m, 0), -1);
    for (int i = 0; i < n; ++i)
    {
        const int idx = pbis->S16Read();
        if (idx >= 0 && idx < m) s.aisoundFromId[idx] = i;
    }
    const int nt = pbis->S16Read();
    if (nt > 0)
    {
        if (s.president) s_apresidentOld.push_back(std::move(s.president));
        s.president = std::make_unique<SNDSTREAM>();
        pbis->ReadRecord64(s.president->key, KEYK_Ambience);  // 0x118458
        s.president->fk = FkFromRecord(s.president->key);
        if (!fKept) s.sndResident = CSndRef(PsndNewVoice(s.president.get(), 4));
    }
    s.aidTarget.clear();
    for (int i = 0; i < nt; ++i) s.aidTarget.push_back(pbis->S16Read());
    const int nl = pbis->U8Read();
    int sel = 0;
    s.alanguage.clear();
    const int langWorld = LangWorld();   // (PC: a language the disc lacks: the one it falls back to; langstore.h)
    for (int i = 0; i < nl; ++i)
    {
        s.alanguage.push_back(LanguageFromDiscId(pbis->U8Read()));
        if (s.alanguage.back() == langWorld) sel = i;
    }
    s.ilanguage = sel;
    const int ne = pbis->S32Read();
    int cStore = 0;   // (the lines from the languages folder: langstore.h)
    for (int i = 0; i < ne; ++i)
    {
        SNDSTREAM e;
        e.id = pbis->S16Read();
        e.oidSpeaker = pbis->S16Read();
        for (int j = 0; j < nl; ++j)
        {
            uint8_t k[0x40];
            pbis->ReadRecord64(k, KEYK_Dialog, e.id, s.alanguage[j]);  // 0x118458
            const int g = pbis->S8Read();
            const float f = pbis->F32Read();
            if (g_plangcapture) g_plangcapture->Dialog(s.alanguage[j], e.id, FkFromRecord(k), f);   // (--import-languages)
            if (j != sel) continue;
            std::memcpy(e.key, k, sizeof(k));
            e.fk = FkFromRecord(k);
            e.fNoHeadset = g;
            e.tLength = f;
        }
        // (PC) the chosen language's line from the languages folder when the disc lacks the language (langstore.h)
        {
            FK fk = e.fk;
            float tLength = e.tLength;
            if (FLanguageStoreDialog(e.id, fk, tLength)) { e.fk = fk; e.tLength = tLength; ++cStore; }
        }
        const int c = pbis->S32Read();
        e.aevent.resize(std::max(c, 0));
        pbis->Read(static_cast<std::size_t>(std::max(c, 0)) * 8, e.aevent.data());  // the original reads even 0 bytes
        s.adialog.push_back(std::move(e));
    }
    if (cStore) std::printf("languages: %d of %d dialog lines in %s\n", cStore, ne, SzLanguage(g_nLang));
    const int no = pbis->S32Read();
    for (int i = 0; i < no; ++i)
    {
        SNDSTREAM o;
        o.id = pbis->S16Read();
        pbis->ReadRecord64(o.key, KEYK_Music, o.id);  // 0x118458
        o.fk = FkFromRecord(o.key);
        s.amusic.push_back(std::move(o));
    }
}

// orig: 0x1FD5E8 (the bank opened once from its key; the loopers among its sounds found) (orig3: 0x247470, the same C in the Sly 3 decomp)
void LoadSoundBank()
{
    std::lock_guard<std::recursive_mutex> lock(g_mtxSound);
    SOUNDMGR& s = g_sound;
    if (!s.hbank)
    {
        const FK fk = FkFromRecord(s.keyBank);
        if (fk.cb != 0) s.hbank = snd_BankLoadByLoc(fk.isector, 0);
        snd_ResolveBankXREFS();
    }
    for (std::size_t i = 0; i < s.aflagsSound.size(); ++i)
    {
        if (s.aflagsSound[i] == 2) continue;
        if (snd_IsSoundALooper(s.hbank, static_cast<int>(i))) s.aflagsSound[i] = 2;
    }
}

// orig: 0x1FE478 (takes the player of music n out of the stack)
static CSndRef RefTakeMusic(int n)
{
    const SNDSTREAM* v = PstreamFindMusic(n);
    auto& a = g_sound.asndMusic;
    for (std::size_t i = 0; i < a.size(); ++i)
        if (static_cast<CSndVoice*>(a[i].get())->m_pstream == v)
        {
            CSndRef r = a[i];
            a.erase(a.begin() + static_cast<std::ptrdiff_t>(i));
            return r;
        }
    return CSndRef();
}

// orig: 0x1FE150 (pushes music n: the top fades out; a player already for n resumes (Start), else a new one
// (looping) with the three characters' falloffs on voices 3 and 4)
CSndVoice* PsndPushMusic(int n)
{
    std::lock_guard<std::recursive_mutex> lock(g_mtxSound);
    if (std::getenv("SLY2N_SNDLOG")) std::printf("sound: push music %d\n", n);
    CSndRef r = RefTakeMusic(n);
    if (CSndVoice* top = PvoiceTop()) top->Stop(0.0f);
    if (r) r->Start();
    else
    {
        SNDSTREAM* v = PstreamFindMusic(n);
        if (!v || g_sound.asndMusic.size() == 8) return nullptr;
        r = CSndRef(PsndNewVoice(v, 4));
        CSndVoice* p = static_cast<CSndVoice*>(r.get());
        if (g_sndhooks.pfnFindMusicSources) g_sndhooks.pfnFindMusicSources();
        p->AddVoiceFalloff(3, g_sndhooks.apsrcMusic[0], 2000.0f, 5000.0f, 1.0f);
        p->AddVoiceFalloff(3, g_sndhooks.apsrcMusic[1], 2000.0f, 5000.0f, 1.0f);
        p->AddVoiceFalloff(4, g_sndhooks.apsrcMusic[2], 2000.0f, 5000.0f, 1.0f);
    }
    g_sound.asndMusic.push_back(r);
    return static_cast<CSndVoice*>(r.get());
}

// orig: 0x1FE310 (takes music n out of the stack; fades it out when it plays; the new top starts again)
void PopMusic(int n)
{
    std::lock_guard<std::recursive_mutex> lock(g_mtxSound);
    if (std::getenv("SLY2N_SNDLOG")) std::printf("sound: pop music %d\n", n);
    CSndRef r = RefTakeMusic(n);
    if (r)
    {
        if (r->FPlaying()) r->Stop(0.0f);
        r = g_sound.asndMusic.empty() ? CSndRef() : g_sound.asndMusic.back();
        if (r) r->Start();
    }
}

// orig: 0x1FE3F8 (the top music's play time) (orig3: 0x2483D8, the same C in the Sly 3 decomp)
float TMusicTop()
{
    std::lock_guard<std::recursive_mutex> lock(g_mtxSound);
    const CSndVoice* p = PvoiceTop();
    if (static const bool s_fLat = std::getenv("SLY2N_MUSICLAT") != nullptr; s_fLat && p && g_iframeMain % 60 == 0)   // (debug: the clock against the device)
    {
        static int s_iframe = -1;
        if (s_iframe != g_iframeMain)
        {
            s_iframe = g_iframeMain;
            const double tDev = SpiopTConsumed(p->m_h);
            std::printf("musiclat: frame %d music %d clock %.3f consumed %.3f lead %.3f\n", g_iframeMain, p->m_pstream ? p->m_pstream->id : -1, p->m_tPlay, tDev,
                        p->m_tPlay - tDev);
        }
    }
    return p ? static_cast<float>(p->m_tPlay) : 0.0f;
}

// orig: 0x1FE0E8 (one event of the dialog line) (orig3: 0x2480C8, the same C in the Sly 3 decomp)
static void FireDialogEvent(const SNDSTREAM::EVENT& e)
{
    if (e.itarget == -1 || e.itarget < 0 || e.itarget >= 6) return;
    if (e.itarget != 3 && e.value == -1) return;
    if (g_sndhooks.pfnDialogEvent) g_sndhooks.pfnDialogEvent(g_sound.oidDialogSpeaker, e.itarget, e.value);
}

// orig: 0x1FE738 (stops the dialog: its remaining events, the playing line, the targets)
void StopDialog()
{
    std::lock_guard<std::recursive_mutex> lock(g_mtxSound);
    SOUNDMGR& s = g_sound;
    if (!s.sndDialog) return;
    const SNDSTREAM* pe = static_cast<CSndVoice*>(s.sndDialog.get())->m_pstream;
    while (s.ievent < static_cast<int>(pe->aevent.size())) FireDialogEvent(pe->aevent[s.ievent++]);
    ReleaseDialogLine();
}

// orig: 0x1FE5F0 (starts dialog line k (its constructor starts it): the old one ends, the line announced unless
// fQuiet (subtitles))
bool FPlayPcCarmVoice(int id)
{
    std::lock_guard<std::recursive_mutex> lock(g_mtxSound);
    // Original Spanish language folders, independent of the current game world.
    const char* szDialogDir = nullptr;
    switch (id)
    {
    case 1229: case 1230: case 1231: case 1238: case 1241:
        szDialogDir = "Cairo Museum";
        break;
    case 1228: case 2533: case 2536: case 2539: case 2542: case 2544:
        szDialogDir = "Shared";
        break;
    default:
        return false;
    }
    if (g_sound.sndDialog || g_sound.fMusicPaused ||
        (g_sndhooks.pfnFGameRunning && !g_sndhooks.pfnFGameRunning())) return false;
    if (s_pcCarmVoice && s_pcCarmVoice->CBufferQueued() > 0) return false;
    StopPcCarmVoiceLocked();
    std::string dir;
    if (const char* env = std::getenv("SLY3_LEGACY_SLY2_LANGUAGES"); env && *env) dir = env;
    else if (!g_disc.DirLanguages().empty())
    {
        std::filesystem::path p(g_disc.DirLanguages());
        if (p.filename() == "sly3-languages") dir = (p.parent_path() / "sly2-languages").string();
    }
    if (dir.empty()) return false;
    const std::string path = dir + "/Spanish/Dialog/" + szDialogDir + "/" + std::to_string(id) + ".flac";
    int rate = 0, cch = 0;
    std::vector<int16_t> samples;
    std::string error;
    if (!FLoadFlac(path, rate, cch, samples, &error) || rate <= 0 ||
        cch < 1 || cch > 2 || samples.empty() || samples.size() % static_cast<size_t>(cch) != 0)
    {
        std::fprintf(stderr, "pc Carmelita voice %d: cannot load %s (%s)\n", id, path.c_str(), error.c_str());
        return false;
    }
    auto voice = std::make_unique<CPcmStream>();
    if (!voice->FOpen(cch, rate)) return false;
    const float g = GLimit01(g_sound.agChannel[2]);
    voice->SetLevels(kStreamGain * g * g, kStreamGain * g * g);
    if (!voice->FPush(samples.data(), samples.size() / static_cast<size_t>(cch), true)) return false;
    voice->Start();
    s_pcCarmVoice = std::move(voice);
    return true;
}

namespace
{
constexpr int kOctavioVoiceIds[]={1336,1337,1360,1362,1363,1366,1367,1368,1373,1382,1393,1409,1454,1465,1608,1623};
int OctavioVoicePriority(int id)
{
    if(id==1363) return 2;
    if(id==1366 || id==1367 || id==1368) return 1;
    for(int allowed:kOctavioVoiceIds) if(id==allowed) return 0;
    return -1;
}
std::filesystem::path EncounterVoiceDirectory()
{
    if(const char* overrideDir=std::getenv("SLY3_OCTAVIO_VOICE_DIR"); overrideDir && *overrideDir)
        return cane::path(overrideDir);
    if(!g_disc.DirMods().empty()) return cane::path(g_disc.DirMods())/"OctavioVoicePack";
    return cane::userDirectory()/"OctavioVoicePack";
}
std::filesystem::path EncounterVoiceFile(int id)
{
    return EncounterVoiceDirectory()/(std::to_string(id)+".flac");
}
bool FEncounterVoiceFilePresent(const std::filesystem::path& path)
{
    std::error_code ec;
    const auto cb=std::filesystem::file_size(path,ec);
    return !ec && cb>4 && cb<=32u*1024u*1024u;
}
}

void StopEncounterVoice3()
{
    std::lock_guard<std::recursive_mutex> lock(g_mtxSound);
    ResetEncounterVoiceLocked();
}
void StopEncounterAmbientVoice3()
{
    std::lock_guard<std::recursive_mutex> lock(g_mtxSound);
    if(s_encounterVoice.priority==0) StopEncounterClipLocked();
}
void StopEncounterSongVoice3(const void* owner)
{
    std::lock_guard<std::recursive_mutex> lock(g_mtxSound);
    // Priority 1 belongs solely to the optional encounter's singing clips.
    // Do not touch the owner token, ambient lines or the defeat vocal.
    if(owner && owner==s_encounterVoice.owner && s_encounterVoice.priority==1)
        StopEncounterClipLocked();
}
void BeginEncounterVoices3(void* owner, const glm::vec3& pos)
{
    std::lock_guard<std::recursive_mutex> lock(g_mtxSound);
    ResetEncounterVoiceLocked();
    s_encounterVoice.owner=owner;
    s_encounterVoice.position=pos;
}
void UpdateEncounterVoicePosition3(void* owner, const glm::vec3& pos)
{
    std::lock_guard<std::recursive_mutex> lock(g_mtxSound);
    if(owner && !s_encounterVoice.owner) s_encounterVoice.owner=owner;
    if(owner && owner==s_encounterVoice.owner && !s_encounterVoice.defeated)
        s_encounterVoice.position=pos;
}
void MarkEncounterVoiceDefeated3(void* owner, const glm::vec3& pos)
{
    std::lock_guard<std::recursive_mutex> lock(g_mtxSound);
    if(!owner || owner!=s_encounterVoice.owner || s_encounterVoice.defeated) return;
    StopEncounterClipLocked();
    s_encounterVoice.defeated=true;
    s_encounterVoice.position=pos;
}
int ProbeEncounterVoices3()
{
    std::lock_guard<std::recursive_mutex> lock(g_mtxSound);
    if(!s_encounterVoice.owner) return 0;
    int available=0;
    std::printf("Octavio Voice Pack directory: %s\n",cane::utf8(EncounterVoiceDirectory()).c_str());
    for(int id:kOctavioVoiceIds) {
        const bool present=FEncounterVoiceFilePresent(EncounterVoiceFile(id));
        if(present) ++available;
        std::printf("Octavio Voice Pack: %d.flac [%s]\n",id,present?"found":"missing");
    }
    std::printf("Octavio Voice Pack: %d / 16 files present\n",available);
    return available;
}
bool FPlayEncounterVoice3(int id, void* owner, const glm::vec3* pos, int priority)
{
    std::lock_guard<std::recursive_mutex> lock(g_mtxSound);
    // Exact private filename and exact encounter instance. No lookup or fallback
    // to the world dialog table, even when the file is absent.
    if(!owner || owner!=s_encounterVoice.owner || priority<0 ||
       OctavioVoicePriority(id)!=priority) return false;
    if(priority==2 ? (!s_encounterVoice.defeated || s_encounterVoice.defeatStarted)
                  : s_encounterVoice.defeated) return false;
    if(g_sound.sndDialog || g_sound.fMusicPaused ||
       (g_sndhooks.pfnFGameRunning && !g_sndhooks.pfnFGameRunning())) return false;
    if(s_encounterVoice.stream && s_encounterVoice.stream->CBufferQueued()==0) StopEncounterClipLocked();
    if(s_encounterVoice.stream && (priority<s_encounterVoice.priority ||
       (priority==0 && s_encounterVoice.priority==0))) return false;
    const auto path=EncounterVoiceFile(id);
    if(!FEncounterVoiceFilePresent(path)) return false;
    int rate=0,cch=0;
    std::vector<int16_t> samples;
    std::string error;
    if(!FLoadFlac(cane::utf8(path),rate,cch,samples,&error) ||
       rate<8000 || rate>192000 || cch<1 || cch>2 || samples.empty() ||
       samples.size()%size_t(cch) || samples.size()/size_t(cch)>size_t(rate)*120u) {
        std::fprintf(stderr,"Octavio Voice Pack: invalid %d.flac (%s)\n",id,error.c_str());
        return false;
    }
    // Downmix a stereo source to mono so the positional pan is correct.
    if(cch==2) {
        for(size_t i=0;i<samples.size()/2;++i)
            samples[i]=int16_t((int(samples[2*i])+int(samples[2*i+1]))/2);
        samples.resize(samples.size()/2);
        cch=1;
    }
    auto voice=std::make_unique<CPcmStream>();
    if(!voice->FOpen(cch,rate) || !voice->FPush(samples.data(),samples.size(),true)) return false;
    StopEncounterClipLocked();
    if(pos) s_encounterVoice.position=*pos;
    SetEncounterLevelsLocked(*voice);
    s_encounterVoice.priority=priority;
    s_encounterVoice.stream=std::move(voice);
    if(priority==2) s_encounterVoice.defeatStarted=true;
    s_encounterVoice.stream->Start();
    std::printf("Octavio Voice Pack: playing %d.flac priority %d\n",id,priority);
    return true;
}

bool FPlayGuestSongVoice3(void* owner,const glm::vec3& pos){
    std::lock_guard<std::recursive_mutex> lock(g_mtxSound);
    if(!owner||g_sound.sndDialog||g_sound.fMusicPaused||
       (g_sndhooks.pfnFGameRunning&&!g_sndhooks.pfnFGameRunning()))return false;
    StopGuestSongVoiceLocked();
    // Exact local files only. Rotate the available alternatives across attacks.
    static unsigned cursor=0;
    for(unsigned j=0;j<3;++j){
        const unsigned k=(cursor+j)%3;
        const int id=1366+int(k);
        const auto path=EncounterVoiceFile(id);
        if(!FEncounterVoiceFilePresent(path))continue;
        int rate=0,cch=0;std::vector<int16_t> samples;std::string error;
        if(!FLoadFlac(cane::utf8(path),rate,cch,samples,&error)||
           rate<8000||rate>192000||cch<1||cch>2||samples.empty()||
           samples.size()%size_t(cch)||samples.size()/size_t(cch)>size_t(rate)*120u)continue;
        if(cch==2){
            for(size_t i=0;i<samples.size()/2;++i)
                samples[i]=int16_t((int(samples[2*i])+int(samples[2*i+1]))/2);
            samples.resize(samples.size()/2);cch=1;
        }
        auto voice=std::make_unique<CPcmStream>();
        if(!voice->FOpen(cch,rate)||!voice->FPush(samples.data(),samples.size(),true))continue;
        cursor=(k+1)%3;
        s_guestSongVoice.owner=owner;s_guestSongVoice.position=pos;
        SetPositionalVoiceLevelsLocked(*voice,pos);
        s_guestSongVoice.stream=std::move(voice);
        s_guestSongVoice.stream->Start();
        std::printf("guest song voice: %d.flac\n",id);
        return true;
    }
    std::printf("guest song voice: no local 1366/1367/1368 FLAC\n");
    return false;
}
void UpdateGuestSongVoice3(void* owner,const glm::vec3& pos){
    std::lock_guard<std::recursive_mutex> lock(g_mtxSound);
    if(owner&&owner==s_guestSongVoice.owner)s_guestSongVoice.position=pos;
}
void StopGuestSongVoice3(void* owner){
    std::lock_guard<std::recursive_mutex> lock(g_mtxSound);
    if(owner&&owner==s_guestSongVoice.owner)StopGuestSongVoiceLocked();
}

void StopPcCarmVoice()
{
    std::lock_guard<std::recursive_mutex> lock(g_mtxSound);
    StopPcCarmVoiceLocked();
}

CSndVoice* PsndStartDialog(int k, int fQuiet, void* ploSpeaker)
{
    std::lock_guard<std::recursive_mutex> lock(g_mtxSound);
    StopPcCarmVoiceLocked();
    StopEncounterClipLocked();
    StopGuestSongVoiceLocked();
    StopDialog();
    if (std::getenv("SLY2N_SNDLOG")) std::printf("sound: dialog %d%s\n", k, fQuiet ? " (quiet)" : "");
    static const bool s_fSubPrint = std::getenv("SLY2N_SUBPRINT") != nullptr;   // (debug: each line's text)
    if (s_fSubPrint && g_sndhooks.pfnText) std::printf("subtitle %d: %s\n", k, g_sndhooks.pfnText(k).c_str());
    SNDSTREAM* pd = PstreamFindDialog(k);
    if (!pd) return nullptr;
    SOUNDMGR& s = g_sound;
    s.sndDialog = CSndRef(PsndNewVoice(pd, 0));
    s.ievent = 0;
    s.tEvent = 0.0f;
    s.tDialog = 0.0f;
    s.oidDialogSpeaker = pd->oidSpeaker;
    if (!fQuiet)
    {
        SetDialogSubtitle(k, pd->oidSpeaker);
        if (g_sndhooks.pfnDialogStarted) g_sndhooks.pfnDialogStarted(k, pd->oidSpeaker);
    }
    // (orig3 0x2485D8: with events, the targets of the given object, else of the line's speaker (0x17E5D8 kind 0x105))
    if ((ploSpeaker || pd->oidSpeaker != -1) && !pd->aevent.empty() && g_sndhooks.pfnDialogBind) g_sndhooks.pfnDialogBind(pd->oidSpeaker, ploSpeaker);
    return static_cast<CSndVoice*>(s.sndDialog.get());
}

// orig: 0x2275B8 (the speaker's colour) (orig3 0x27EB50, by the speaker's Sly 3 class: 0x34 Sly blue (0x33, 0x66, 0x99),
// 0x35 Murray (0x99, 0x33, 0x66), 0x36 Bentley green (0x33, 0x99, 0x33), 0x3C Carmelita red (0x99, 0x33, 0x33), else
// grey 0x66; alpha 0x7F. Sly 2's table (0x35 Sly, 0x37 Bentley, 0x36 Murray, 0x3F, 0x3C) gave Sly 3's Sly grey and
// Carmelita magenta: the reference's chase scene 2124 has Sly blue (49, 100, 150), Carmelita red (150, 49, 49))
uint32_t RgbaDialogSpeaker(int k)
{
    switch (k)
    {
    case 0x34: return 0x7F996633u;
    case 0x35: return 0x7F663399u;
    case 0x36: return 0x7F339933u;
    case 0x3C: return 0x7F333399u;
    default: return 0x7F666666u;
    }
}

// orig: 0x227728
void SetDialogSubtitle(int id, int oidSpeaker)
{
    ResetDialogSubtitle();
    g_dialogsub.id = id;
    g_dialogsub.rgba = RgbaDialogSpeaker(oidSpeaker);
}

// orig: 0x227788 (orig3: 0x27ED18, the same code in Sly 3)
void ResetDialogSubtitle() { g_dialogsub = DIALOGSUB{}; }

// orig: 0x2277D0 (the line's text)
bool FDialogSubtitleText(std::string* pstr)
{
    if (g_dialogsub.id == -1 || !g_sndhooks.pfnText) return false;
    *pstr = g_sndhooks.pfnText(g_dialogsub.id);
    return true;
}

// orig: 0x227820 (on the reader's text, already wrapped: its first n characters by the line's time, then '|' while
// typing, else blinking at 4 Hz)
std::string StrDialogSubtitleTyped(const std::string& strWrapped)
{
    std::string str = strWrapped;
    if (g_dialogsub.id == -1) return str;
    const SNDSTREAM* p = PstreamFindDialog(g_dialogsub.id);
    const float f = (p ? p->tLength : 0.0f) - 0.5f;
    // orig3 0x27EDA8: c and n count the reader's characters (0x264CB0 / 0x264D00 through 0x264BB0: a "&x" code is
    // skipped, "&&" is one '&'), not the bytes; the typed text ends after its n-th character, and 0x264D00 counts a
    // line (its start in the layout 0x265000: the first character after the break) only once that character is typed:
    // a line break just typed does not open the next line yet (natively the box scrolled one character, ~4 frames,
    // early). (SLY3_SUBTYPEBYTES=1: the bytes and the break, as before)
    static const bool s_fBytes = std::getenv("SLY3_SUBTYPEBYTES") != nullptr;
    std::vector<std::size_t> aibEnd;   // (the byte offset after each character)
    if (s_fBytes)
        for (std::size_t i = 0; i < str.size(); ++i) aibEnd.push_back(i + 1);
    else
        for (std::size_t i = 0; i < str.size();)
        {
            if (str[i] == '&' && i + 1 < str.size())
            {
                if (str[i + 1] != '&')
                {
                    i += 2;
                    continue;
                }
                ++i;
            }
            std::size_t cb = 1;
            ChDecode(str, i, &cb);
            i += std::max<std::size_t>(cb, 1);
            aibEnd.push_back(std::min(i, str.size()));
        }
    const int c = static_cast<int>(aibEnd.size());
    int n = c;
    if (!(f <= 0.0f) && FDialogPlaying(g_dialogsub.id)) n = static_cast<int>(TDialog() / f * static_cast<float>(c));
    bool fCursor;
    if (n < c)
    {
        str.resize(n > 0 ? aibEnd[static_cast<std::size_t>(n) - 1] : 0);
        if (!s_fBytes && !str.empty() && str.back() == '\n') str.pop_back();
        fCursor = true;
    }
    else
        fCursor = (static_cast<int>((g_sndhooks.pfnTGame ? g_sndhooks.pfnTGame() : float(g_sound.tClock)) * 4.0f) & 1) != 0;
    if (fCursor) str += "|";  // (0x227820: the literal at 0x2A97F0)
    return str;
}

// (0x2277D0 + 0x227820 on the unwrapped text)
bool FDialogSubtitle(std::string* pstr, uint32_t* prgba)
{
    std::string str;
    if (!FDialogSubtitleText(&str)) return false;
    *pstr = StrDialogSubtitleTyped(str);
    *prgba = g_dialogsub.rgba;
    return true;
}

int IdDialogCur()   // (debug: the current line's id, -1 none)
{
    std::lock_guard<std::recursive_mutex> lock(g_mtxSound);
    const CSndVoice* p = static_cast<CSndVoice*>(g_sound.sndDialog.get());
    return p ? p->m_pstream->id : -1;
}

// orig: 0x1FE848 (-1: any line is current. The reference's own port, Sly2-Reference game/sound_p3.cpp, rejected -1,
// so its non --interp-only runs did not wait on SCPT 0x52 / splice 0x102150 with no line: the original's asm does)
bool FDialogPlaying(int n)
{
    std::lock_guard<std::recursive_mutex> lock(g_mtxSound);
    const CSndVoice* p = static_cast<CSndVoice*>(g_sound.sndDialog.get());
    return p && (n == -1 || p->m_pstream->id == n);
}

// orig: 0x1FE888 (the dialog's play time, or the elapsed time while a stopped line's clock has not started) (orig3: 0x248898, the same C in the Sly 3 decomp)
float TDialog()
{
    std::lock_guard<std::recursive_mutex> lock(g_mtxSound);
    const CSndVoice* p = static_cast<CSndVoice*>(g_sound.sndDialog.get());
    if (!p) return 0.0f;
    // (SLY2N_FASTDIALOG / a skipped cutscene: the line runs by the frame clock (UpdateDialogEvents), so its time is that
    // clock too; the voice's play time is the audio device's, which a fixed-dt run faster or slower than real time
    // leaves behind or ahead: the subtitle's typing (0x27EDA8) then lagged the line in frame captures)
    static const bool s_fFastEnv = std::getenv("SLY2N_FASTDIALOG") != nullptr;
    extern bool g_fSkipCutFast;
    if (s_fFastEnv || g_fSkipCutFast) return g_sound.tDialog;
    if (p->m_tPlay == 0.0 && p->m_h == 0 && !FBusy(p)) return g_sound.tDialog;
    return static_cast<float>(p->m_tPlay);
}

// orig: 0x1FE5B8 (orig3: 0x248598, the same C in the Sly 3 decomp)
void SetSoundMgrFlags(uint32_t mask, int fSet)
{
    std::lock_guard<std::recursive_mutex> lock(g_mtxSound);
    if (fSet) g_sound.grfState |= mask;
    else g_sound.grfState &= ~mask;
}

// orig: 0x1FE9C8 (989snd SetPlaybackMode, cmd 0xB: stereo / mono) (orig3: 0x2489E0, the same code in Sly 3)
void SetSoundPlaybackMode(int mode)
{
    std::lock_guard<std::recursive_mutex> lock(g_mtxSound);
    g_sound.playbackMode = mode;
}

// orig: 0x1FE9F8 (the master volume, sent when it changes at 1/1024)
void SetSoundMasterVolume(float g)
{
    std::lock_guard<std::recursive_mutex> lock(g_mtxSound);
    const float gLim = GLimit01(g);
    const int n = CvtW(gLim * 1024.0f);
    if (CvtW(g_sound.gMaster * 1024.0f) == n) return;
    g_sound.gMaster = gLim;
    snd_SetMasterVolume(SND_GROUP_MASTER, n);
}

// orig: 0x1FEA60 (one volume factor; the channel's volume is the product of its eight; kind 2 at 0 / back pauses /
// resumes the channel's streams)
void SetSoundChannelVolume(int ichan, int kind, float g)
{
    std::lock_guard<std::recursive_mutex> lock(g_mtxSound);
    if (kind < 0 || kind >= 8 || ichan < 0 || ichan >= 4) return;
    SOUNDMGR& s = g_sound;
    const float gLim = GLimit01(g);
    if (s.agVol[kind][ichan] == gLim) return;
    if (kind == 2)
    {
        int pmf = 0;  // 1 mute (pause), 2 unmute (resume)
        if (gLim == 0.0f) pmf = 1;
        else if (s.agVol[2][ichan] == 0.0f) pmf = 2;
        if (pmf)
        {
            auto call = [&](CSnd* p) {
                if (p) (pmf == 1 ? p->Pause() : p->Resume());
            };
            switch (ichan)
            {
            case 0: call(s.sndResident.get()); break;
            case 1:
                for (CSndRef& r : s.asndMusic) call(r.get());
                break;
            case 2: call(s.sndDialog.get()); break;
            default: break;
            }
        }
    }
    s.agVol[kind][ichan] = gLim;
    SendSoundChannelVolume(ichan);
}

namespace
{
// PC: the launcher's Music / Sound effects / Dialogue sliders (the shared settings, as Sly1-Release applies them: a
// linear factor on the output level), one factor per channel. 989snd squares a group's master (AdjustVolToGroup),
// so the channel's product carries the slider's square root; at 100% the factor is exactly 1 and the mix unchanged.
std::array<float, 4> s_agUser = {1.0f, 1.0f, 1.0f, 1.0f};  // channel 0 ambience, 1 music, 2 dialog, 3 effects
}  // namespace

// The channel's volume (its eight factors, then the user's) sent to its 989snd group when it changes at 1/1024
void SendSoundChannelVolume(int ichan)
{
    std::lock_guard<std::recursive_mutex> lock(g_mtxSound);
    if (ichan < 0 || ichan >= 4) return;
    SOUNDMGR& s = g_sound;
    float gChan = 1.0f;
    for (int k = 7; k >= 0; --k) gChan *= s.agVol[k][ichan];
    gChan *= s_agUser[size_t(ichan)];
    const int n = CvtW(gChan * 1024.0f);
    if (CvtW(s.agChannel[ichan] * 1024.0f) == n) return;
    s.agChannel[ichan] = gChan;
    if (static const bool s_f = std::getenv("SLY2N_CHANVOLLOG") != nullptr; s_f)   // (debug: a channel's volume and its factors)
        std::printf("chanvol %d: %.3f = %.2f %.2f %.2f %.2f %.2f %.2f %.2f %.2f x user %.2f (frame %d)\n", ichan, gChan, s.agVol[0][ichan],
                    s.agVol[1][ichan], s.agVol[2][ichan], s.agVol[3][ichan], s.agVol[4][ichan], s.agVol[5][ichan], s.agVol[6][ichan],
                    s.agVol[7][ichan], s_agUser[size_t(ichan)], g_iframeMain);
    snd_SetMasterVolume(ichan, n);
}

void SetSoundUserVolumes(float gMusic, float gEffects, float gDialog)
{
    std::lock_guard<std::recursive_mutex> lock(g_mtxSound);
    auto factor = [](float g) {
        if (!std::isfinite(g) || g <= 0.0f) return 0.0f;
        return g >= 1.0f ? 1.0f : std::sqrt(g);
    };
    s_agUser = {factor(gEffects), factor(gMusic), factor(gDialog), factor(gEffects)};
    for (int ichan = 0; ichan < 4; ++ichan) SendSoundChannelVolume(ichan);
}

// orig: 0x1FEDF0 (all volumes to 1, kind 1 excepted)
void ResetSoundVolumes()
{
    SetSoundMasterVolume(1.0f);
    for (int kind = 0; kind < 8; ++kind)
    {
        if (kind == 1) continue;
        for (int ichan = 0; ichan < 4; ++ichan) SetSoundChannelVolume(ichan, kind, 1.0f);
    }
}

// orig: 0x1FEED0 (the mood, only in the sneak stem (+0x64 = 0): a random step (0x11D3F8(0, 5), the game's
// generator) from the tables at 0x2A82A8 (7 x 6) by the row 0x2A8350[mood + 12]; sound 0x28 with mood x 127 as
// its pitch modifier)
void StepSoundMood()
{
    std::lock_guard<std::recursive_mutex> lock(g_mtxSound);
    SOUNDMGR& s = g_sound;
    if (s.istem) return;
    int32_t asteps[42], arows[25];
    std::memcpy(asteps, g_disc.PbElf(S3VA(0x2A82A8), sizeof(asteps)), sizeof(asteps));
    std::memcpy(arows, g_disc.PbElf(S3VA(0x2A8350), sizeof(arows)), sizeof(arows));
    const int r = g_sndhooks.pfnRandInRange ? g_sndhooks.pfnRandInRange(0, 5) : 0;
    const int irow = std::clamp(s.mood + 12, 0, 24);  // (the original indexes unchecked; the steps keep it in -12..12)
    s.mood += asteps[std::clamp(r + arows[irow] * 6, 0, 41)];
    const int isound = IsoundFromSfxid(0x28);
    static const bool s_fLog = std::getenv("SLY2N_SNDLOG") != nullptr;
    if (s_fLog) std::printf("sound: mood step %d -> sfx 40 (bank sound %d) pitch %d frame %d\n", r, isound, s.mood * 127, g_iframeMain);
    if (isound < 0 || !s.hbank) return;
    SNDPLAYPARAMS m;
    m.mask = 0x13;
    m.hbank = s.hbank;
    m.isound = isound;
    m.pm = static_cast<int16_t>(s.mood * 127);
    snd_PlaySoundEx(m);
}

// orig: 0x1FDC08 (the three stem weights: the selected one goes to 1, the others share the rest)
static void UpdateStemWeights(float dtFrame)
{
    SOUNDMGR& s = g_sound;
    s.istem = 1;
    if (s.fModeAlert) s.istem = 2;
    else if (s.fModeSneak) s.istem = 0;
    else if (g_sndhooks.pfnMusicStem)
    {
        const int k = g_sndhooks.pfnMusicStem();
        if (k >= 0 && k <= 2) s.istem = k;
    }
    // (test: SLY2N_STEMCYCLE=N: the stem goes normal, alert, sneak, normal, ... every N updates, so a run switches
    // the music's stems on a fixed schedule: the audio identity check)
    if (static const int s_c = std::getenv("SLY2N_STEMCYCLE") ? std::atoi(std::getenv("SLY2N_STEMCYCLE")) : 0; s_c > 0)
    {
        static int s_cupdate = 0;
        static const int s_aistem[3] = {1, 2, 0};
        s.istem = s_aistem[(s_cupdate++ / s_c) % 3];
    }
    CSndVoice* ref = PvoiceTop();
    float* w = s.agStem.data();
    if (!ref || FBusy(ref)) w[s.istem] = 1.0f;
    else
    {
        const SMP smp{s.asmpStem[s.istem * 3], s.asmpStem[s.istem * 3 + 1], s.asmpStem[s.istem * 3 + 2]};
        w[s.istem] = GSmoothSnd(w[s.istem], 1.0f, dtFrame, &smp);
    }
    float sum = 0.0f;
    const float sq = w[s.istem] * w[s.istem];
    for (int i = 0; i < 3; ++i)
        if (i != s.istem) sum += w[i] * w[i];
    if (sum < 0.0001f)
        for (int i = 0; i < 3; ++i) w[i] = i == s.istem ? 1.0f : 0.0f;
    else
    {
        const float gain = std::sqrt((1.0f - sq) / sum);
        for (int i = 0; i < 3; ++i)
            if (i != s.istem) w[i] *= gain;
    }
    // (debug: SLY2N_STEMPRINT=N: every N-th update the stem chosen and the three weights, as the reference's
    // g_sndmgr 0x3DD040 +0x64 / +0x108)
    if (static const char* s_sz = std::getenv("SLY2N_STEMPRINT"); s_sz)
    {
        static int s_c = 0;
        if (s_c++ % std::max(1, std::atoi(s_sz)) == 0)
            std::printf("stem %d weights %.3f %.3f %.3f ref %d\n", s.istem, w[0], w[1], w[2], ref ? 1 : 0);
    }
    if (ref)
        for (int i = 0; i < 3; ++i) ref->SetVoiceVolume(i, w[i]);
}

// orig: 0x1FDEC8 (the dialog's events by its play clock; a stopped line ends the dialog)
static void UpdateDialogEvents(float dtFrame)
{
    SOUNDMGR& s = g_sound;
    CSndVoice* x = static_cast<CSndVoice*>(s.sndDialog.get());
    // (debug: SLY2N_FASTDIALOG ends a line after its length in frame time, for fixed-dt runs faster than real time;
    // the line's events fire by the same frame time)
    static const bool s_fFastEnv = std::getenv("SLY2N_FASTDIALOG") != nullptr;
    extern bool g_fSkipCutFast;   // (skipcut.h: a skipped cutscene runs its lines by the frame clock)
    const bool s_fFast = s_fFastEnv || g_fSkipCutFast;
    static const bool s_fState = std::getenv("SLY2N_DLGSTATE") != nullptr;  // (debug: the line's state every second)
    static int s_cState = 0;
    if (s_fState && x && s_cState++ % 60 == 0)
        std::printf("dialog %d: pause %d t %.2f / %.2f play %.2f h %d busy %d\n", x->m_pstream->id, x->m_cpause, s.tDialog, x->m_pstream->tLength,
                    static_cast<float>(x->m_tPlay), static_cast<int>(x->m_h != 0), static_cast<int>(FBusy(x)));
    if (s_fFast && x && x->m_cpause <= 0)
    {
        s.tDialog += dtFrame;
        while (s.ievent < static_cast<int>(x->m_pstream->aevent.size()))
        {
            const SNDSTREAM::EVENT& e = x->m_pstream->aevent[s.ievent];
            const float d = static_cast<float>(e.dt60) * (1.0f / 60.0f);
            if (s.tDialog < s.tEvent + d) break;
            FireDialogEvent(e);
            s.ievent++;
            s.tEvent += d;
        }
        if (x->m_pstream->tLength <= s.tDialog) StopDialog();
        return;
    }
    if (!x || FBusy(x) || x->m_cpause > 0) return;
    const SNDSTREAM* ps = x->m_pstream;
    s.tDialog += dtFrame;
    const bool fStopped = x->m_h == 0 && !FBusy(x);
    if (fStopped)
    {
        if (0.0 < x->m_tPlay || ps->tLength <= s.tDialog) StopDialog();
        return;
    }
    while (s.ievent < static_cast<int>(ps->aevent.size()))
    {
        const SNDSTREAM::EVENT& e = ps->aevent[s.ievent];
        const float d = static_cast<float>(e.dt60) * (1.0f / 60.0f);
        if (x->m_tPlay < s.tEvent + d) return;
        FireDialogEvent(e);
        s.ievent++;
        s.tEvent += d;
    }
}

bool g_fSndFrameClock = false;

// orig: 0x1FDA48 (the USB headset's microphone): with the headset in use (+0x10) its level is asked of spiop ('SUKR' 11,
// the callback 0x1FCF70 keeps it at +0x70; PC: audio.h GMicLevel, the same computation on the chosen microphone, which
// is recorded only while the headset is in use); otherwise the level is 0. Above 0.5 (a shout: RMS -6 dB of full
// scale) with an actor as the current player, the fixed noise template 711 (SW +0x4034) gets the radius and height
// range of the level (+0x80 / +0x90 evaluated: 500 / +-500 at 0.5, 3000 / +-1000 at 1) and a noise of it is held at
// the player (0x156BE0, renewed every frame); else the held noise goes. Guards hear it as any noise (ainoise.h).
void UpdateMicNoise(SOUNDMGR& s)
{
    // (tests, headless runs read no Settings.ini: SLY2N_HEADSET=1 the headset in use from the start; SLY2N_MICLEVEL="G[@T]"
    //  the microphone's level G from the game's time T on, as the reference's SLY2_POKE of +0x10 / +0x6C / +0x70)
    static const bool s_fHeadsetEnv = std::getenv("SLY2N_HEADSET") != nullptr;
    static bool s_fHeadsetEnvSet = false;
    if (s_fHeadsetEnv && !s_fHeadsetEnvSet) s.fEffect = 1, s_fHeadsetEnvSet = true;
    static const char* s_szLevel = std::getenv("SLY2N_MICLEVEL");
    SetMicCapture(s.fEffect != 0 && !s_szLevel);   // (PC: the microphone open only while the headset is in use)
    PollAudioDevices();              // (PC: a chosen device unplugged / back, every 2 s; nothing while all are the default)
    s.gMic = s.fEffect ? GMicLevel() : 0.0f;
    if (s_szLevel && s.fEffect)
    {
        const char* at = std::strchr(s_szLevel, '@');
        const float t = g_sndhooks.pfnTGame ? g_sndhooks.pfnTGame() : 0.0f;
        s.gMic = !at || t >= std::strtof(at + 1, nullptr) ? std::strtof(s_szLevel, nullptr) : 0.0f;
    }
    glm::vec3 pos(0.0f);
    void* pplayer = g_sndhooks.pfnMicPlayer ? g_sndhooks.pfnMicPlayer(&pos) : nullptr;
    if (!g_sndhooks.pfnHoldMicNoise) return;
    if (pplayer && 0.5f < s.gMic)
    {
        auto eval = [&](const std::array<float, 3>& c) { return c[0] + s.gMic * (c[1] + s.gMic * c[2]); };
        g_sndhooks.pfnHoldMicNoise(&s.pnoiseMic, pplayer, pos, eval(s.clqMicRadius), eval(s.clqMicHeight));
    }
    else if (s.pnoiseMic)
        g_sndhooks.pfnHoldMicNoise(&s.pnoiseMic, nullptr, pos, 0.0f, 0.0f);
}

// orig: 0x1FD830 (the manager's frame)
void UpdateSoundMgr(float dt, float dtFrame)
{
    std::lock_guard<std::recursive_mutex> lock(g_mtxSound);
    SOUNDMGR& s = g_sound;
    s.tClockPrev = s.tClock;
    // orig: 0x1FD830 samples 0x14D240 independently of every game-clock factor.
    // Photo overlays stop factor 8; their dialog still plays on the audio device.
    // (harness: g_fSndFrameClock (every --fixed-dt run; SLY2N_SNDFRAMECLOCK=1 too): the manager's clock runs by the frame
    // step instead of the host's, so runs faster than real time (or slowed by a loaded machine) keep the music's play
    // time (0x1FE3F8, the dances' beats) in step with the game; real-time play keeps the host clock, as the original's
    // EE counter: both advance 1001/60000 s per NTSC frame)
    static const bool s_fFrameClockEnv = std::getenv("SLY2N_SNDFRAMECLOCK") != nullptr;
    // (a skipped cutscene's fast-forward (skipcut.h) runs it by the frame too; the host's clock then continues
    // from there, offset, so it never goes back)
    extern bool g_fSkipCutFast;
    static double s_dtClockOffset = 0.0;
    if (s_fFrameClockEnv || g_fSndFrameClock || g_fSkipCutFast) s.tClock += dtFrame;
    else s.tClock = static_cast<double>(TickNow()) / 294912000.0 + s_dtClockOffset;
    if (g_fSkipCutFast && !(s_fFrameClockEnv || g_fSndFrameClock))
        s_dtClockOffset = s.tClock - static_cast<double>(TickNow()) / 294912000.0;
    LoadSoundBank();
    UpdateMicNoise(s);   // 0x1FDA48 (the USB headset's microphone)
    // (0x1FDBA8: 'SUKR' 12, the disc tray (UpdateCd's +0xA4); the PC has no tray)
    CSnd* top = PvoiceTop();
    const bool fRunning = !g_sndhooks.pfnFGameRunning || g_sndhooks.pfnFGameRunning();
    UpdatePcCarmVoiceLocked(fRunning && !g_fSkipCutFast);
    UpdateEncounterVoiceLocked(fRunning && !g_fSkipCutFast);
    UpdateGuestSongVoiceLocked(fRunning && !g_fSkipCutFast);
    if (fRunning)
    {
        if (s.fMusicPaused)
        {
            if (top) top->Resume();
            if (s.sndResident) s.sndResident->Resume();
            if (s.sndDialog) s.sndDialog->Resume();
            s.fMusicPaused = 0;
        }
    }
    else if (!s.fMusicPaused)
    {
        if (top) top->Pause();
        if (s.sndResident) s.sndResident->Pause();
        if (s.sndDialog) s.sndDialog->Pause();
        s.fMusicPaused = 1;
    }
    float g = 1.0f;
    UpdateStemWeights(dtFrame);
    // (debug: SLY2N_SNDCOUNT=N prints the live 989snd sounds / voices, the game's active sounds and the duck every N frames)
    if (static const int s_cCount = std::getenv("SLY2N_SNDCOUNT") ? std::atoi(std::getenv("SLY2N_SNDCOUNT")) : 0; s_cCount > 0)
    {
        static int s_cFrame = 0;
        if (++s_cFrame % s_cCount == 0)
        {
            // (orphan loopers: a looping sound without a STOP grain still playing with no sound object holding its
            // handle: nothing can stop it any more (R45's class); k: from another bank (pcloader's kept worlds))
            auto& live = LiveSounds();
            std::lock_guard<std::recursive_mutex> lock(live.mutex);
            std::unordered_set<uint32_t> seth;
            for (CSnd* p : live.sounds)
                if (p->m_h) seth.insert(p->m_h);
            std::string strOrphan;
            int cOrphan = 0;
            for (const SNDENDLESS& e : snd_EndlessLoopers())
                if (!seth.count(e.h))
                {
                    ++cOrphan;
                    strOrphan += " " + std::string(e.fFirstBank ? "" : "k") + std::to_string(e.isound);
                }
            std::printf("sndcount: frame %d: %s; %zu active, %zu live; orphan loopers %d%s\n", s_cFrame, snd_Describe().c_str(),
                        s.apsndActive.size(), live.sounds.size(), cOrphan, strOrphan.c_str());
        }
    }
    UpdateDialogEvents(dtFrame);
    if (s.grfState == 3 && dt == 0.0f) g = 0.0f;
    static const SMP s_smpLevel{2.0f, 0.0f, 0.2f};  // 0x2A8288
    const float f = GSmoothSnd(s.agVol[2][0], g, dtFrame, &s_smpLevel);
    SetSoundChannelVolume(0, 2, f);
    SetSoundChannelVolume(1, 2, f);
    SetSoundChannelVolume(2, 2, g);
    // The active sounds (the list may grow while it is walked; removed entries are nulled, then compacted).
    for (std::size_t i = 0; i < s.apsndActive.size(); ++i)
        if (CSnd* p = s.apsndActive[i]) p->UpdateFrame();
    s.apsndActive.erase(std::remove(s.apsndActive.begin(), s.apsndActive.end(), nullptr), s.apsndActive.end());
}

// ---------------------------------------------------------------------------------------------------------
// Commands

namespace
{
struct WORLDBYTES
{
    std::string name;
    FK fk;
    std::vector<uint8_t> ab;
    std::size_t ibMusic = 0;  // the 0x1FD0E8 block: after the S16 group count and the 0x54-byte groups
};

bool FLoadMapRun(const std::string& path, uint32_t addr, std::size_t* pibStart, std::size_t* pibEnd)
{
    std::ifstream in(path);
    std::string line;
    while (std::getline(in, line))
    {
        unsigned long long a = 0, b = 0;
        char func[32] = {};
        if (std::sscanf(line.c_str(), "%llu %llu %31s", &a, &b, func) != 3) continue;
        if (std::strtoul(func, nullptr, 16) == addr)
        {
            *pibStart = static_cast<std::size_t>(a);
            if (pibEnd) *pibEnd = static_cast<std::size_t>(b);
            return true;
        }
    }
    return false;
}

// The world: "boot" / "0", "frontend" / "1", a world record index N (the boot world's 44 records, 0x20F318, at
// the offset its parse map gives), or SECTOR:CB.
bool FLoadWorldBytes(const std::string& arg, const std::string& dirMaps, WORLDBYTES* pw, std::string* pmap)
{
    const FK fkBoot = FkFromRecord(g_disc.PbElf(VA_FK_BOOT_WORLD, 0x40));
    if (arg == "boot" || arg == "0")
    {
        pw->name = "boot";
        pw->fk = fkBoot;
        *pmap = dirMaps + "/w0/map/file-0.map";
    }
    else if (arg == "frontend" || arg == "1")
    {
        pw->name = "frontend";
        pw->fk = FkFromRecord(g_disc.PbElf(VA_FK_FRONTEND, 0x40));
        *pmap = dirMaps + "/w1/map/file-2.map";
    }
    else if (const auto colon = arg.find(':'); colon != std::string::npos)
    {
        pw->name = arg;
        pw->fk.isector = static_cast<uint32_t>(std::strtoul(arg.c_str(), nullptr, 0));
        pw->fk.cb = static_cast<uint32_t>(std::strtoul(arg.c_str() + colon + 1, nullptr, 0));
        pmap->clear();
    }
    else
    {
        const int irec = std::atoi(arg.c_str());
        std::size_t ib = 0;
        if (!FLoadMapRun(dirMaps + "/w0/map/file-0.map", 0x20F318, &ib, nullptr))
        {
            std::fprintf(stderr, "no boot world map %s/w0/map/file-0.map (for the world records)\n", dirMaps.c_str());
            return false;
        }
        CBinaryInputStream bis;
        bis.OpenBuffer(g_disc.ReadWorld(fkBoot));
        bis.m_ib = ib;
        const int c = static_cast<int>(bis.U32Read());
        bis.U32Read();
        bool fFound = false;
        for (int i = 0; i < c; i++)
        {
            uint8_t rec[0x40];
            bis.ReadBytes(rec, sizeof(rec));
            bis.U8Read();
            bis.U8Read();
            bis.U8Read();
            const int cw = bis.U8Read();
            for (int j = 0; j < cw; j++) bis.U16Read();
            if (i == irec)
            {
                pw->fk = FkFromRecord(rec);
                fFound = true;
            }
        }
        if (!fFound)
        {
            std::fprintf(stderr, "no world record %d\n", irec);
            return false;
        }
        pw->name = "w" + std::to_string(irec);
        *pmap = dirMaps + "/w" + std::to_string(irec) + "/map/file-3.map";
    }
    if (pw->fk.cb == 0)
    {
        std::fprintf(stderr, "%s: the world record has no file\n", pw->name.c_str());
        return false;
    }
    pw->ab = g_disc.ReadWorld(pw->fk);
    if (pw->ab.size() < 2) return false;
    int16_t cgroup = 0;
    std::memcpy(&cgroup, pw->ab.data(), 2);
    pw->ibMusic = 2 + static_cast<std::size_t>(cgroup) * 0x54;
    return true;
}

// Loads world W's sound block (checked against the parse map when there is one).
bool FLoadWorldSound(const std::string& arg, const std::string& dirMaps, WORLDBYTES* pw)
{
    std::string pathMap;
    if (!FLoadWorldBytes(arg, dirMaps, pw, &pathMap)) return false;
    CBinaryInputStream bis;
    bis.OpenMemory(static_cast<int>(pw->ab.size()), pw->ab.data());
    bis.m_ib = pw->ibMusic;
    CLoadTrace trace(&bis);
    g_ploadtrace = &trace;
    ResetSoundMgr();
    LoadMusicFromBrx(&bis);
    g_ploadtrace = nullptr;
    const std::size_t ibEnd = bis.m_ib;
    std::size_t a = 0, b = 0;
    if (!pathMap.empty() && FLoadMapRun(pathMap, 0x1FD0E8, &a, &b))
        std::printf("%s: sound block %zu..%zu, the parse map's 0x1FD0E8 run %zu..%zu: %s\n", pw->name.c_str(),
                    pw->ibMusic, ibEnd, a, b, (a == pw->ibMusic && b == ibEnd) ? "match" : "MISMATCH");
    else
        std::printf("%s: sound block %zu..%zu (no parse map)\n", pw->name.c_str(), pw->ibMusic, ibEnd);
    return true;
}

void RunSound(double tSeconds, const std::function<bool()>& pfnDone = nullptr)
{
    using clock = std::chrono::steady_clock;
    const auto tStart = clock::now();
    auto next = tStart;
    double tReport = 0.0;
    for (;;)
    {
        const double t = std::chrono::duration<double>(clock::now() - tStart).count();
        if (t >= tSeconds) break;
        UpdateSoundMgr(1.0f / 60.0f, 1.0f / 60.0f);
        if (t >= tReport)
        {
            std::printf("  %5.1f s  %s\n", t, snd_Describe().c_str());
            std::fflush(stdout);
            tReport += 2.0;
        }
        if (pfnDone && pfnDone()) break;
        next += std::chrono::microseconds(16667);
        std::this_thread::sleep_until(next);
    }
}

std::string KeyText(const FK& fk)
{
    char ach[80];
    std::snprintf(ach, sizeof(ach), "id %5u sector 0x%06X cb 0x%08X", fk.id, fk.isector, fk.cb);
    return ach;
}
}  // namespace

int ListSoundsCommand(const std::string& world, const std::string& dirMaps)
{
    WORLDBYTES w;
    if (!FLoadWorldSound(world, dirMaps, &w)) return 1;
    SOUNDMGR& s = g_sound;
    const FK fkBank = FkFromRecord(s.keyBank);
    int cLooper = 0;
    const uint32_t hbank = fkBank.cb ? snd_BankLoadByLoc(fkBank.isector) : 0;
    for (std::size_t i = 0; i < s.aflagsSound.size(); ++i)
        if (snd_IsSoundALooper(hbank, static_cast<int>(i))) cLooper++;
    int cid = 0;
    for (int i : s.aisoundFromId) cid += i >= 0;
    std::printf("bank      %s: %d sounds (SBlk bank id %u), %d loopers; the world's table: %zu sounds, %d of %zu "
                "sound ids mapped\n",
                KeyText(fkBank).c_str(), snd_BankSoundCount(hbank), snd_BankId(hbank), cLooper, s.aflagsSound.size(), cid,
                s.aisoundFromId.size());
    snd_UnloadBank(hbank);
    if (s.president)
        std::printf("resident  %s: %s\n", KeyText(s.president->fk).c_str(), SpiopDescribeFile(s.president->fk.isector).c_str());
    std::printf("targets  ");
    for (int id : s.aidTarget) std::printf(" %d", id);
    std::printf("\nlanguages");
    for (int l : s.alanguage) std::printf(" %d", l);
    std::printf(" (using %d)\n", s.ilanguage);
    for (const SNDSTREAM& m : s.amusic)
        std::printf("music %4d %s: %s\n", m.id, KeyText(m.fk).c_str(),
                    m.fk.cb ? SpiopDescribeFile(m.fk.isector).c_str() : "(no file)");
    for (const SNDSTREAM& d : s.adialog)
        std::printf("dialog %5d speaker %4d %s %5.2f s %3zu events%s\n", d.id, d.oidSpeaker, KeyText(d.fk).c_str(),
                    d.tLength, d.aevent.size(), d.fNoHeadset ? " (no headset)" : "");
    std::printf("%zu music tracks, %zu dialog lines\n", s.amusic.size(), s.adialog.size());
    return 0;
}

int PlayMusicCommand(const std::string& world, const std::string& dirMaps, int idMusic, double tSeconds, int istem)
{
    StartupSound();
    WORLDBYTES w;
    if (!FLoadWorldSound(world, dirMaps, &w)) return 1;
    LoadSoundBank();
    if (idMusic < 0)
        for (const SNDSTREAM& m : g_sound.amusic)
            if (m.fk.cb)
            {
                idMusic = m.id;
                break;
            }
    static int s_istem = 1;
    s_istem = istem;
    g_sndhooks.pfnMusicStem = [] { return s_istem; };
    std::printf("resident %s, music %d, stem %d\n", g_sound.president ? KeyText(g_sound.president->fk).c_str() : "none",
                idMusic, istem);
    if (idMusic >= 0 && !PsndPushMusic(idMusic)) std::printf("no music %d\n", idMusic);
    RunSound(tSeconds);
    ShutdownSound();
    return 0;
}

int PlaySfxCommand(const std::string& world, const std::string& dirMaps, int sfxid, double tSeconds)
{
    StartupSound();
    WORLDBYTES w;
    if (!FLoadWorldSound(world, dirMaps, &w)) return 1;
    LoadSoundBank();
    if (g_sound.sndResident) g_sound.sndResident->Stop(0.0f);  // (only the effects / the line)
    g_sound.sndResident = CSndRef();
    std::vector<int> aid;
    if (sfxid >= 0) aid.push_back(sfxid);
    else
        for (std::size_t i = 0; i < g_sound.aisoundFromId.size(); ++i)
            if (g_sound.aisoundFromId[i] >= 0 && g_sound.aflagsSound[g_sound.aisoundFromId[i]] != 2)
                aid.push_back(static_cast<int>(i));
    for (int id : aid)
    {
        const int isound = IsoundFromSfxid(id);
        std::printf("sound id %d: bank sound %d%s\n", id, isound,
                    isound >= 0 && g_sound.aflagsSound[isound] == 2 ? " (looper)" : "");
        CSndRef r(PsndStartSound(id));
        RunSound(sfxid >= 0 ? tSeconds : std::min(tSeconds, 3.0), [] { return snd_CSoundsActive() == 0; });
        if (r) r->Stop(0.0f);
        RunSound(0.3);
    }
    ShutdownSound();
    return 0;
}

int PlayDialogCommand(const std::string& world, const std::string& dirMaps, int idDialog, double tSeconds)
{
    StartupSound();
    WORLDBYTES w;
    if (!FLoadWorldSound(world, dirMaps, &w)) return 1;
    if (g_sound.sndResident) g_sound.sndResident->Stop(0.0f);  // (only the effects / the line)
    g_sound.sndResident = CSndRef();
    if (idDialog < 0 && !g_sound.adialog.empty()) idDialog = g_sound.adialog.front().id;
    g_sndhooks.pfnDialogEvent = [](int oid, int k, int32_t v) {
        std::printf("  event: speaker %d target %d value %d (t %.2f)\n", oid, k, v, TDialog());
    };
    if (!PsndStartDialog(idDialog)) std::printf("no dialog %d\n", idDialog);
    RunSound(tSeconds, [] { return !g_sound.sndDialog; });
    ShutdownSound();
    return 0;
}

// (the skip's end-state check, skipcut.h: the music playing on top and the stack's depth)
int IdMusicTop(int* pcStack)
{
    std::lock_guard<std::recursive_mutex> lock(g_mtxSound);
    if (pcStack) *pcStack = static_cast<int>(g_sound.asndMusic.size());
    const CSndVoice* p = g_sound.asndMusic.empty() ? nullptr : static_cast<CSndVoice*>(g_sound.asndMusic.back().get());
    return p && p->m_pstream ? p->m_pstream->id : -1;
}

