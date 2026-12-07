#define WIN32_LEAN_AND_MEAN
#define _CRT_SECURE_NO_WARNINGS

#include <windows.h>
#include <commctrl.h>
#include <winsock2.h>
#include <ws2tcpip.h>
#include <setupapi.h>
#include <devguid.h>
#include <initguid.h>
#include <ntddser.h>
#include <dwmapi.h>

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <ctype.h>

#pragma comment(lib, "comctl32.lib")
#pragma comment(lib, "ws2_32.lib")
#pragma comment(lib, "setupapi.lib")

#define RIG_OK 0
#define RIG_EINVAL (-1)
#define RIG_ENAVAIL (-11)

#define IDC_PORT 101
#define IDC_LOG 112
#define IDC_HINT 111

#define WM_APP_STATUS (WM_APP + 1)
#define WM_APP_FREQ (WM_APP + 2)
#define WM_APP_AUTOSTART (WM_APP + 3)

static const char *DUMP_STATE =
    "0\n2\n1\n"
    "150000.000000 30000000.000000 0x2d -1 -1 0x10000003 0x1\n"
    "0 0 0 0 0 0 0\n0 0 0 0 0 0 0\n0 0\n0 0\n0\n0\n0\n0\n"
    "0 0 0 0 0 0 0 0\n0 0 0 0 0 0 0 0\n"
    "0x00000000\n0x00000000\n0x00000000\n0x00000000\n0x00000000\n0x00000000\n";

struct Radio {
    HANDLE h;
    CRITICAL_SECTION lock;
    volatile LONG stop;
    volatile LONG logEnabled;
    long freqHz;
    char mode[16];
    int bfo;
    int rssi;
    int snr;
    long wsjtxHz;
    char band[16];
    char rest[2048];
    HANDLE reader;
};

static Radio g_radio;
static HWND g_hwnd;
static SOCKET g_listen = INVALID_SOCKET;
static char g_listenHost[64] = "";
static int g_listenPort = 0;
static HANDLE g_acceptThread;
static volatile LONG g_run;
static int g_passband = 2700;
static int g_ptt = 0;
static int g_split = 0;
static char g_portOverride[32] = "";
static char g_host[64] = "127.0.0.1";
static int g_tcp = 4532;
static int g_baud = 115200;
static char g_theme[16] = "system";
static int g_dark = 0;
static HBRUSH g_bgBrush = NULL;
static HBRUSH g_listBrush = NULL;

#define IDM_COM_AUTO 2000
#define IDM_COM_BASE 2100
#define IDM_SET_IP 2201
#define IDM_SET_PORT 2202
#define IDM_RESTART 2204
#define IDM_THEME_SYSTEM 2210
#define IDM_THEME_LIGHT 2211
#define IDM_THEME_DARK 2212

static void formatHz(char *buf, size_t n, long hz);
static void applyTheme(HWND hwnd);

static void postStatus(const char *text, COLORREF color)
{
    char *copy = _strdup(text);
    PostMessage(g_hwnd, WM_APP_STATUS, (WPARAM)color, (LPARAM)copy);
}

static void postFreq(int which, long hz)
{
    PostMessage(g_hwnd, WM_APP_FREQ, (WPARAM)which, (LPARAM)hz);
}

static void radioSend(const char *cmd)
{
    char buf[64];
    size_t n = strlen(cmd);
    if (n == 0 || n >= sizeof(buf) - 2)
        return;
    memcpy(buf, cmd, n);
    if (n > 1)
        buf[n++] = '\r';
    DWORD wrote = 0;
    EnterCriticalSection(&g_radio.lock);
    HANDLE h = g_radio.h;
    if (h && h != INVALID_HANDLE_VALUE)
        WriteFile(h, buf, (DWORD)n, &wrote, NULL);
    LeaveCriticalSection(&g_radio.lock);
}

static void addLog(HWND hwnd, const char *text)
{
    HWND log = GetDlgItem(hwnd, IDC_LOG);
    if (!log || !text)
        return;
    SYSTEMTIME st;
    GetLocalTime(&st);
    char line[240];
    sprintf(line, "%02u:%02u:%02u  %s", st.wHour, st.wMinute, st.wSecond, text);
    int idx = (int)SendMessageA(log, LB_ADDSTRING, 0, (LPARAM)line);
    while (SendMessage(log, LB_GETCOUNT, 0, 0) > 200) {
        SendMessage(log, LB_DELETESTRING, 0, 0);
        idx--;
    }
    if (idx < 0)
        idx = (int)SendMessage(log, LB_GETCOUNT, 0, 0) - 1;
    if (idx >= 0) {
        SendMessage(log, LB_SETCARETINDEX, idx, FALSE);
        SendMessage(log, LB_SETTOPINDEX, idx, 0);
    }
}

static void handleLogLine(char *line)
{
    while (*line == ' ' || *line == '\t' || *line == '\r')
        line++;
    if (!*line || !strchr(line, ','))
        return;
    char *parts[20];
    int np = 0;
    char *p = line;
    while (np < 20) {
        parts[np++] = p;
        char *c = strchr(p, ',');
        if (!c)
            break;
        *c = 0;
        p = c + 1;
    }
    for (int i = 0; i < np; i++) {
        char *a = parts[i];
        while (*a == ' ' || *a == '\t')
            a++;
        char *e = a + strlen(a);
        while (e > a && (e[-1] == ' ' || e[-1] == '\r' || e[-1] == '\t'))
            *--e = 0;
        parts[i] = a;
    }
    if (np < 12)
        return;
    char mode[16];
    strncpy(mode, parts[5], sizeof(mode) - 1);
    mode[sizeof(mode) - 1] = 0;
    for (char *m = mode; *m; m++)
        *m = (char)toupper((unsigned char)*m);
    if (strcmp(mode, "USB") && strcmp(mode, "LSB") && strcmp(mode, "AM") && strcmp(mode, "FM"))
        return;
    char *end = NULL;
    double rawD = strtod(parts[1], &end);
    if (end == parts[1])
        return;
    double bfoD = strtod(parts[2], &end);
    double rssiD = strtod(parts[10], &end);
    double snrD = strtod(parts[11], &end);
    long raw = (long)rawD;
    int bfo = (int)bfoD;
    long hz = (strcmp(mode, "FM") == 0)
                  ? (raw > 100000 ? raw : raw * 10000)
                  : (raw > 100000 ? raw : raw * 1000 + bfo);
    char band[16];
    strncpy(band, parts[4], sizeof(band) - 1);
    band[sizeof(band) - 1] = 0;
    for (char *m = band; *m; m++)
        *m = (char)toupper((unsigned char)*m);
    EnterCriticalSection(&g_radio.lock);
    int changed = (hz != g_radio.freqHz) || strcmp(g_radio.mode, mode) != 0;
    g_radio.freqHz = hz;
    g_radio.bfo = bfo;
    g_radio.rssi = (int)rssiD;
    g_radio.snr = (int)snrD;
    strncpy(g_radio.mode, mode, sizeof(g_radio.mode) - 1);
    g_radio.mode[sizeof(g_radio.mode) - 1] = 0;
    strncpy(g_radio.band, band, sizeof(g_radio.band) - 1);
    g_radio.band[sizeof(g_radio.band) - 1] = 0;
    g_radio.logEnabled = 1;
    LeaveCriticalSection(&g_radio.lock);
    if (changed)
        postFreq(1, hz);
}

static DWORD WINAPI readerThread(LPVOID)
{
    while (!g_radio.stop) {
        char chunk[256];
        DWORD n = 0;
        if (!ReadFile(g_radio.h, chunk, sizeof(chunk), &n, NULL)) {
            Sleep(200);
            continue;
        }
        if (n == 0) {
            Sleep(20);
            continue;
        }
        EnterCriticalSection(&g_radio.lock);
        size_t have = strlen(g_radio.rest);
        if (have + n >= sizeof(g_radio.rest))
            have = 0;
        memcpy(g_radio.rest + have, chunk, n);
        g_radio.rest[have + n] = 0;
        for (;;) {
            char *nl = strpbrk(g_radio.rest, "\r\n");
            if (!nl)
                break;
            *nl = 0;
            char line[512];
            strncpy(line, g_radio.rest, sizeof(line) - 1);
            line[sizeof(line) - 1] = 0;
            char *next = nl + 1;
            if (*next == '\n' || *next == '\r')
                next++;
            memmove(g_radio.rest, next, strlen(next) + 1);
            LeaveCriticalSection(&g_radio.lock);
            if (line[0])
                handleLogLine(line);
            EnterCriticalSection(&g_radio.lock);
        }
        LeaveCriticalSection(&g_radio.lock);
    }
    return 0;
}

static int openSerial(const char *port, int baud)
{
    char path[64];
    sprintf(path, "\\\\.\\%s", port);
    g_radio.h = CreateFileA(path, GENERIC_READ | GENERIC_WRITE, 0, NULL, OPEN_EXISTING, 0, NULL);
    if (g_radio.h == INVALID_HANDLE_VALUE)
        return -1;
    DCB dcb;
    memset(&dcb, 0, sizeof(dcb));
    dcb.DCBlength = sizeof(dcb);
    if (!GetCommState(g_radio.h, &dcb))
        return -1;
    dcb.BaudRate = (DWORD)baud;
    dcb.ByteSize = 8;
    dcb.Parity = NOPARITY;
    dcb.StopBits = ONESTOPBIT;
    if (!SetCommState(g_radio.h, &dcb))
        return -1;
    EscapeCommFunction(g_radio.h, SETDTR);
    EscapeCommFunction(g_radio.h, SETRTS);
    COMMTIMEOUTS to;
    to.ReadIntervalTimeout = MAXDWORD;
    to.ReadTotalTimeoutConstant = 0;
    to.ReadTotalTimeoutMultiplier = 0;
    to.WriteTotalTimeoutConstant = 200;
    to.WriteTotalTimeoutMultiplier = 0;
    SetCommTimeouts(g_radio.h, &to);
    PurgeComm(g_radio.h, PURGE_RXCLEAR | PURGE_TXCLEAR);
    g_radio.stop = 0;
    g_radio.logEnabled = 0;
    g_radio.rest[0] = 0;
    g_radio.band[0] = 0;
    g_radio.reader = CreateThread(NULL, 0, readerThread, NULL, 0, NULL);
    Sleep(400);
    if (!g_radio.logEnabled) {
        radioSend("t");
        Sleep(500);
    }
    return 0;
}

static void closeSerial(void)
{
    EnterCriticalSection(&g_radio.lock);
    g_radio.stop = 1;
    HANDLE h = g_radio.h;
    g_radio.h = INVALID_HANDLE_VALUE;
    LeaveCriticalSection(&g_radio.lock);
    if (h && h != INVALID_HANDLE_VALUE) {
        CancelIo(h);
        CloseHandle(h);
    }
    if (g_radio.reader) {
        WaitForSingleObject(g_radio.reader, 500);
        CloseHandle(g_radio.reader);
        g_radio.reader = NULL;
    }
}

static const char *mapMode(const char *ham)
{
    if (!strcmp(ham, "USB") || !strcmp(ham, "PKTUSB") || !strcmp(ham, "DIGU") ||
        !strcmp(ham, "CW") || !strcmp(ham, "RTTY"))
        return "USB";
    if (!strcmp(ham, "LSB") || !strcmp(ham, "PKTLSB") || !strcmp(ham, "DIGL") ||
        !strcmp(ham, "CWR") || !strcmp(ham, "RTTYR"))
        return "LSB";
    if (!strcmp(ham, "AM") || !strcmp(ham, "AMS") || !strcmp(ham, "SAM") || !strcmp(ham, "DSB"))
        return "AM";
    if (!strcmp(ham, "FM") || !strcmp(ham, "WFM") || !strcmp(ham, "PKTFM"))
        return "FM";
    return NULL;
}

static int setMode(const char *ham)
{
    char upper[16];
    strncpy(upper, ham, sizeof(upper) - 1);
    upper[sizeof(upper) - 1] = 0;
    for (char *p = upper; *p; p++)
        *p = (char)toupper((unsigned char)*p);
    const char *want = mapMode(upper);
    if (!want)
        return 0;
    for (int i = 0; i < 6; i++) {
        EnterCriticalSection(&g_radio.lock);
        int match = strcmp(g_radio.mode, want) == 0;
        LeaveCriticalSection(&g_radio.lock);
        if (match)
            return 1;
        radioSend("M");
        Sleep(150);
    }
    EnterCriticalSection(&g_radio.lock);
    strncpy(g_radio.mode, want, sizeof(g_radio.mode) - 1);
    LeaveCriticalSection(&g_radio.lock);
    return 1;
}

static int splitWords(char *s, char **argv, int max)
{
    int n = 0;
    while (*s && n < max) {
        while (*s == ' ' || *s == '\t')
            s++;
        if (!*s)
            break;
        argv[n++] = s;
        while (*s && *s != ' ' && *s != '\t')
            s++;
        if (*s)
            *s++ = 0;
    }
    return n;
}

static int replyOk(char *out, size_t n)
{
    return sprintf(out, "RPRT %d\n", RIG_OK);
}

static int doSetFreq(char **args, int n, char *out, size_t outn)
{
    if (n < 1)
        return sprintf(out, "RPRT %d\n", RIG_EINVAL);
    char *end = NULL;
    double d = strtod(args[0], &end);
    if (end == args[0])
        return sprintf(out, "RPRT %d\n", RIG_EINVAL);
    long hz = (long)d;
    EnterCriticalSection(&g_radio.lock);
    g_radio.freqHz = hz;
    g_radio.wsjtxHz = hz;
    int open = g_radio.h != NULL && g_radio.h != INVALID_HANDLE_VALUE;
    LeaveCriticalSection(&g_radio.lock);
    if (open) {
        char cmd[32];
        sprintf(cmd, "F%ld", hz);
        radioSend(cmd);
    }
    postFreq(0, hz);
    return replyOk(out, outn);
}

static int doGetFreq(char *out, size_t)
{
    EnterCriticalSection(&g_radio.lock);
    long hz = g_radio.freqHz;
    LeaveCriticalSection(&g_radio.lock);
    return sprintf(out, "%ld\n", hz);
}

static int doSetMode(char **args, int n, char *out, size_t)
{
    if (n < 1)
        return sprintf(out, "RPRT %d\n", RIG_EINVAL);
    if (strcmp(args[0], "?") == 0)
        return sprintf(out, "USB LSB AM FM\n");
    if (n >= 2) {
        int pb = atoi(args[1]);
        if (pb > 0)
            g_passband = pb;
    }
    if (!mapMode(args[0]))
        return sprintf(out, "RPRT %d\n", RIG_EINVAL);
    EnterCriticalSection(&g_radio.lock);
    strncpy(g_radio.mode, mapMode(args[0]), sizeof(g_radio.mode) - 1);
    LeaveCriticalSection(&g_radio.lock);
    return replyOk(out, 64);
}

static int doGetMode(char *out, size_t)
{
    char mode[16];
    EnterCriticalSection(&g_radio.lock);
    strncpy(mode, g_radio.mode[0] ? g_radio.mode : "USB", sizeof(mode) - 1);
    mode[sizeof(mode) - 1] = 0;
    LeaveCriticalSection(&g_radio.lock);
    return sprintf(out, "%s\n%d\n", mode, g_passband);
}

static int doSetPtt(char **args, int n, char *out, size_t)
{
    if (n >= 1) {
        char *end = NULL;
        long v = strtol(args[0], &end, 10);
        if (end == args[0])
            return sprintf(out, "RPRT %d\n", RIG_EINVAL);
        g_ptt = v ? 1 : 0;
    }
    return replyOk(out, 32);
}

static int doSetSplit(char **args, int n, char *out, size_t)
{
    if (n >= 1) {
        char tok[16];
        strncpy(tok, args[0], sizeof(tok) - 1);
        tok[sizeof(tok) - 1] = 0;
        for (char *p = tok; *p; p++)
            *p = (char)toupper((unsigned char)*p);
        g_split = (strcmp(tok, "0") == 0 || strcmp(tok, "OFF") == 0) ? 0 : 1;
    }
    return replyOk(out, 32);
}

static int doGetLevel(char **args, int n, char *out, size_t)
{
    char name[32] = "";
    if (n >= 1) {
        strncpy(name, args[0], sizeof(name) - 1);
        for (char *p = name; *p; p++)
            *p = (char)toupper((unsigned char)*p);
    }
    EnterCriticalSection(&g_radio.lock);
    int rssi = g_radio.rssi;
    LeaveCriticalSection(&g_radio.lock);
    if (strcmp(name, "STRENGTH") == 0)
        return sprintf(out, "%d\n", rssi - 73);
    if (strcmp(name, "SQLSTAT") == 0 || strcmp(name, "RAWSTR") == 0)
        return sprintf(out, "%d\n", rssi);
    return sprintf(out, "0\n");
}

static int skipVfo(char **args, int n, const char *cmd)
{
    if (n > 0 && strcmp(cmd, "V") != 0) {
        const char *a = args[0];
        if (!strcmp(a, "VFOA") || !strcmp(a, "VFOB") || !strcmp(a, "currVFO") ||
            !strcmp(a, "VFO") || !strcmp(a, "Main") || !strcmp(a, "Sub") ||
            !strcmp(a, "TX") || !strcmp(a, "RX")) {
            memmove(args, args + 1, (size_t)(n - 1) * sizeof(char *));
            return n - 1;
        }
    }
    return n;
}

static int dispatchLong(const char *cmd, char **args, int n, char *out, size_t outn)
{
    if (!strcmp(cmd, "set_freq"))
        return doSetFreq(args, n, out, outn);
    if (!strcmp(cmd, "get_freq"))
        return doGetFreq(out, outn);
    if (!strcmp(cmd, "set_mode"))
        return doSetMode(args, n, out, outn);
    if (!strcmp(cmd, "get_mode"))
        return doGetMode(out, outn);
    if (!strcmp(cmd, "set_vfo") || !strcmp(cmd, "set_split_freq") || !strcmp(cmd, "set_rit") ||
        !strcmp(cmd, "set_xit") || !strcmp(cmd, "set_powerstat") || !strcmp(cmd, "set_vfo_opt") ||
        !strcmp(cmd, "set_level"))
        return replyOk(out, outn);
    if (!strcmp(cmd, "get_vfo"))
        return sprintf(out, "VFOA\n");
    if (!strcmp(cmd, "set_ptt"))
        return doSetPtt(args, n, out, outn);
    if (!strcmp(cmd, "get_ptt"))
        return sprintf(out, "%d\n", g_ptt);
    if (!strcmp(cmd, "set_split_vfo"))
        return doSetSplit(args, n, out, outn);
    if (!strcmp(cmd, "get_split_vfo"))
        return sprintf(out, "%d\nVFOA\n", g_split);
    if (!strcmp(cmd, "get_split_freq"))
        return doGetFreq(out, outn);
    if (!strcmp(cmd, "get_rit") || !strcmp(cmd, "get_xit"))
        return sprintf(out, "0\n");
    if (!strcmp(cmd, "get_powerstat") || !strcmp(cmd, "get_dcd"))
        return sprintf(out, "1\n");
    if (!strcmp(cmd, "dump_state") || !strcmp(cmd, "dump_caps"))
        return sprintf(out, "%s", DUMP_STATE);
    if (!strcmp(cmd, "chk_vfo"))
        return sprintf(out, "0\n");
    if (!strcmp(cmd, "get_info"))
        return sprintf(out, "ATS Mini\n");
    if (!strcmp(cmd, "get_level"))
        return doGetLevel(args, n, out, outn);
    return sprintf(out, "RPRT %d\n", RIG_ENAVAIL);
}

static int dispatchShort(const char *cmd, char **args, int n, char *out, size_t outn)
{
    n = skipVfo(args, n, cmd);
    if (!strcmp(cmd, "F"))
        return doSetFreq(args, n, out, outn);
    if (!strcmp(cmd, "f"))
        return doGetFreq(out, outn);
    if (!strcmp(cmd, "M"))
        return doSetMode(args, n, out, outn);
    if (!strcmp(cmd, "m"))
        return doGetMode(out, outn);
    if (!strcmp(cmd, "V") || !strcmp(cmd, "I") || !strcmp(cmd, "J") || !strcmp(cmd, "Z"))
        return replyOk(out, outn);
    if (!strcmp(cmd, "v"))
        return sprintf(out, "VFOA\n");
    if (!strcmp(cmd, "T"))
        return doSetPtt(args, n, out, outn);
    if (!strcmp(cmd, "t"))
        return sprintf(out, "%d\n", g_ptt);
    if (!strcmp(cmd, "S"))
        return doSetSplit(args, n, out, outn);
    if (!strcmp(cmd, "s"))
        return sprintf(out, "%d\nVFOA\n", g_split);
    if (!strcmp(cmd, "i"))
        return doGetFreq(out, outn);
    if (!strcmp(cmd, "j") || !strcmp(cmd, "z"))
        return sprintf(out, "0\n");
    if (!strcmp(cmd, "q") || !strcmp(cmd, "Q"))
        return 0;
    if (!strcmp(cmd, "_"))
        return sprintf(out, "ATS Mini\n");
    if (!strcmp(cmd, "dump_state"))
        return sprintf(out, "%s", DUMP_STATE);
    return sprintf(out, "RPRT %d\n", RIG_ENAVAIL);
}

static int handleLine(char *raw, char *out, size_t outn)
{
    while (*raw == ' ' || *raw == '\t' || *raw == '\r')
        raw++;
    size_t L = strlen(raw);
    while (L && (raw[L - 1] == '\r' || raw[L - 1] == ' '))
        raw[--L] = 0;
    if (!*raw)
        return 0;
    if (raw[0] == '+')
        raw++;
    char *args[12];
    if (raw[0] == '\\') {
        int n = splitWords(raw + 1, args, 12);
        if (n < 1)
            return sprintf(out, "RPRT %d\n", RIG_ENAVAIL);
        for (char *p = args[0]; *p; p++)
            *p = (char)tolower((unsigned char)*p);
        return dispatchLong(args[0], args + 1, n - 1, out, outn);
    }
    int n = splitWords(raw, args, 12);
    if (n < 1)
        return 0;
    return dispatchShort(args[0], args + 1, n - 1, out, outn);
}

static int sendAll(SOCKET s, const char *buf, int n)
{
    int off = 0;
    while (off < n) {
        int w = send(s, buf + off, n - off, 0);
        if (w <= 0)
            return -1;
        off += w;
    }
    return 0;
}

static DWORD WINAPI clientThread(LPVOID arg)
{
    SOCKET s = (SOCKET)(UINT_PTR)arg;
    int one = 1;
    setsockopt(s, IPPROTO_TCP, TCP_NODELAY, (const char *)&one, sizeof(one));
    DWORD timeout = 0;
    setsockopt(s, SOL_SOCKET, SO_RCVTIMEO, (const char *)&timeout, sizeof(timeout));
    char rest[2048];
    rest[0] = 0;
    while (g_run) {
        char chunk[1024];
        int n = recv(s, chunk, sizeof(chunk), 0);
        if (n <= 0)
            break;
        size_t have = strlen(rest);
        if (have + (size_t)n >= sizeof(rest))
            have = 0;
        memcpy(rest + have, chunk, (size_t)n);
        rest[have + (size_t)n] = 0;
        char *nl;
        while ((nl = strchr(rest, '\n')) != NULL) {
            *nl = 0;
            char line[512];
            strncpy(line, rest, sizeof(line) - 1);
            line[sizeof(line) - 1] = 0;
            memmove(rest, nl + 1, strlen(nl + 1) + 1);
            char reply[1024];
            int rn = handleLine(line, reply, sizeof(reply));
            if (rn > 0 && sendAll(s, reply, rn) != 0)
                goto done;
        }
    }
done:
    closesocket(s);
    return 0;
}

static DWORD WINAPI acceptThread(LPVOID)
{
    while (g_run) {
        fd_set rfds;
        FD_ZERO(&rfds);
        FD_SET(g_listen, &rfds);
        timeval tv;
        tv.tv_sec = 1;
        tv.tv_usec = 0;
        int ready = select(0, &rfds, NULL, NULL, &tv);
        if (!g_run)
            break;
        if (ready > 0 && FD_ISSET(g_listen, &rfds)) {
            SOCKET cs = accept(g_listen, NULL, NULL);
            if (cs == INVALID_SOCKET)
                continue;
            HANDLE th = CreateThread(NULL, 0, clientThread, (LPVOID)(UINT_PTR)cs, 0, NULL);
            if (th)
                CloseHandle(th);
        }
    }
    return 0;
}

static void snapshotRadio(char *band, char *mode, long *hz)
{
    EnterCriticalSection(&g_radio.lock);
    strncpy(band, g_radio.band, 15);
    band[15] = 0;
    strncpy(mode, g_radio.mode, 15);
    mode[15] = 0;
    *hz = g_radio.freqHz;
    LeaveCriticalSection(&g_radio.lock);
}

static void applyBandAndMode(void)
{
    char band[16], mode[16];
    long hz = 0;
    for (int i = 0; i < 40; i++) {
        snapshotRadio(band, mode, &hz);
        if (strcmp(band, "ALL") == 0)
            break;
        if (!g_radio.logEnabled)
            break;
        radioSend("B");
        Sleep(220);
    }
    for (int i = 0; i < 8; i++) {
        snapshotRadio(band, mode, &hz);
        if (strcmp(mode, "USB") == 0)
            break;
        if (!g_radio.logEnabled)
            break;
        radioSend("M");
        Sleep(200);
    }
    snapshotRadio(band, mode, &hz);
    postFreq(1, hz);
}

struct PortInfo {
    char name[32];
    char friendly[128];
    int score;
};

static PortInfo g_menuPorts[16];
static int g_menuPortCount = 0;

static int collectPorts(PortInfo *out, int maxn)
{
    int n = 0;
    HDEVINFO info = SetupDiGetClassDevs(&GUID_DEVINTERFACE_COMPORT, NULL, NULL, DIGCF_PRESENT | DIGCF_DEVICEINTERFACE);
    if (info == INVALID_HANDLE_VALUE)
        return 0;
    SP_DEVICE_INTERFACE_DATA iface;
    iface.cbSize = sizeof(iface);
    for (DWORD i = 0; n < maxn && SetupDiEnumDeviceInterfaces(info, NULL, &GUID_DEVINTERFACE_COMPORT, i, &iface); i++) {
        DWORD need = 0;
        SetupDiGetDeviceInterfaceDetail(info, &iface, NULL, 0, &need, NULL);
        if (need == 0)
            continue;
        SP_DEVICE_INTERFACE_DETAIL_DATA *detail = (SP_DEVICE_INTERFACE_DETAIL_DATA *)malloc(need);
        if (!detail)
            continue;
        detail->cbSize = sizeof(SP_DEVICE_INTERFACE_DETAIL_DATA);
        SP_DEVINFO_DATA dev;
        dev.cbSize = sizeof(dev);
        if (SetupDiGetDeviceInterfaceDetail(info, &iface, detail, need, NULL, &dev)) {
            HKEY key = SetupDiOpenDevRegKey(info, &dev, DICS_FLAG_GLOBAL, 0, DIREG_DEV, KEY_READ);
            char name[32] = "";
            if (key != INVALID_HANDLE_VALUE) {
                DWORD sz = sizeof(name);
                DWORD typ = 0;
                if (RegQueryValueExA(key, "PortName", NULL, &typ, (LPBYTE)name, &sz) != ERROR_SUCCESS)
                    name[0] = 0;
                RegCloseKey(key);
            }
            char friendly[128] = "";
            DWORD fz = sizeof(friendly);
            if (!SetupDiGetDeviceRegistryPropertyA(info, &dev, SPDRP_FRIENDLYNAME, NULL, (PBYTE)friendly, fz, NULL))
                friendly[0] = 0;
            if (name[0]) {
                strncpy(out[n].name, name, sizeof(out[n].name) - 1);
                out[n].name[sizeof(out[n].name) - 1] = 0;
                strncpy(out[n].friendly, friendly, sizeof(out[n].friendly) - 1);
                out[n].friendly[sizeof(out[n].friendly) - 1] = 0;
                int score = 1;
                char fold[128];
                strncpy(fold, friendly, sizeof(fold) - 1);
                fold[sizeof(fold) - 1] = 0;
                for (char *p = fold; *p; p++)
                    *p = (char)toupper((unsigned char)*p);
                if (strstr(fold, "USB") || strstr(fold, "JTAG") || strstr(fold, "SERIAL"))
                    score += 5;
                if (strstr(fold, "CP210") || strstr(fold, "CH340") || strstr(fold, "CH910") || strstr(fold, "ESP"))
                    score += 3;
                out[n].score = score;
                n++;
            }
        }
        free(detail);
    }
    SetupDiDestroyDeviceInfoList(info);
    return n;
}

static void setRunning(HWND hwnd, BOOL on, const char *status)
{
    (void)on;
    SetWindowTextA(GetDlgItem(hwnd, IDC_PORT), status);
}

static void stopListen(void)
{
    g_run = 0;
    g_listenHost[0] = 0;
    g_listenPort = 0;
    if (g_listen != INVALID_SOCKET) {
        closesocket(g_listen);
        g_listen = INVALID_SOCKET;
    }
    if (g_acceptThread) {
        WaitForSingleObject(g_acceptThread, 500);
        CloseHandle(g_acceptThread);
        g_acceptThread = NULL;
    }
}

static void stopBridge(HWND hwnd)
{
    (void)hwnd;
    stopListen();
    closeSerial();
}

static int ensureListen(HWND hwnd)
{
    if (g_listen != INVALID_SOCKET)
        return 1;
    g_listen = socket(AF_INET, SOCK_STREAM, 0);
    if (g_listen == INVALID_SOCKET) {
        addLog(hwnd, "socket() failed");
        return 0;
    }
    int yes = 1;
    setsockopt(g_listen, SOL_SOCKET, SO_REUSEADDR, (const char *)&yes, sizeof(yes));
    sockaddr_in addr;
    memset(&addr, 0, sizeof(addr));
    addr.sin_family = AF_INET;
    addr.sin_port = htons((unsigned short)g_tcp);
    if (inet_pton(AF_INET, g_host, &addr.sin_addr) != 1) {
        addLog(hwnd, "Bad listen address");
        closesocket(g_listen);
        g_listen = INVALID_SOCKET;
        return 0;
    }
    if (bind(g_listen, (sockaddr *)&addr, sizeof(addr)) != 0 || listen(g_listen, 8) != 0) {
        char line[128];
        sprintf(line, "Cannot listen on %s:%d", g_host, g_tcp);
        addLog(hwnd, line);
        closesocket(g_listen);
        g_listen = INVALID_SOCKET;
        return 0;
    }
    g_run = 1;
    strncpy(g_listenHost, g_host, sizeof(g_listenHost) - 1);
    g_listenPort = g_tcp;
    g_acceptThread = CreateThread(NULL, 0, acceptThread, NULL, 0, NULL);
    char line[128];
    sprintf(line, "Hamlib listening on %s:%d", g_host, g_tcp);
    addLog(hwnd, line);
    return 1;
}

static DWORD WINAPI bandThread(LPVOID)
{
    applyBandAndMode();
    return 0;
}

static int startOnPort(HWND hwnd, const char *port, const char *friendly)
{
    char line[180];
    sprintf(line, "Opening %s  %s", port, friendly);
    addLog(hwnd, line);
    if (openSerial(port, g_baud) != 0) {
        sprintf(line, "Cannot open %s", port);
        addLog(hwnd, line);
        closeSerial();
        return 0;
    }
    if (!ensureListen(hwnd)) {
        closeSerial();
        return 0;
    }
    HANDLE th = CreateThread(NULL, 0, bandThread, NULL, 0, NULL);
    if (th)
        CloseHandle(th);
    sprintf(line, "Connected  %s  @ %d  Hamlib still on %s:%d", port, g_baud, g_host, g_tcp);
    setRunning(hwnd, TRUE, line);
    char hint[128];
    sprintf(hint, "WSJT-X: Hamlib NET rigctl  %s:%d  PTT VOX  Mode USB", g_host, g_tcp);
    SetWindowTextA(GetDlgItem(hwnd, IDC_HINT), hint);
    return 1;
}

static void tryAutoStart(HWND hwnd)
{
    if (g_radio.h != NULL && g_radio.h != INVALID_HANDLE_VALUE)
        return;
    PortInfo ports[16];
    int n = collectPorts(ports, 16);
    if (g_portOverride[0]) {
        const char *friendly = g_portOverride;
        for (int i = 0; i < n; i++) {
            if (strcmp(ports[i].name, g_portOverride) == 0) {
                friendly = ports[i].friendly;
                break;
            }
        }
        if (!startOnPort(hwnd, g_portOverride, friendly))
            setRunning(hwnd, FALSE, "Saved COM port is not available");
        return;
    }
    if (n == 0) {
        setRunning(hwnd, FALSE, "Waiting for a COM port");
        return;
    }
    int best = 0;
    for (int i = 1; i < n; i++)
        if (ports[i].score > ports[best].score)
            best = i;
    for (int pass = 0; pass < n; pass++) {
        int i = (best + pass) % n;
        if (startOnPort(hwnd, ports[i].name, ports[i].friendly))
            return;
    }
    setRunning(hwnd, FALSE, "No usable serial port");
}

static void restartBridge(HWND hwnd)
{
    addLog(hwnd, "Menu restart: radio only, Hamlib socket kept");
    closeSerial();
    tryAutoStart(hwnd);
}

static void rebindBridge(HWND hwnd)
{
    addLog(hwnd, "Hamlib address changed - MSHV must reconnect");
    closeSerial();
    stopListen();
    tryAutoStart(hwnd);
}

static void settingsPath(char *path, size_t n)
{
    char appdata[MAX_PATH];
    DWORD got = GetEnvironmentVariableA("APPDATA", appdata, MAX_PATH);
    if (!got || got >= MAX_PATH) {
        strncpy(path, "atsmini-bridge.ini", n - 1);
        path[n - 1] = 0;
        return;
    }
    snprintf(path, n, "%s\\ATSMiniBridge", appdata);
    CreateDirectoryA(path, NULL);
    snprintf(path, n, "%s\\ATSMiniBridge\\settings.ini", appdata);
}

static void loadSettings(void)
{
    char path[MAX_PATH];
    settingsPath(path, sizeof(path));
    FILE *f = fopen(path, "r");
    if (!f)
        return;
    char line[160];
    while (fgets(line, sizeof(line), f)) {
        char *eq = strchr(line, '=');
        if (!eq)
            continue;
        *eq = 0;
        char *val = eq + 1;
        char *e = val + strlen(val);
        while (e > val && (e[-1] == '\n' || e[-1] == '\r' || e[-1] == ' '))
            *--e = 0;
        if (strcmp(line, "port") == 0)
            strncpy(g_portOverride, val, sizeof(g_portOverride) - 1);
        else if (strcmp(line, "host") == 0 && val[0])
            strncpy(g_host, val, sizeof(g_host) - 1);
        else if (strcmp(line, "tcp") == 0)
            g_tcp = atoi(val);
        else if (strcmp(line, "baud") == 0)
            g_baud = atoi(val);
        else if (strcmp(line, "theme") == 0 && val[0])
            strncpy(g_theme, val, sizeof(g_theme) - 1);
    }
    fclose(f);
    if (g_tcp <= 0 || g_tcp > 65535)
        g_tcp = 4532;
    if (g_baud <= 0)
        g_baud = 115200;
}

static void saveSettings(HWND hwnd)
{
    char path[MAX_PATH];
    settingsPath(path, sizeof(path));
    FILE *f = fopen(path, "w");
    if (!f) {
        addLog(hwnd, "Could not save settings");
        return;
    }
    fprintf(f, "port=%s\nhost=%s\ntcp=%d\nbaud=%d\ntheme=%s\n", g_portOverride, g_host, g_tcp, g_baud, g_theme);
    fclose(f);
    char line[200];
    sprintf(line, "Saved %s", path);
    addLog(hwnd, line);
}

struct Prompt {
    const char *title;
    const char *label;
    char *buf;
    int buflen;
    int ok;
};

static LRESULT CALLBACK promptProc(HWND hwnd, UINT msg, WPARAM wp, LPARAM lp)
{
    Prompt *p = (Prompt *)GetWindowLongPtr(hwnd, GWLP_USERDATA);
    switch (msg) {
    case WM_CREATE: {
        p = (Prompt *)((CREATESTRUCT *)lp)->lpCreateParams;
        SetWindowLongPtr(hwnd, GWLP_USERDATA, (LONG_PTR)p);
        CreateWindowA("STATIC", p->label, WS_CHILD | WS_VISIBLE, 12, 12, 280, 18, hwnd, (HMENU)100, NULL, NULL);
        CreateWindowA("EDIT", p->buf, WS_CHILD | WS_VISIBLE | WS_BORDER | ES_AUTOHSCROLL, 12, 34, 280, 22, hwnd, (HMENU)101, NULL, NULL);
        CreateWindowA("BUTTON", "OK", WS_CHILD | WS_VISIBLE | BS_DEFPUSHBUTTON, 126, 68, 76, 24, hwnd, (HMENU)IDOK, NULL, NULL);
        CreateWindowA("BUTTON", "Cancel", WS_CHILD | WS_VISIBLE, 210, 68, 76, 24, hwnd, (HMENU)IDCANCEL, NULL, NULL);
        HFONT font = (HFONT)GetStockObject(DEFAULT_GUI_FONT);
        EnumChildWindows(hwnd, [](HWND child, LPARAM f) -> BOOL {
            SendMessage(child, WM_SETFONT, (WPARAM)f, TRUE);
            return TRUE;
        }, (LPARAM)font);
        return 0;
    }
    case WM_COMMAND:
        if (LOWORD(wp) == IDOK && p) {
            GetWindowTextA(GetDlgItem(hwnd, 101), p->buf, p->buflen);
            p->ok = 1;
            DestroyWindow(hwnd);
        } else if (LOWORD(wp) == IDCANCEL) {
            DestroyWindow(hwnd);
        }
        return 0;
    case WM_CTLCOLORSTATIC: {
        HDC dc = (HDC)wp;
        SetBkColor(dc, g_dark ? RGB(32, 32, 32) : GetSysColor(COLOR_WINDOW));
        SetTextColor(dc, g_dark ? RGB(230, 230, 230) : GetSysColor(COLOR_WINDOWTEXT));
        return (LRESULT)(g_bgBrush ? g_bgBrush : GetSysColorBrush(COLOR_WINDOW));
    }
    case WM_CTLCOLOREDIT: {
        HDC dc = (HDC)wp;
        SetBkColor(dc, g_dark ? RGB(43, 43, 43) : GetSysColor(COLOR_WINDOW));
        SetTextColor(dc, g_dark ? RGB(230, 230, 230) : GetSysColor(COLOR_WINDOWTEXT));
        return (LRESULT)(g_listBrush ? g_listBrush : GetSysColorBrush(COLOR_WINDOW));
    }
    case WM_CLOSE:
        DestroyWindow(hwnd);
        return 0;
    }
    return DefWindowProc(hwnd, msg, wp, lp);
}

static int promptText(HWND owner, const char *title, const char *label, char *buf, int buflen)
{
    static int registered = 0;
    if (!registered) {
        WNDCLASSA wc;
        memset(&wc, 0, sizeof(wc));
        wc.lpfnWndProc = promptProc;
        wc.hInstance = GetModuleHandle(NULL);
        wc.hCursor = LoadCursor(NULL, IDC_ARROW);
        wc.hbrBackground = (HBRUSH)(COLOR_WINDOW + 1);
        wc.lpszClassName = "AtsPrompt";
        RegisterClassA(&wc);
        registered = 1;
    }
    Prompt p;
    p.title = title;
    p.label = label;
    p.buf = buf;
    p.buflen = buflen;
    p.ok = 0;
    EnableWindow(owner, FALSE);
    HWND dlg = CreateWindowExA(WS_EX_DLGMODALFRAME, "AtsPrompt", "ATS Mini",
                               WS_POPUP | WS_CAPTION | WS_SYSMENU,
                               CW_USEDEFAULT, CW_USEDEFAULT, 320, 140, owner, NULL, GetModuleHandle(NULL), &p);
    wchar_t wtitle[80];
    MultiByteToWideChar(CP_ACP, 0, title, -1, wtitle, 80);
    SetWindowTextW(dlg, wtitle);
    applyTheme(dlg);
    ShowWindow(dlg, SW_SHOW);
    MSG msg;
    while (IsWindow(dlg) && GetMessage(&msg, NULL, 0, 0)) {
        if (!IsDialogMessage(dlg, &msg)) {
            TranslateMessage(&msg);
            DispatchMessage(&msg);
        }
    }
    EnableWindow(owner, TRUE);
    SetForegroundWindow(owner);
    return p.ok;
}

static int systemIsDark(void)
{
    DWORD light = 1;
    DWORD sz = sizeof(light);
    if (RegGetValueW(HKEY_CURRENT_USER,
                     L"Software\\Microsoft\\Windows\\CurrentVersion\\Themes\\Personalize",
                     L"AppsUseLightTheme", RRF_RT_REG_DWORD, NULL, &light, &sz) != ERROR_SUCCESS)
        return 0;
    return light == 0;
}

static int themeIsDark(void)
{
    if (strcmp(g_theme, "dark") == 0)
        return 1;
    if (strcmp(g_theme, "light") == 0)
        return 0;
    return systemIsDark();
}

static void applyTheme(HWND hwnd)
{
    g_dark = themeIsDark();
    HMODULE ux = LoadLibraryW(L"uxtheme.dll");
    if (ux) {
        typedef int(WINAPI *SetPreferredAppModeFn)(int);
        typedef void(WINAPI *FlushFn)(void);
        SetPreferredAppModeFn setMode = (SetPreferredAppModeFn)GetProcAddress(ux, MAKEINTRESOURCEA(135));
        FlushFn flush = (FlushFn)GetProcAddress(ux, MAKEINTRESOURCEA(136));
        FlushFn refresh = (FlushFn)GetProcAddress(ux, MAKEINTRESOURCEA(104));
        if (setMode)
            setMode(g_dark ? 2 : 3);
        if (refresh)
            refresh();
        if (flush)
            flush();
    }
    BOOL dark = g_dark ? TRUE : FALSE;
    DwmSetWindowAttribute(hwnd, 20, &dark, sizeof(dark));
    if (g_bgBrush)
        DeleteObject(g_bgBrush);
    if (g_listBrush)
        DeleteObject(g_listBrush);
    g_bgBrush = CreateSolidBrush(g_dark ? RGB(32, 32, 32) : GetSysColor(COLOR_WINDOW));
    g_listBrush = CreateSolidBrush(g_dark ? RGB(43, 43, 43) : GetSysColor(COLOR_WINDOW));
    SetClassLongPtr(hwnd, GCLP_HBRBACKGROUND, (LONG_PTR)g_bgBrush);
    InvalidateRect(hwnd, NULL, TRUE);
    EnumChildWindows(hwnd, [](HWND child, LPARAM) -> BOOL {
        InvalidateRect(child, NULL, TRUE);
        return TRUE;
    }, 0);
}

static void rebuildMenu(HWND hwnd)
{
    HMENU bar = CreateMenu();
    HMENU settings = CreatePopupMenu();
    HMENU com = CreatePopupMenu();
    AppendMenuW(com, MF_STRING | (g_portOverride[0] ? 0 : MF_CHECKED), IDM_COM_AUTO, L"Auto-detect");
    g_menuPortCount = collectPorts(g_menuPorts, 16);
    for (int i = 0; i < g_menuPortCount; i++) {
        wchar_t label[180];
        wchar_t name[32];
        wchar_t friendly[128];
        MultiByteToWideChar(CP_ACP, 0, g_menuPorts[i].name, -1, name, 32);
        MultiByteToWideChar(CP_ACP, 0, g_menuPorts[i].friendly, -1, friendly, 128);
        swprintf(label, 180, L"%s  %s", name, friendly);
        UINT flags = MF_STRING;
        if (strcmp(g_portOverride, g_menuPorts[i].name) == 0)
            flags |= MF_CHECKED;
        AppendMenuW(com, flags, IDM_COM_BASE + i, label);
    }
    AppendMenuW(settings, MF_POPUP, (UINT_PTR)com, L"COM port");
    wchar_t ipLabel[80];
    wchar_t host[64];
    MultiByteToWideChar(CP_ACP, 0, g_host, -1, host, 64);
    swprintf(ipLabel, 80, L"Listen address...  (%s)", host);
    AppendMenuW(settings, MF_STRING, IDM_SET_IP, ipLabel);
    wchar_t portLabel[64];
    swprintf(portLabel, 64, L"TCP port...  (%d)", g_tcp);
    AppendMenuW(settings, MF_STRING, IDM_SET_PORT, portLabel);
    AppendMenuW(settings, MF_SEPARATOR, 0, NULL);
    AppendMenuW(settings, MF_STRING | (strcmp(g_theme, "system") == 0 ? MF_CHECKED : 0), IDM_THEME_SYSTEM, L"Use system theme");
    AppendMenuW(settings, MF_STRING | (strcmp(g_theme, "light") == 0 ? MF_CHECKED : 0), IDM_THEME_LIGHT, L"Light mode");
    AppendMenuW(settings, MF_STRING | (strcmp(g_theme, "dark") == 0 ? MF_CHECKED : 0), IDM_THEME_DARK, L"Dark mode");
    AppendMenuW(settings, MF_SEPARATOR, 0, NULL);
    AppendMenuW(settings, MF_STRING, IDM_RESTART, L"Restart");
    AppendMenuW(bar, MF_POPUP, (UINT_PTR)settings, L"Settings");
    HMENU old = GetMenu(hwnd);
    SetMenu(hwnd, bar);
    if (old)
        DestroyMenu(old);
    DrawMenuBar(hwnd);
}

static void formatHz(char *buf, size_t n, long hz)
{
    if (hz >= 1000000)
        sprintf(buf, "%.4f MHz", hz / 1000000.0);
    else
        sprintf(buf, "%.1f kHz", hz / 1000.0);
    (void)n;
}

static LRESULT CALLBACK wndProc(HWND hwnd, UINT msg, WPARAM wp, LPARAM lp)
{
    switch (msg) {
    case WM_CREATE: {
        HFONT font = (HFONT)GetStockObject(DEFAULT_GUI_FONT);
        CreateWindowA("STATIC", "Looking for ATS Mini", WS_CHILD | WS_VISIBLE, 12, 10, 460, 18, hwnd, (HMENU)IDC_PORT, NULL, NULL);
        CreateWindowA("LISTBOX", "", WS_CHILD | WS_VISIBLE | WS_BORDER | WS_VSCROLL | LBS_NOINTEGRALHEIGHT,
                      12, 34, 456, 150, hwnd, (HMENU)IDC_LOG, NULL, NULL);
        CreateWindowA("STATIC", "WSJT-X: Hamlib NET rigctl  127.0.0.1:4532  PTT VOX  Mode USB",
                      WS_CHILD | WS_VISIBLE, 12, 192, 456, 18, hwnd, (HMENU)IDC_HINT, NULL, NULL);
        EnumChildWindows(hwnd, [](HWND child, LPARAM f) -> BOOL {
            SendMessage(child, WM_SETFONT, (WPARAM)f, TRUE);
            return TRUE;
        }, (LPARAM)font);
        loadSettings();
        applyTheme(hwnd);
        rebuildMenu(hwnd);
        addLog(hwnd, g_portOverride[0] ? "Using saved COM port" : "Auto-detect COM port");
        PostMessage(hwnd, WM_APP_AUTOSTART, 0, 0);
        SetTimer(hwnd, 1, 3000, NULL);
        return 0;
    }
    case WM_COMMAND:
        if (LOWORD(wp) == IDM_COM_AUTO) {
            g_portOverride[0] = 0;
            addLog(hwnd, "COM port set to auto-detect");
            saveSettings(hwnd);
            rebuildMenu(hwnd);
            restartBridge(hwnd);
        } else if (LOWORD(wp) >= IDM_COM_BASE && LOWORD(wp) < IDM_COM_BASE + g_menuPortCount) {
            int i = LOWORD(wp) - IDM_COM_BASE;
            strncpy(g_portOverride, g_menuPorts[i].name, sizeof(g_portOverride) - 1);
            g_portOverride[sizeof(g_portOverride) - 1] = 0;
            char line[80];
            sprintf(line, "COM port set to %s", g_portOverride);
            addLog(hwnd, line);
            saveSettings(hwnd);
            rebuildMenu(hwnd);
            restartBridge(hwnd);
        } else if (LOWORD(wp) == IDM_SET_IP) {
            char buf[64];
            strncpy(buf, g_host, sizeof(buf) - 1);
            buf[sizeof(buf) - 1] = 0;
            if (promptText(hwnd, "Listen address", "IP address", buf, sizeof(buf)) && buf[0]) {
                strncpy(g_host, buf, sizeof(g_host) - 1);
                g_host[sizeof(g_host) - 1] = 0;
                saveSettings(hwnd);
                rebuildMenu(hwnd);
                rebindBridge(hwnd);
            }
        } else if (LOWORD(wp) == IDM_SET_PORT) {
            char buf[16];
            sprintf(buf, "%d", g_tcp);
            if (promptText(hwnd, "TCP port", "Hamlib port", buf, sizeof(buf))) {
                int tcp = atoi(buf);
                if (tcp > 0 && tcp <= 65535) {
                    g_tcp = tcp;
                    saveSettings(hwnd);
                    rebuildMenu(hwnd);
                    rebindBridge(hwnd);
                } else {
                    addLog(hwnd, "TCP port must be 1 to 65535");
                }
            }
        } else if (LOWORD(wp) == IDM_THEME_SYSTEM || LOWORD(wp) == IDM_THEME_LIGHT || LOWORD(wp) == IDM_THEME_DARK) {
            if (LOWORD(wp) == IDM_THEME_LIGHT)
                strcpy(g_theme, "light");
            else if (LOWORD(wp) == IDM_THEME_DARK)
                strcpy(g_theme, "dark");
            else
                strcpy(g_theme, "system");
            applyTheme(hwnd);
            saveSettings(hwnd);
            rebuildMenu(hwnd);
            addLog(hwnd, g_dark ? "Saved dark mode" : "Saved light mode");
        } else if (LOWORD(wp) == IDM_RESTART) {
            restartBridge(hwnd);
        }
        return 0;
    case WM_SETTINGCHANGE:
        if (strcmp(g_theme, "system") == 0)
            applyTheme(hwnd);
        return 0;
    case WM_CTLCOLORSTATIC: {
        HDC dc = (HDC)wp;
        SetBkColor(dc, g_dark ? RGB(32, 32, 32) : GetSysColor(COLOR_WINDOW));
        SetTextColor(dc, g_dark ? RGB(230, 230, 230) : GetSysColor(COLOR_WINDOWTEXT));
        return (LRESULT)g_bgBrush;
    }
    case WM_CTLCOLORLISTBOX: {
        HDC dc = (HDC)wp;
        SetBkColor(dc, g_dark ? RGB(43, 43, 43) : GetSysColor(COLOR_WINDOW));
        SetTextColor(dc, g_dark ? RGB(230, 230, 230) : GetSysColor(COLOR_WINDOWTEXT));
        return (LRESULT)g_listBrush;
    }
    case WM_TIMER:
        if (wp == 1 && (g_radio.h == NULL || g_radio.h == INVALID_HANDLE_VALUE))
            tryAutoStart(hwnd);
        return 0;
    case WM_APP_AUTOSTART:
        tryAutoStart(hwnd);
        return 0;
    case WM_APP_STATUS:
        addLog(hwnd, (char *)lp);
        free((void *)lp);
        return 0;
    case WM_APP_FREQ: {
        char text[128], hzs[32], band[16], mode[16];
        long live = 0;
        snapshotRadio(band, mode, &live);
        formatHz(hzs, sizeof(hzs), wp == 0 ? (long)lp : live);
        if (wp == 0)
            sprintf(text, "WSJT-X set %s", hzs);
        else
            sprintf(text, "Radio %s  %s  %s", hzs, mode[0] ? mode : "-", band[0] ? band : "-");
        addLog(hwnd, text);
        return 0;
    }
    case WM_CLOSE:
        KillTimer(hwnd, 1);
        stopBridge(hwnd);
        DestroyWindow(hwnd);
        return 0;
    case WM_DESTROY:
        PostQuitMessage(0);
        return 0;
    }
    return DefWindowProc(hwnd, msg, wp, lp);
}

int WINAPI WinMain(HINSTANCE inst, HINSTANCE, LPSTR, int show)
{
    InitCommonControls();
    WSADATA wsa;
    WSAStartup(MAKEWORD(2, 2), &wsa);
    InitializeCriticalSection(&g_radio.lock);

    g_radio.h = INVALID_HANDLE_VALUE;
    g_radio.freqHz = 14074000;
    strcpy(g_radio.mode, "USB");
    g_radio.band[0] = 0;

    WNDCLASSW wc;
    memset(&wc, 0, sizeof(wc));
    wc.lpfnWndProc = wndProc;
    wc.hInstance = inst;
    wc.hCursor = LoadCursor(NULL, IDC_ARROW);
    wc.hbrBackground = (HBRUSH)(COLOR_WINDOW + 1);
    wc.hIcon = LoadIcon(inst, MAKEINTRESOURCE(1));
    wc.lpszClassName = L"AtsMiniBridge";
    RegisterClassW(&wc);
    g_hwnd = CreateWindowW(L"AtsMiniBridge", L"ATS Mini WSJT-X Proxy 1 M Benton",
                           WS_OVERLAPPED | WS_CAPTION | WS_SYSMENU | WS_MINIMIZEBOX,
                           CW_USEDEFAULT, CW_USEDEFAULT, 496, 300, NULL, NULL, inst, NULL);
    HICON icon = (HICON)LoadImage(inst, MAKEINTRESOURCE(1), IMAGE_ICON, 0, 0, LR_DEFAULTSIZE);
    SendMessage(g_hwnd, WM_SETICON, ICON_BIG, (LPARAM)icon);
    SendMessage(g_hwnd, WM_SETICON, ICON_SMALL, (LPARAM)icon);
    SetWindowTextW(g_hwnd, L"ATS Mini WSJT-X Proxy 1 M Benton");
    ShowWindow(g_hwnd, show);
    MSG msg;
    while (GetMessage(&msg, NULL, 0, 0)) {
        TranslateMessage(&msg);
        DispatchMessage(&msg);
    }
    WSACleanup();
    DeleteCriticalSection(&g_radio.lock);
    return 0;
}
