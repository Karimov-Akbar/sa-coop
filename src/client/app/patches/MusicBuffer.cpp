// The game makes the DirectSound buffer of its music once, at the start (CAEStreamingChannel::Initialise), and never looks
// whether it came: where Windows refuses it, the music's thread reads address 0 (0x4D7BD6) and the game falls before its
// menu, every time (23.12). Then a simpler buffer is asked for, and with none a silent one stands in: it keeps the time
// as a real one does, so everything that waits for the end of a track goes on.
#include "app/patches/MusicBuffer.h"

#include <windows.h>
#include <mmreg.h>
#include <dsound.h>

#include <algorithm>
#include <mutex>
#include <vector>

#include "common/lib/log/Log.h"
#include "shared/game/Game.h"
#include "shared/lib/memory/Memory.h"

namespace coop::patches {

namespace {

constexpr DWORD kBytes = 0xC0000;  // the game's own size of it: two halves of 0x60000, 16 bit stereo

class SilentBuffer final : public IDirectSoundBuffer8 {
public:
    // never freed: the game lets go of it only as it closes, with its music's thread perhaps still in here
    HRESULT STDMETHODCALLTYPE QueryInterface(REFIID, void** out) noexcept override {
        if (out) *out = nullptr;
        return E_NOINTERFACE;
    }
    ULONG STDMETHODCALLTYPE AddRef() noexcept override { return 1; }
    ULONG STDMETHODCALLTYPE Release() noexcept override { return 1; }

    HRESULT STDMETHODCALLTYPE GetCaps(LPDSBCAPS) noexcept override { return DSERR_UNSUPPORTED; }
    HRESULT STDMETHODCALLTYPE GetCurrentPosition(LPDWORD play, LPDWORD write) noexcept override {
        std::lock_guard lock(m_lock);
        DWORD at = Now();
        if (play) *play = at;
        if (write) *write = at;
        return DS_OK;
    }
    HRESULT STDMETHODCALLTYPE GetFormat(LPWAVEFORMATEX, DWORD, LPDWORD) noexcept override { return DSERR_UNSUPPORTED; }
    HRESULT STDMETHODCALLTYPE GetVolume(LPLONG v) noexcept override {
        if (v) *v = m_volume;
        return DS_OK;
    }
    HRESULT STDMETHODCALLTYPE GetPan(LPLONG v) noexcept override {
        if (v) *v = 0;
        return DS_OK;
    }
    HRESULT STDMETHODCALLTYPE GetFrequency(LPDWORD v) noexcept override {
        std::lock_guard lock(m_lock);
        if (v) *v = m_rate;
        return DS_OK;
    }
    HRESULT STDMETHODCALLTYPE GetStatus(LPDWORD v) noexcept override {
        std::lock_guard lock(m_lock);
        Now();
        if (v) *v = m_playing ? DSBSTATUS_PLAYING | (m_loops ? DSBSTATUS_LOOPING : 0) : 0;
        return DS_OK;
    }
    HRESULT STDMETHODCALLTYPE Initialize(LPDIRECTSOUND, LPCDSBUFFERDESC) noexcept override { return DSERR_ALREADYINITIALIZED; }
    HRESULT STDMETHODCALLTYPE Lock(DWORD from, DWORD bytes, LPVOID* p1, LPDWORD n1, LPVOID* p2, LPDWORD n2, DWORD flags) noexcept override {
        if (flags & DSBLOCK_FROMWRITECURSOR) GetCurrentPosition(nullptr, &from);
        if (flags & DSBLOCK_ENTIREBUFFER) bytes = kBytes;
        if (!p1 || !n1 || from >= kBytes || bytes > kBytes) return DSERR_INVALIDPARAM;
        *p1 = m_data.data() + from;
        *n1 = std::min(bytes, kBytes - from);
        if (p2) *p2 = *n1 < bytes ? m_data.data() : nullptr;
        if (n2) *n2 = bytes - *n1;
        return DS_OK;
    }
    HRESULT STDMETHODCALLTYPE Play(DWORD, DWORD, DWORD flags) noexcept override {
        std::lock_guard lock(m_lock);
        m_from = Now(), m_fromMs = GetTickCount64();
        m_playing = true, m_loops = (flags & DSBPLAY_LOOPING) != 0;
        return DS_OK;
    }
    HRESULT STDMETHODCALLTYPE SetCurrentPosition(DWORD at) noexcept override {
        std::lock_guard lock(m_lock);
        m_from = at % kBytes & ~3u, m_fromMs = GetTickCount64();
        return DS_OK;
    }
    HRESULT STDMETHODCALLTYPE SetFormat(LPCWAVEFORMATEX) noexcept override { return DSERR_UNSUPPORTED; }
    HRESULT STDMETHODCALLTYPE SetVolume(LONG v) noexcept override {
        m_volume = v;
        return DS_OK;
    }
    HRESULT STDMETHODCALLTYPE SetPan(LONG) noexcept override { return DS_OK; }
    HRESULT STDMETHODCALLTYPE SetFrequency(DWORD rate) noexcept override {
        std::lock_guard lock(m_lock);
        m_from = Now(), m_fromMs = GetTickCount64();
        m_rate = rate ? rate : 48000;
        return DS_OK;
    }
    HRESULT STDMETHODCALLTYPE Stop() noexcept override {
        std::lock_guard lock(m_lock);
        m_from = Now();
        m_playing = false;
        return DS_OK;
    }
    HRESULT STDMETHODCALLTYPE Unlock(LPVOID, DWORD, LPVOID, DWORD) noexcept override { return DS_OK; }
    HRESULT STDMETHODCALLTYPE Restore() noexcept override { return DS_OK; }
    HRESULT STDMETHODCALLTYPE SetFX(DWORD, LPDSEFFECTDESC, LPDWORD) noexcept override { return DSERR_CONTROLUNAVAIL; }
    HRESULT STDMETHODCALLTYPE AcquireResources(DWORD, DWORD, LPDWORD) noexcept override { return DSERR_CONTROLUNAVAIL; }
    HRESULT STDMETHODCALLTYPE GetObjectInPath(REFGUID, DWORD, REFGUID, LPVOID*) noexcept override { return DSERR_OBJECTNOTFOUND; }

private:
    DWORD Now() {  // under the lock
        if (!m_playing) return m_from;
        uint64_t at = m_from + (GetTickCount64() - m_fromMs) * m_rate / 1000 * 4;
        if (!m_loops && at >= kBytes) m_playing = false, m_from = 0, at = 0;
        return (DWORD)(at % kBytes);
    }
    std::mutex m_lock;
    std::vector<uint8_t> m_data = std::vector<uint8_t>(kBytes);
    DWORD m_from = 0, m_rate = 48000;
    uint64_t m_fromMs = 0;
    LONG m_volume = 0;
    bool m_playing = false, m_loops = false;
};

using InitFn = bool(__fastcall*)(uint8_t* self, void* edx);
InitFn g_origInit = nullptr;

// a buffer without effects: AddFX would stop the music to set them and leave it stopped as they fail
bool __fastcall NoEffects(uint8_t*, void*) { return false; }
#ifdef _WIN64
using BassEQFn = void(__fastcall*)(void* self, void* edx, int8_t mode, float scale);
BassEQFn g_origBassEQ = nullptr;
void __fastcall SkipBassEQ(void*, void*, int8_t, float) {}
#endif

bool __fastcall HookInit(uint8_t* self, void* edx) {
    g_origInit(self, edx);
    auto*& buffer = game::Field<IDirectSoundBuffer*>(self, GAME_FIELD_OFFSET("CAEAudioChannel", "m_pDirectSoundBuffer", 0x08));
    if (buffer) return true;
    auto* sound = game::Field<IDirectSound8*>(self, GAME_FIELD_OFFSET("CAEAudioChannel", "m_pDirectSound", 0x04));
    DSBUFFERDESC d{};
    d.dwSize = 0x24;  // DirectX 7's, as the game's own
    d.dwBufferBytes = kBytes;
    d.lpwfxFormat = (WAVEFORMATEX*)(self + GAME_FIELD_OFFSET("CAEAudioChannel", "m_WaveFormat", 0x47));  // m_WaveFormat
    // the game's own flags once more, for the reason in the log; then without the effects and the place it asks for
    HRESULT first = E_POINTER, second = E_POINTER;
    if (sound) {
        d.dwFlags = 0x182A8;
        first = sound->CreateSoundBuffer(&d, &buffer, nullptr);
        if (FAILED(first)) {
            buffer = nullptr;
            d.dwFlags = DSBCAPS_GETCURRENTPOSITION2 | DSBCAPS_GLOBALFOCUS | DSBCAPS_CTRLVOLUME | DSBCAPS_CTRLFREQUENCY;
            second = sound->CreateSoundBuffer(&d, &buffer, nullptr);
            if (FAILED(second)) buffer = nullptr;
        }
    }
    LOGW("Windows gave the game no sound buffer for its music (%08lX, a simpler one %08lX): %s", first, second,
         buffer ? "it has one now" : "the music is silent in this run");
    if (!buffer) buffer = (IDirectSoundBuffer*)new SilentBuffer;  // one table of functions, the longer name only adds to it
    if (FAILED(first)) {
#ifdef _WIN64
        uintptr_t bass = game::binding::Symbol("?SetBassEQ@CAEStreamingChannel@@QEAAXCM@Z");
        if (bass) mem::HookResolvedFnShift<&SkipBassEQ>(bass, &g_origBassEQ, "CAEStreamingChannel::SetBassEQ (no effects)");
#else
        mem::RedirectCall(0x4F1F5D, (void*)&NoEffects, nullptr);  // CAEStreamingChannel::SetBassEQ -> AddFX
#endif
    }
    // what CAEStreamingChannel::Initialise does with a buffer that came
    self[GAME_FIELD_OFFSET("CAEStreamingChannel", "m_bInitialised", 0x60)] = 1;
    game::CallMethod<0x4D7A70>(self, 48000u);  // CAEAudioChannel::SetOriginalFrequency
    game::Field<uint8_t*>(self, GAME_FIELD_OFFSET("CAEStreamingChannel", "m_pReadBuffer", 0x68)) = self + GAME_FIELD_OFFSET("CAEStreamingChannel", "m_ReadBuffer", 0x6C);
    self[GAME_FIELD_OFFSET("CAEAudioChannel", "m_bLooping", 0x44)] = 1;
    return true;
}

}  // namespace

void InstallMusicBuffer() {
#ifdef _WIN64
    mem::RedirectCallInShift<&HookInit>("?Initialise@CAEAudioHardware@@QEAAEXZ",
                                         "?Initialise@CAEStreamingChannel@@QEAA_NXZ", 0, &g_origInit,
                                         "CAEAudioHardware::Initialise -> CAEStreamingChannel::Initialise");
#else
    mem::RedirectCallFn(0x4D9A9A, &HookInit, &g_origInit);  // CAEAudioHardware::Initialise
#endif
}

}  // namespace coop::patches
