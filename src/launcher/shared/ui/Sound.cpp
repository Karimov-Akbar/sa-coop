#include <windows.h>
#include <mmsystem.h>

#include <cstring>

#include "shared/lib/res/Resources.h"
#include "shared/ui/Ui.h"

namespace coop::launcher::ui {

namespace {

bool g_on = true;

// PlaySound plays one sound a process: a new one cut the last off in the middle, and the mouse run across the menu
// crackled (09.12). Each sound gets a waveOut stream of its own instead, and Windows mixes them.
struct Voice {
    HWAVEOUT out = nullptr;
    WAVEHDR hdr{};
};
Voice g_voices[8];
ULONGLONG g_lastHighlight = 0;
constexpr ULONGLONG kHighlightGapMs = 45;  // the mouse over several items at once: one tick, not a buzz

bool Parse(std::string_view wav, WAVEFORMATEX& fmt, const char*& data, DWORD& size) {
    if (wav.size() < 12 || memcmp(wav.data(), "RIFF", 4) != 0 || memcmp(wav.data() + 8, "WAVE", 4) != 0) return false;
    bool haveFmt = false;
    data = nullptr;
    for (size_t at = 12; at + 8 <= wav.size();) {
        uint32_t len;
        memcpy(&len, wav.data() + at + 4, 4);
        if (len > wav.size() - at - 8) return false;
        const char* body = wav.data() + at + 8;
        if (memcmp(wav.data() + at, "fmt ", 4) == 0 && len >= 16) {
            memset(&fmt, 0, sizeof fmt);
            memcpy(&fmt, body, 16);  // PCM: the part of WAVEFORMATEX before cbSize
            haveFmt = fmt.wFormatTag == WAVE_FORMAT_PCM;
        } else if (memcmp(wav.data() + at, "data", 4) == 0) {
            data = body, size = len;
        }
        at += 8 + len + (len & 1);
    }
    return haveFmt && data && size;
}

// the streams that have played out are closed here, on the window's thread (never from waveOut's callback)
void Reap() {
    for (Voice& v : g_voices)
        if (v.out && (v.hdr.dwFlags & WHDR_DONE)) {
            waveOutUnprepareHeader(v.out, &v.hdr, sizeof v.hdr);
            waveOutClose(v.out);
            v.out = nullptr;
        }
}

}  // namespace

void SetSoundOn(bool on) { g_on = on; }

void SetVolume(float volume) {
    // the launcher's own volume in the Windows mixer: every stream of it
    DWORD v = (DWORD)(volume < 0 ? 0 : volume > 1 ? 0xFFFF : volume * 0xFFFF);
    waveOutSetVolume(nullptr, v | (v << 16));
}

void Play(Sound sound) {
    if (!g_on) return;
    if (sound == Sound::Highlight) {
        ULONGLONG now = GetTickCount64();
        if (now - g_lastHighlight < kHighlightGapMs) return;
        g_lastHighlight = now;
    }
    static const wchar_t* const kNames[] = {L"SND_HIGHLIGHT", L"SND_SELECT", L"SND_BACK", L"SND_ERROR",
                                            L"SND_MISSION",   L"SND_NOISE",  L"SND_START"};
    std::string_view wav = res::Bytes(kNames[(int)sound]);
    WAVEFORMATEX fmt;
    const char* data;
    DWORD size;
    if (!Parse(wav, fmt, data, size)) return;
    Reap();
    for (Voice& v : g_voices) {
        if (v.out) continue;
        if (waveOutOpen(&v.out, WAVE_MAPPER, &fmt, 0, 0, CALLBACK_NULL) != MMSYSERR_NOERROR) return void(v.out = nullptr);
        v.hdr = WAVEHDR{};
        v.hdr.lpData = const_cast<char*>(data);  // the exe's resource: it outlives the stream, waveOut only reads it
        v.hdr.dwBufferLength = size;
        if (waveOutPrepareHeader(v.out, &v.hdr, sizeof v.hdr) != MMSYSERR_NOERROR || waveOutWrite(v.out, &v.hdr, sizeof v.hdr) != MMSYSERR_NOERROR) {
            waveOutUnprepareHeader(v.out, &v.hdr, sizeof v.hdr);
            waveOutClose(v.out);
            v.out = nullptr;
        }
        return;
    }
    // eight sounds at once: this one is skipped
}

}  // namespace coop::launcher::ui
