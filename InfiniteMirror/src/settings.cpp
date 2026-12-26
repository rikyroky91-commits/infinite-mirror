// Infinite Mirror - saved settings (%LOCALAPPDATA%\InfiniteMirror\settings.ini).
#include "app.h"

// one list for loading and saving
template <class Num, class Flag, class Text> static void ForEach(Num num, Flag flag, Text text) {
    text(L"name", g.name);
    text(L"pin", g.pin);
    flag(L"usePin", g.usePin);
    num(L"res", g.res, 0, (int)kRes.size() - 1);
    num(L"fps", g.fps, 0, 1);
    num(L"codec", g.codec, 0, 1);
    num(L"engine", g.engine, 0, 2);
    flag(L"hdr", g.hdr);
    flag(L"upscale", g.upscale);
    flag(L"rtx", g.rtx);
    flag(L"framegen", g.framegen);
    flag(L"toHdr", g.toHdr);
    num(L"sharpness", g.sharpness, 0, 3);
    flag(L"neural", g.neural);
    num(L"neuralIntensity", g.neuralIntensity, 0, 200);
    text(L"neuralTrusted", g.neuralTrusted);
    flag(L"fullscreen", g.fullscreen);
    num(L"aspect", g.aspect, 0, 2);
    flag(L"osd", g.osd);
    num(L"latency", g.latency, 0, 2);
    num(L"bufferMs", g.bufferMs, 50, 500);
    flag(L"audio", g.audio);
    flag(L"input", g.input);
    num(L"source", g.source, 0, 2);
    num(L"nxLink", g.nxLink, 0, 2);
    text(L"nxIp", g.nxIp);
    text(L"nxLast", g.nxLast);
    text(L"androidDevice", g.androidDevice);
    text(L"androidLast", g.androidLast);
    num(L"androidMode", g.androidMode, 0, 1);
    flag(L"androidScreenOff", g.androidScreenOff);
}

void LoadSettings() {
    auto num = [](const wchar_t *k, int &v, int lo, int hi) {
        int n = (int)GetPrivateProfileIntW(L"s", k, v, iniPath.c_str());
        if (n >= lo && n <= hi) v = n;         // anything else: a damaged file or another version, keep the default
    };
    auto flag = [](const wchar_t *k, bool &v) { v = GetPrivateProfileIntW(L"s", k, v, iniPath.c_str()) != 0; };
    auto text = [](const wchar_t *k, std::wstring &v) {
        wchar_t buf[256];
        GetPrivateProfileStringW(L"s", k, v.c_str(), buf, 256, iniPath.c_str());
        v = buf;
    };
    ForEach(num, flag, text);
    if (g.name == L"AirPlay PC") g.name = L"Infinite Mirror";  // old default name -> new default name
}

void SaveSettings() {
    auto put = [](const wchar_t *k, const std::wstring &v) { WritePrivateProfileStringW(L"s", k, v.c_str(), iniPath.c_str()); };
    ForEach([&](const wchar_t *k, int &v, int, int) { put(k, std::to_wstring(v)); },
            [&](const wchar_t *k, bool &v) { put(k, v ? L"1" : L"0"); },
            [&](const wchar_t *k, std::wstring &v) { put(k, v); });
}
