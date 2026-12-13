#define _CRT_SECURE_NO_WARNINGS
#include <windows.h>
#include <mmsystem.h>
#include <commctrl.h>
#include <shellapi.h>
#include <atomic>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <string>
#include <vector>
#include "resource.h"

#pragma comment(lib, "comctl32.lib")
#pragma comment(lib, "winmm.lib")
#pragma comment(linker, "\"/manifestdependency:type='win32' name='Microsoft.Windows.Common-Controls' version='6.0.0.0' processorArchitecture='*' publicKeyToken='6595b64144ccf1df' language='*'\"")

#ifndef CREATE_WAITABLE_TIMER_HIGH_RESOLUTION
#define CREATE_WAITABLE_TIMER_HIGH_RESOLUTION 0x00000002
#endif

enum {
    ID_TAB = 100,
    ID_BTN_GRAVAR, ID_BTN_REPETIR, ID_BTN_LIMPAR,
    ID_LBL_STATUS, ID_LBL_AMOSTRAS, ID_LBL_DICA,
    ID_EDT_INTERVALO, ID_EDT_REPETICOES,
    ID_CHK_CLIQUES, ID_CHK_TECLADO, ID_CHK_TOPO, ID_CHK_RELATIVO,
    ID_LST_MACROS, ID_BTN_CARREGAR, ID_BTN_EXCLUIR, ID_BTN_PASTA,
    ID_EDT_NOME, ID_BTN_SALVAR, ID_LBL_MSG,
    ID_CMB_VEL, ID_LBL_VEL,
    ID_LBL_AC_STATUS, ID_LST_PONTOS, ID_BTN_DEFINIR, ID_BTN_REMOVER, ID_BTN_LIMPAR_PONTOS,
    ID_EDT_AC_INTERVALO, ID_CMB_AC_VEL, ID_BTN_AC_INICIAR, ID_LBL_AC_MSG,
    ID_CMB_PONTOS, ID_BTN_PTS_SALVAR, ID_BTN_PTS_CARREGAR, ID_BTN_PTS_EXCLUIR
};

const UINT WM_ATUALIZAR = WM_APP + 1;
const int NUM_PAGINAS = 5;
const UINT_PTR ID_TIMER_PONTO = 1;

const UINT INTERVALO_MIN_MS = 5;
const UINT INTERVALO_MAX_MS = 1000;
const UINT REPETICOES_MAX = 1000000;
const int MAX_ITENS_ARQUIVO = 20000000;
const UINT AC_INTERVALO_MIN_MS = 1;
const UINT AC_INTERVALO_MAX_MS = 60000;
const size_t MAX_PONTOS = 200;

const int NUM_VELOCIDADES = 13;
const int VEL_PADRAO = 3;
const int VELOCIDADES[NUM_VELOCIDADES] = { 25, 50, 75, 100, 200, 300, 400, 500, 600, 700, 800, 900, 1000 };
const wchar_t* ROTULOS_VEL[NUM_VELOCIDADES] = {
    L"0,25x", L"0,5x", L"0,75x", L"1x", L"2x", L"3x", L"4x", L"5x", L"6x", L"7x", L"8x", L"9x", L"10x"
};

struct Amostra {
    int x, y;
    int dx, dy;
    bool esquerdo, direito;
};

struct EventoTecla {
    int indice;
    int vk;
    int scan;
    bool ext;
    bool pressionada;
};

struct TeclaMantida {
    bool ativa;
    int scan;
    bool ext;
};

std::vector<Amostra> gravacao;
std::vector<EventoTecla> eventosTeclas;
std::vector<POINT> pontos;
CRITICAL_SECTION cs;

std::atomic<bool> gravando(false);
std::atomic<bool> repetindo(false);
std::atomic<bool> autoclicando(false);
std::atomic<int> g_intervalo(10);
std::atomic<int> g_repeticoes(0);
std::atomic<int> g_velMacro(100);
std::atomic<int> g_acIntervalo(100);
std::atomic<int> g_velClick(100);
std::atomic<bool> g_cliques(true);
std::atomic<bool> g_teclado(true);
std::atomic<bool> g_relativo(false);
std::atomic<int> g_rawDx(0);
std::atomic<int> g_rawDy(0);
int g_intervaloGravado = 10;

bool g_contando = false;
int g_contagem = 0;

HANDLE hGravar = NULL;
HANDLE hRepetir = NULL;
HANDLE hAuto = NULL;
HANDLE g_evParar = NULL;

HWND g_hwnd = NULL;
HWND g_tab = NULL;
std::vector<HWND> paginas[NUM_PAGINAS];
HFONT g_fonte = NULL;
HFONT g_fonteStatus = NULL;

struct Relogio {
    HANDLE timer;
    LONGLONG freq;
    LONGLONG proximo;

    Relogio() : timer(NULL), freq(1), proximo(0) {
        LARGE_INTEGER f, t;
        QueryPerformanceFrequency(&f);
        QueryPerformanceCounter(&t);
        freq = f.QuadPart;
        proximo = t.QuadPart;
        timer = CreateWaitableTimerExW(NULL, NULL, CREATE_WAITABLE_TIMER_HIGH_RESOLUTION, TIMER_ALL_ACCESS);
        if (!timer) timer = CreateWaitableTimerExW(NULL, NULL, 0, TIMER_ALL_ACCESS);
    }
    ~Relogio() {
        if (timer) CloseHandle(timer);
    }
    Relogio(const Relogio&) = delete;
    Relogio& operator=(const Relogio&) = delete;

    bool aguardarUs(LONGLONG us) {
        LONGLONG passo = freq * us / 1000000LL;
        proximo += passo;

        for (;;) {
            LARGE_INTEGER agora;
            QueryPerformanceCounter(&agora);
            LONGLONG falta = proximo - agora.QuadPart;

            if (falta <= 0) {
                if (-falta > passo * 4 + freq / 50) proximo = agora.QuadPart;
                return true;
            }

            if (falta > freq / 5000) {
                if (timer) {
                    LARGE_INTEGER due;
                    due.QuadPart = -(falta * 10000000LL / freq);
                    SetWaitableTimer(timer, &due, 0, NULL, NULL, FALSE);
                    HANDLE hs[2] = { timer, g_evParar };
                    if (WaitForMultipleObjects(2, hs, FALSE, INFINITE) == WAIT_OBJECT_0 + 1)
                        return false;
                }
                else {
                    DWORD espera = (DWORD)(falta * 1000 / freq);
                    if (espera < 1) espera = 1;
                    if (WaitForSingleObject(g_evParar, espera) == WAIT_OBJECT_0)
                        return false;
                }
            }
            else {
                YieldProcessor();
            }
        }
    }
};

void enviarBotao(DWORD flag) {
    INPUT in = {};
    in.type = INPUT_MOUSE;
    in.mi.dwFlags = flag;
    SendInput(1, &in, sizeof(INPUT));
}

void moverAbsoluto(int x, int y) {
    int vx = GetSystemMetrics(SM_XVIRTUALSCREEN);
    int vy = GetSystemMetrics(SM_YVIRTUALSCREEN);
    int vw = GetSystemMetrics(SM_CXVIRTUALSCREEN);
    int vh = GetSystemMetrics(SM_CYVIRTUALSCREEN);
    if (vw < 2) vw = 2;
    if (vh < 2) vh = 2;

    INPUT in = {};
    in.type = INPUT_MOUSE;
    in.mi.dx = (LONG)(((long long)(x - vx) * 65535) / (vw - 1));
    in.mi.dy = (LONG)(((long long)(y - vy) * 65535) / (vh - 1));
    in.mi.dwFlags = MOUSEEVENTF_MOVE | MOUSEEVENTF_ABSOLUTE | MOUSEEVENTF_VIRTUALDESK;
    SendInput(1, &in, sizeof(INPUT));
}

void moverRelativo(int dx, int dy) {
    INPUT in = {};
    in.type = INPUT_MOUSE;
    in.mi.dx = dx;
    in.mi.dy = dy;
    in.mi.dwFlags = MOUSEEVENTF_MOVE;
    SendInput(1, &in, sizeof(INPUT));
}

void atualizarCliques(bool esq, bool dir, bool& esqAnt, bool& dirAnt) {
    if (esq != esqAnt) {
        enviarBotao(esq ? MOUSEEVENTF_LEFTDOWN : MOUSEEVENTF_LEFTUP);
        esqAnt = esq;
    }
    if (dir != dirAnt) {
        enviarBotao(dir ? MOUSEEVENTF_RIGHTDOWN : MOUSEEVENTF_RIGHTUP);
        dirAnt = dir;
    }
}

HKL layoutDaJanelaAtiva() {
    HWND fg = GetForegroundWindow();
    DWORD tid = fg ? GetWindowThreadProcessId(fg, NULL) : 0;
    HKL h = GetKeyboardLayout(tid);
    return h ? h : GetKeyboardLayout(0);
}

void vkParaScan(int vk, HKL hkl, int& scan, bool& ext) {
    UINT s = MapVirtualKeyExW((UINT)vk, MAPVK_VK_TO_VSC_EX, hkl);
    if (s != 0 && (s & 0xFF00) != 0xE100) {
        scan = (int)(s & 0xFF);
        ext = ((s & 0xFF00) == 0xE000);
    }
    else {
        scan = 0;
        ext = false;
    }
}

void enviarTecla(int vk, int scan, bool ext, bool pressionada) {
    INPUT in = {};
    in.type = INPUT_KEYBOARD;
    if (scan != 0) {
        in.ki.wScan = (WORD)scan;
        in.ki.dwFlags = KEYEVENTF_SCANCODE;
        if (ext) in.ki.dwFlags |= KEYEVENTF_EXTENDEDKEY;
    }
    else {
        in.ki.wVk = (WORD)vk;
    }
    if (!pressionada) in.ki.dwFlags |= KEYEVENTF_KEYUP;
    SendInput(1, &in, sizeof(INPUT));
}

void soltarTeclas(TeclaMantida(&mantidas)[256]) {
    for (int vk = 0; vk < 256; vk++) {
        if (mantidas[vk].ativa) {
            enviarTecla(vk, mantidas[vk].scan, mantidas[vk].ext, false);
            mantidas[vk].ativa = false;
        }
    }
}

bool teclaIgnorada(int vk) {
    switch (vk) {
    case VK_SHIFT:
    case VK_CONTROL:
    case VK_MENU:
    case VK_LWIN:
    case VK_RWIN:
    case VK_SLEEP:
    case VK_F6:
    case VK_F7:
    case VK_F8:
    case VK_F9:
    case VK_PROCESSKEY:
    case VK_PACKET:
        return true;
    }
    return false;
}

void esperar(HANDLE& h) {
    if (h) {
        WaitForSingleObject(h, INFINITE);
        CloseHandle(h);
        h = NULL;
    }
}

void setStatus(const std::wstring& texto) {
    SetDlgItemTextW(g_hwnd, ID_LBL_STATUS, texto.c_str());
}

void setStatusAc(const std::wstring& texto) {
    SetDlgItemTextW(g_hwnd, ID_LBL_AC_STATUS, texto.c_str());
}

void setAmostras(const std::wstring& texto) {
    SetDlgItemTextW(g_hwnd, ID_LBL_AMOSTRAS, texto.c_str());
}

void mensagem(const std::wstring& texto) {
    SetDlgItemTextW(g_hwnd, ID_LBL_MSG, texto.c_str());
}

void mensagemAc(const std::wstring& texto) {
    SetDlgItemTextW(g_hwnd, ID_LBL_AC_MSG, texto.c_str());
}

size_t tamanhoGravacao() {
    EnterCriticalSection(&cs);
    size_t n = gravacao.size();
    LeaveCriticalSection(&cs);
    return n;
}

size_t quantidadePontos() {
    EnterCriticalSection(&cs);
    size_t n = pontos.size();
    LeaveCriticalSection(&cs);
    return n;
}

std::wstring textoContagem() {
    EnterCriticalSection(&cs);
    size_t a = gravacao.size();
    size_t t = eventosTeclas.size();
    LeaveCriticalSection(&cs);
    return L"Amostras: " + std::to_wstring(a) + L"  •  Teclas: " + std::to_wstring(t);
}

void atualizarBotoes() {
    SetDlgItemTextW(g_hwnd, ID_BTN_GRAVAR,
        gravando ? L"■  Parar gravação (F8)" : L"●  Gravar (F8)");
    SetDlgItemTextW(g_hwnd, ID_BTN_REPETIR,
        repetindo ? L"■  Parar repetição (F9)" : L"▶  Repetir (F9)");
    SetDlgItemTextW(g_hwnd, ID_BTN_AC_INICIAR,
        autoclicando ? L"■  Parar auto click (F6)" : L"▶  Iniciar auto click (F6)");
}

int velocidadeSelecionada(int id) {
    int sel = (int)SendDlgItemMessageW(g_hwnd, id, CB_GETCURSEL, 0, 0);
    if (sel == CB_ERR || sel < 0 || sel >= NUM_VELOCIDADES) sel = VEL_PADRAO;
    return VELOCIDADES[sel];
}

int indiceVelocidade(int id) {
    int sel = (int)SendDlgItemMessageW(g_hwnd, id, CB_GETCURSEL, 0, 0);
    if (sel == CB_ERR || sel < 0 || sel >= NUM_VELOCIDADES) sel = VEL_PADRAO;
    return sel;
}

void lerConfiguracoes() {
    UINT intervalo = GetDlgItemInt(g_hwnd, ID_EDT_INTERVALO, NULL, FALSE);
    if (intervalo < INTERVALO_MIN_MS) intervalo = INTERVALO_MIN_MS;
    if (intervalo > INTERVALO_MAX_MS) intervalo = INTERVALO_MAX_MS;
    SetDlgItemInt(g_hwnd, ID_EDT_INTERVALO, intervalo, FALSE);
    g_intervalo = (int)intervalo;

    UINT repeticoes = GetDlgItemInt(g_hwnd, ID_EDT_REPETICOES, NULL, FALSE);
    if (repeticoes > REPETICOES_MAX) repeticoes = REPETICOES_MAX;
    SetDlgItemInt(g_hwnd, ID_EDT_REPETICOES, repeticoes, FALSE);
    g_repeticoes = (int)repeticoes;

    UINT acIntervalo = GetDlgItemInt(g_hwnd, ID_EDT_AC_INTERVALO, NULL, FALSE);
    if (acIntervalo < AC_INTERVALO_MIN_MS) acIntervalo = AC_INTERVALO_MIN_MS;
    if (acIntervalo > AC_INTERVALO_MAX_MS) acIntervalo = AC_INTERVALO_MAX_MS;
    SetDlgItemInt(g_hwnd, ID_EDT_AC_INTERVALO, acIntervalo, FALSE);
    g_acIntervalo = (int)acIntervalo;

    g_velMacro = velocidadeSelecionada(ID_CMB_VEL);
    g_velClick = velocidadeSelecionada(ID_CMB_AC_VEL);

    g_cliques = (IsDlgButtonChecked(g_hwnd, ID_CHK_CLIQUES) == BST_CHECKED);
    g_teclado = (IsDlgButtonChecked(g_hwnd, ID_CHK_TECLADO) == BST_CHECKED);
    g_relativo = (IsDlgButtonChecked(g_hwnd, ID_CHK_RELATIVO) == BST_CHECKED);
}

void registrarRawInput(bool ligar) {
    RAWINPUTDEVICE rid = {};
    rid.usUsagePage = 0x01;
    rid.usUsage = 0x02;
    rid.dwFlags = ligar ? RIDEV_INPUTSINK : RIDEV_REMOVE;
    rid.hwndTarget = ligar ? g_hwnd : NULL;
    RegisterRawInputDevices(&rid, 1, sizeof(rid));
}

void desativarLimiteDeEnergia() {
    PROCESS_POWER_THROTTLING_STATE st = {};
    st.Version = PROCESS_POWER_THROTTLING_CURRENT_VERSION;
    st.ControlMask = PROCESS_POWER_THROTTLING_EXECUTION_SPEED;
#ifdef PROCESS_POWER_THROTTLING_IGNORE_TIMER_RESOLUTION
    st.ControlMask |= PROCESS_POWER_THROTTLING_IGNORE_TIMER_RESOLUTION;
#endif
    st.StateMask = 0;
    SetProcessInformation(GetCurrentProcess(), ProcessPowerThrottling, &st, sizeof(st));
}

DWORD WINAPI threadGravar(LPVOID) {
    SetThreadPriority(GetCurrentThread(), THREAD_PRIORITY_ABOVE_NORMAL);

    for (int i = 0; i < 30 && gravando; i++) {
        if (i % 10 == 0) PostMessageW(g_hwnd, WM_ATUALIZAR, 1, 3 - i / 10);
        if (WaitForSingleObject(g_evParar, 100) == WAIT_OBJECT_0) break;
    }
    if (!gravando) return 0;

    const int intervalo = g_intervalo;
    const bool teclado = g_teclado;
    const bool cliques = g_cliques;

    std::vector<int> monitoradas;
    bool estadoAnt[256] = {};
    int scanAtivo[256] = {};
    bool extAtivo[256] = {};
    if (teclado) {
        for (int vk = 8; vk < 255; vk++) {
            if (teclaIgnorada(vk)) continue;
            monitoradas.push_back(vk);
            estadoAnt[vk] = (GetAsyncKeyState(vk) & 0x8000) != 0;
        }
    }

    g_rawDx = 0;
    g_rawDy = 0;

    PostMessageW(g_hwnd, WM_ATUALIZAR, 2, 0);

    std::vector<EventoTecla> novos;
    novos.reserve(8);
    Relogio relogio;

    while (gravando) {
        POINT p;
        GetCursorPos(&p);

        Amostra a;
        a.x = p.x;
        a.y = p.y;
        a.dx = g_rawDx.exchange(0);
        a.dy = g_rawDy.exchange(0);
        a.esquerdo = cliques && (GetAsyncKeyState(VK_LBUTTON) & 0x8000) != 0;
        a.direito = cliques && (GetAsyncKeyState(VK_RBUTTON) & 0x8000) != 0;

        novos.clear();
        HKL hkl = NULL;
        for (int vk : monitoradas) {
            bool atual = (GetAsyncKeyState(vk) & 0x8000) != 0;
            if (atual != estadoAnt[vk]) {
                estadoAnt[vk] = atual;

                if (atual || scanAtivo[vk] == 0) {
                    if (!hkl) hkl = layoutDaJanelaAtiva();
                    vkParaScan(vk, hkl, scanAtivo[vk], extAtivo[vk]);
                }

                EventoTecla e;
                e.indice = 0;
                e.vk = vk;
                e.scan = scanAtivo[vk];
                e.ext = extAtivo[vk];
                e.pressionada = atual;
                novos.push_back(e);

                if (!atual) {
                    scanAtivo[vk] = 0;
                    extAtivo[vk] = false;
                }
            }
        }

        EnterCriticalSection(&cs);
        int idx = (int)gravacao.size();
        for (EventoTecla& e : novos) {
            e.indice = idx;
            eventosTeclas.push_back(e);
        }
        gravacao.push_back(a);
        size_t n = gravacao.size();
        LeaveCriticalSection(&cs);

        if (n % 20 == 0 || !novos.empty()) PostMessageW(g_hwnd, WM_ATUALIZAR, 3, 0);

        if (!relogio.aguardarUs((LONGLONG)intervalo * 1000)) break;
    }
    return 0;
}

DWORD WINAPI threadRepetir(LPVOID) {
    SetThreadPriority(GetCurrentThread(), THREAD_PRIORITY_ABOVE_NORMAL);

    std::vector<Amostra> copia;
    std::vector<EventoTecla> teclas;
    EnterCriticalSection(&cs);
    copia = gravacao;
    teclas = eventosTeclas;
    LeaveCriticalSection(&cs);

    int vel = g_velMacro;
    if (vel < 1) vel = 100;
    LONGLONG intervaloUs = (LONGLONG)g_intervalo * 1000 * 100 / vel;
    if (intervaloUs < 500) intervaloUs = 500;

    const int total = g_repeticoes;
    const bool relativo = g_relativo;

    bool esq = false, dir = false;
    TeclaMantida mantidas[256] = {};
    int ciclo = 0;

    Relogio relogio;

    while (repetindo && (total == 0 || ciclo < total)) {
        size_t j = 0;

        for (size_t i = 0; i < copia.size(); i++) {
            if (!repetindo) break;
            const Amostra& a = copia[i];

            while (j < teclas.size() && teclas[j].indice <= (int)i) {
                const EventoTecla& t = teclas[j];
                enviarTecla(t.vk, t.scan, t.ext, t.pressionada);
                TeclaMantida& m = mantidas[t.vk & 0xFF];
                m.ativa = t.pressionada;
                m.scan = t.scan;
                m.ext = t.ext;
                j++;
            }

            if (i == 0) {
                moverAbsoluto(a.x, a.y);
            }
            else {
                const Amostra& ant = copia[i - 1];
                bool temDelta = (a.dx != 0 || a.dy != 0);
                bool capturado = temDelta &&
                    std::abs(a.x - ant.x) <= 1 && std::abs(a.y - ant.y) <= 1;

                if (relativo || capturado) {
                    if (temDelta) moverRelativo(a.dx, a.dy);
                }
                else {
                    moverAbsoluto(a.x, a.y);
                }
            }

            atualizarCliques(a.esquerdo, a.direito, esq, dir);

            if (!relogio.aguardarUs(intervaloUs)) break;
        }

        soltarTeclas(mantidas);
        if (!repetindo) break;

        ciclo++;
        PostMessageW(g_hwnd, WM_ATUALIZAR, 4, ciclo);
    }

    atualizarCliques(false, false, esq, dir);
    soltarTeclas(mantidas);
    repetindo = false;
    PostMessageW(g_hwnd, WM_ATUALIZAR, 5, 0);
    return 0;
}

DWORD WINAPI threadAutoClick(LPVOID) {
    SetThreadPriority(GetCurrentThread(), THREAD_PRIORITY_ABOVE_NORMAL);

    std::vector<POINT> lista;
    EnterCriticalSection(&cs);
    lista = pontos;
    LeaveCriticalSection(&cs);

    int vel = g_velClick;
    if (vel < 1) vel = 100;
    LONGLONG periodoUs = (LONGLONG)g_acIntervalo * 1000 * 100 / vel;
    if (periodoUs < 1000) periodoUs = 1000;
    LONGLONG seguraUs = periodoUs / 2;
    if (seguraUs > 10000) seguraUs = 10000;
    const LONGLONG restoUs = periodoUs - seguraUs;

    const bool semPontos = lista.empty();
    const size_t passos = semPontos ? 1 : lista.size();

    Relogio relogio;
    int cliques = 0;
    bool parar = false;

    while (autoclicando && !parar) {
        for (size_t i = 0; i < passos; i++) {
            if (!autoclicando) {
                parar = true;
                break;
            }

            if (!semPontos) moverAbsoluto(lista[i].x, lista[i].y);
            enviarBotao(MOUSEEVENTF_LEFTDOWN);

            if (!relogio.aguardarUs(seguraUs)) {
                enviarBotao(MOUSEEVENTF_LEFTUP);
                parar = true;
                break;
            }

            enviarBotao(MOUSEEVENTF_LEFTUP);
            cliques++;

            if (cliques % 20 == 0) PostMessageW(g_hwnd, WM_ATUALIZAR, 7, cliques);

            if (!relogio.aguardarUs(restoUs)) {
                parar = true;
                break;
            }
        }
    }

    autoclicando = false;
    PostMessageW(g_hwnd, WM_ATUALIZAR, 6, cliques);
    return 0;
}

void pararGravacao() {
    if (!gravando && !hGravar) return;
    gravando = false;
    SetEvent(g_evParar);
    esperar(hGravar);
    ResetEvent(g_evParar);
    registrarRawInput(false);

    EnterCriticalSection(&cs);
    while (!gravacao.empty() && (gravacao.back().esquerdo || gravacao.back().direito))
        gravacao.pop_back();
    while (!eventosTeclas.empty() && eventosTeclas.back().indice >= (int)gravacao.size())
        eventosTeclas.pop_back();
    LeaveCriticalSection(&cs);
}

void pararRepeticao() {
    if (!repetindo && !hRepetir) return;
    repetindo = false;
    SetEvent(g_evParar);
    esperar(hRepetir);
    ResetEvent(g_evParar);
}

void pararAutoClick() {
    if (!autoclicando && !hAuto) return;
    autoclicando = false;
    SetEvent(g_evParar);
    esperar(hAuto);
    ResetEvent(g_evParar);
}

void alternarGravacao() {
    if (gravando) {
        pararGravacao();
        setStatus(L"Parado");
        setAmostras(textoContagem());
    }
    else {
        pararAutoClick();
        pararRepeticao();
        setStatusAc(L"Parado");
        lerConfiguracoes();
        g_intervaloGravado = g_intervalo;
        EnterCriticalSection(&cs);
        gravacao.clear();
        eventosTeclas.clear();
        LeaveCriticalSection(&cs);
        setAmostras(textoContagem());
        registrarRawInput(true);
        gravando = true;
        hGravar = CreateThread(NULL, 0, threadGravar, NULL, 0, NULL);
        if (!hGravar) {
            gravando = false;
            registrarRawInput(false);
            setStatus(L"Erro ao iniciar a gravação");
        }
    }
    atualizarBotoes();
}

void alternarRepeticao() {
    if (repetindo) {
        pararRepeticao();
        setStatus(L"Parado");
    }
    else {
        pararAutoClick();
        setStatusAc(L"Parado");
        if (gravando) {
            pararGravacao();
            setAmostras(textoContagem());
        }
        if (tamanhoGravacao() == 0) {
            setStatus(L"Nada gravado ainda");
            atualizarBotoes();
            return;
        }
        pararRepeticao();
        lerConfiguracoes();
        repetindo = true;
        setStatus(L"▶ Repetindo...");
        hRepetir = CreateThread(NULL, 0, threadRepetir, NULL, 0, NULL);
        if (!hRepetir) {
            repetindo = false;
            setStatus(L"Erro ao iniciar a repetição");
        }
    }
    atualizarBotoes();
}

void alternarAutoClick() {
    if (autoclicando) {
        pararAutoClick();
        setStatusAc(L"Parado");
        atualizarBotoes();
        return;
    }

    if (g_contando) {
        KillTimer(g_hwnd, ID_TIMER_PONTO);
        g_contando = false;
        SetDlgItemTextW(g_hwnd, ID_BTN_DEFINIR, L"Definir ponto");
    }

    pararGravacao();
    pararRepeticao();
    setStatus(L"Parado");
    setAmostras(textoContagem());

    lerConfiguracoes();
    autoclicando = true;
    setStatusAc(L"▶ Clicando...");
    mensagemAc(quantidadePontos() == 0 ? L"Sem pontos: clicando onde o mouse estiver." : L"");
    hAuto = CreateThread(NULL, 0, threadAutoClick, NULL, 0, NULL);
    if (!hAuto) {
        autoclicando = false;
        setStatusAc(L"Erro ao iniciar");
    }
    atualizarBotoes();
}

void atualizarListaPontos() {
    HWND lb = GetDlgItem(g_hwnd, ID_LST_PONTOS);
    SendMessageW(lb, LB_RESETCONTENT, 0, 0);

    std::vector<POINT> copia;
    EnterCriticalSection(&cs);
    copia = pontos;
    LeaveCriticalSection(&cs);

    for (size_t i = 0; i < copia.size(); i++) {
        std::wstring t = std::to_wstring(i + 1) + L":   X " + std::to_wstring(copia[i].x) +
            L"   Y " + std::to_wstring(copia[i].y);
        SendMessageW(lb, LB_ADDSTRING, 0, (LPARAM)t.c_str());
    }
}

bool edicaoBloqueada() {
    if (autoclicando) {
        mensagemAc(L"Pare o auto click antes de editar os pontos.");
        return true;
    }
    return false;
}

void adicionarPonto() {
    if (edicaoBloqueada()) return;

    POINT p;
    GetCursorPos(&p);

    EnterCriticalSection(&cs);
    if (pontos.size() >= MAX_PONTOS) {
        LeaveCriticalSection(&cs);
        mensagemAc(L"Limite de pontos atingido.");
        return;
    }
    pontos.push_back(p);
    size_t n = pontos.size();
    LeaveCriticalSection(&cs);

    atualizarListaPontos();
    mensagemAc(L"Ponto " + std::to_wstring(n) + L" definido: " + std::to_wstring(p.x) + L", " + std::to_wstring(p.y));
}

void removerPonto() {
    if (edicaoBloqueada()) return;

    HWND lb = GetDlgItem(g_hwnd, ID_LST_PONTOS);
    int i = (int)SendMessageW(lb, LB_GETCURSEL, 0, 0);
    if (i == LB_ERR) {
        mensagemAc(L"Selecione um ponto na lista.");
        return;
    }

    EnterCriticalSection(&cs);
    if (i >= 0 && i < (int)pontos.size()) pontos.erase(pontos.begin() + i);
    LeaveCriticalSection(&cs);

    atualizarListaPontos();
    mensagemAc(L"Ponto removido.");
}

void limparPontos() {
    if (edicaoBloqueada()) return;

    EnterCriticalSection(&cs);
    pontos.clear();
    LeaveCriticalSection(&cs);

    atualizarListaPontos();
    mensagemAc(L"Pontos apagados.");
}

void iniciarDefinicaoDePonto() {
    if (edicaoBloqueada()) return;

    if (g_contando) {
        KillTimer(g_hwnd, ID_TIMER_PONTO);
        g_contando = false;
        SetDlgItemTextW(g_hwnd, ID_BTN_DEFINIR, L"Definir ponto");
        mensagemAc(L"Definição cancelada.");
        return;
    }

    g_contando = true;
    g_contagem = 3;
    SetDlgItemTextW(g_hwnd, ID_BTN_DEFINIR, L"Cancelar");
    mensagemAc(L"Leve o mouse ao alvo... 3");
    SetTimer(g_hwnd, ID_TIMER_PONTO, 1000, NULL);
}

void tratarTimerPonto() {
    g_contagem--;
    if (g_contagem > 0) {
        mensagemAc(L"Leve o mouse ao alvo... " + std::to_wstring(g_contagem));
        return;
    }
    KillTimer(g_hwnd, ID_TIMER_PONTO);
    g_contando = false;
    SetDlgItemTextW(g_hwnd, ID_BTN_DEFINIR, L"Definir ponto");
    adicionarPonto();
}

std::wstring pastaMacros() {
    wchar_t perfil[MAX_PATH] = {};
    GetEnvironmentVariableW(L"USERPROFILE", perfil, MAX_PATH);
    std::wstring base = std::wstring(perfil) + L"\\Documents\\";
    std::wstring nova = base + L"Mimic";
    std::wstring antiga = base + L"MacroMouse";

    if (GetFileAttributesW(nova.c_str()) == INVALID_FILE_ATTRIBUTES &&
        GetFileAttributesW(antiga.c_str()) != INVALID_FILE_ATTRIBUTES) {
        MoveFileW(antiga.c_str(), nova.c_str());
    }
    CreateDirectoryW(nova.c_str(), NULL);
    return nova;
}

std::wstring caminhoMacro(const std::wstring& nome) {
    return pastaMacros() + L"\\" + nome + L".mac";
}

std::wstring caminhoPontos(const std::wstring& nome) {
    return pastaMacros() + L"\\" + nome + L".pts";
}

std::wstring limparNome(const std::wstring& nome) {
    std::wstring r;
    for (wchar_t c : nome) {
        if (c >= 32 && !wcschr(L"\\/:*?\"<>|", c)) r += c;
    }
    size_t a = r.find_first_not_of(L' ');
    if (a == std::wstring::npos) return L"";
    size_t b = r.find_last_not_of(L" .");
    if (b == std::wstring::npos || b < a) return L"";
    return r.substr(a, b - a + 1);
}

void atualizarLista() {
    HWND lb = GetDlgItem(g_hwnd, ID_LST_MACROS);
    SendMessageW(lb, LB_RESETCONTENT, 0, 0);

    WIN32_FIND_DATAW fd;
    HANDLE h = FindFirstFileW((pastaMacros() + L"\\*.mac").c_str(), &fd);
    if (h == INVALID_HANDLE_VALUE) return;
    do {
        std::wstring n = fd.cFileName;
        if (n.size() > 4 && _wcsicmp(n.c_str() + n.size() - 4, L".mac") == 0) {
            n = n.substr(0, n.size() - 4);
            SendMessageW(lb, LB_ADDSTRING, 0, (LPARAM)n.c_str());
        }
    } while (FindNextFileW(h, &fd));
    FindClose(h);
}

void atualizarListaPontosSalvos() {
    HWND cb = GetDlgItem(g_hwnd, ID_CMB_PONTOS);
    SendMessageW(cb, CB_RESETCONTENT, 0, 0);

    WIN32_FIND_DATAW fd;
    HANDLE h = FindFirstFileW((pastaMacros() + L"\\*.pts").c_str(), &fd);
    if (h == INVALID_HANDLE_VALUE) return;
    do {
        std::wstring n = fd.cFileName;
        if (n.size() > 4 && _wcsicmp(n.c_str() + n.size() - 4, L".pts") == 0) {
            n = n.substr(0, n.size() - 4);
            SendMessageW(cb, CB_ADDSTRING, 0, (LPARAM)n.c_str());
        }
    } while (FindNextFileW(h, &fd));
    FindClose(h);
}

bool nomeSelecionado(std::wstring& nome) {
    HWND lb = GetDlgItem(g_hwnd, ID_LST_MACROS);
    int i = (int)SendMessageW(lb, LB_GETCURSEL, 0, 0);
    if (i == LB_ERR) return false;
    wchar_t buf[MAX_PATH] = {};
    SendMessageW(lb, LB_GETTEXT, i, (LPARAM)buf);
    nome = buf;
    return true;
}

std::wstring nomePontosDigitado() {
    wchar_t buf[MAX_PATH] = {};
    GetDlgItemTextW(g_hwnd, ID_CMB_PONTOS, buf, MAX_PATH);
    return limparNome(buf);
}

void salvarPontos() {
    if (edicaoBloqueada()) return;

    if (quantidadePontos() == 0) {
        mensagemAc(L"Não há pontos para salvar.");
        return;
    }

    std::wstring nome = nomePontosDigitado();
    if (nome.empty()) {
        mensagemAc(L"Digite um nome para os pontos.");
        return;
    }

    std::wstring caminho = caminhoPontos(nome);
    if (GetFileAttributesW(caminho.c_str()) != INVALID_FILE_ATTRIBUTES) {
        std::wstring pergunta = L"Já existe um conjunto chamado \"" + nome + L"\". Substituir?";
        if (MessageBoxW(g_hwnd, pergunta.c_str(), L"Mimic", MB_YESNO | MB_ICONQUESTION) != IDYES)
            return;
    }

    lerConfiguracoes();

    FILE* f = _wfopen(caminho.c_str(), L"w");
    if (!f) {
        mensagemAc(L"Não foi possível salvar o arquivo.");
        return;
    }

    EnterCriticalSection(&cs);
    fprintf(f, "PONTOS1 %d %d %d\n", (int)pontos.size(), (int)g_acIntervalo, indiceVelocidade(ID_CMB_AC_VEL));
    for (const POINT& p : pontos)
        fprintf(f, "%d %d\n", (int)p.x, (int)p.y);
    LeaveCriticalSection(&cs);
    fclose(f);

    atualizarListaPontosSalvos();
    SetDlgItemTextW(g_hwnd, ID_CMB_PONTOS, nome.c_str());
    mensagemAc(L"Pontos salvos: " + nome);
}

void carregarPontos() {
    if (edicaoBloqueada()) return;

    std::wstring nome = nomePontosDigitado();
    if (nome.empty()) {
        mensagemAc(L"Digite ou selecione um nome.");
        return;
    }

    FILE* f = _wfopen(caminhoPontos(nome).c_str(), L"r");
    if (!f) {
        mensagemAc(L"Não foi possível abrir o arquivo.");
        return;
    }

    char tag[16] = {};
    int n = 0, intervalo = 100, idxVel = VEL_PADRAO;
    if (fscanf(f, "%15s %d %d %d", tag, &n, &intervalo, &idxVel) != 4 ||
        strcmp(tag, "PONTOS1") != 0 || n < 0 || n >(int)MAX_PONTOS) {
        fclose(f);
        mensagemAc(L"Arquivo de pontos inválido.");
        return;
    }

    std::vector<POINT> nova;
    nova.reserve(n);
    for (int i = 0; i < n; i++) {
        int x, y;
        if (fscanf(f, "%d %d", &x, &y) != 2) break;
        POINT p;
        p.x = x;
        p.y = y;
        nova.push_back(p);
    }
    fclose(f);

    if (nova.empty()) {
        mensagemAc(L"O arquivo não tem pontos.");
        return;
    }

    if (intervalo < (int)AC_INTERVALO_MIN_MS) intervalo = (int)AC_INTERVALO_MIN_MS;
    if (intervalo > (int)AC_INTERVALO_MAX_MS) intervalo = (int)AC_INTERVALO_MAX_MS;
    if (idxVel < 0 || idxVel >= NUM_VELOCIDADES) idxVel = VEL_PADRAO;

    EnterCriticalSection(&cs);
    pontos = nova;
    LeaveCriticalSection(&cs);

    SetDlgItemInt(g_hwnd, ID_EDT_AC_INTERVALO, intervalo, FALSE);
    SendDlgItemMessageW(g_hwnd, ID_CMB_AC_VEL, CB_SETCURSEL, idxVel, 0);

    atualizarListaPontos();
    mensagemAc(L"Pontos carregados: " + nome);
}

void excluirPontos() {
    if (edicaoBloqueada()) return;

    std::wstring nome = nomePontosDigitado();
    if (nome.empty()) {
        mensagemAc(L"Digite ou selecione um nome.");
        return;
    }
    if (GetFileAttributesW(caminhoPontos(nome).c_str()) == INVALID_FILE_ATTRIBUTES) {
        mensagemAc(L"Esse conjunto não existe.");
        return;
    }

    std::wstring pergunta = L"Excluir o conjunto \"" + nome + L"\"?";
    if (MessageBoxW(g_hwnd, pergunta.c_str(), L"Mimic", MB_YESNO | MB_ICONWARNING) != IDYES)
        return;

    DeleteFileW(caminhoPontos(nome).c_str());
    atualizarListaPontosSalvos();
    SetDlgItemTextW(g_hwnd, ID_CMB_PONTOS, L"");
    mensagemAc(L"Conjunto excluído: " + nome);
}

void salvarMacro() {
    if (gravando || repetindo) {
        mensagem(L"Pare a gravação/repetição antes de salvar.");
        return;
    }
    if (tamanhoGravacao() == 0) {
        mensagem(L"Não há nada gravado para salvar.");
        return;
    }

    wchar_t buf[MAX_PATH] = {};
    GetDlgItemTextW(g_hwnd, ID_EDT_NOME, buf, MAX_PATH);
    std::wstring nome = limparNome(buf);
    if (nome.empty()) {
        mensagem(L"Digite um nome para a macro.");
        return;
    }

    std::wstring caminho = caminhoMacro(nome);
    if (GetFileAttributesW(caminho.c_str()) != INVALID_FILE_ATTRIBUTES) {
        std::wstring pergunta = L"Já existe uma macro chamada \"" + nome + L"\". Substituir?";
        if (MessageBoxW(g_hwnd, pergunta.c_str(), L"Mimic", MB_YESNO | MB_ICONQUESTION) != IDYES)
            return;
    }

    FILE* f = _wfopen(caminho.c_str(), L"w");
    if (!f) {
        mensagem(L"Não foi possível salvar o arquivo.");
        return;
    }

    EnterCriticalSection(&cs);
    fprintf(f, "MACRO4 %d %d %d\n", g_intervaloGravado, (int)gravacao.size(), (int)eventosTeclas.size());
    for (const Amostra& a : gravacao)
        fprintf(f, "%d %d %d %d %d %d\n", a.x, a.y, a.esquerdo ? 1 : 0, a.direito ? 1 : 0, a.dx, a.dy);
    for (const EventoTecla& e : eventosTeclas)
        fprintf(f, "%d %d %d %d %d\n", e.indice, e.vk, e.scan, e.ext ? 1 : 0, e.pressionada ? 1 : 0);
    LeaveCriticalSection(&cs);
    fclose(f);

    atualizarLista();
    mensagem(L"Macro salva: " + nome);
}

void mostrarPagina(int indice);

void carregarMacro() {
    std::wstring nome;
    if (!nomeSelecionado(nome)) {
        mensagem(L"Selecione uma macro na lista.");
        return;
    }

    pararAutoClick();
    pararGravacao();
    pararRepeticao();
    setStatusAc(L"Parado");
    atualizarBotoes();

    FILE* f = _wfopen(caminhoMacro(nome).c_str(), L"r");
    if (!f) {
        mensagem(L"Não foi possível abrir o arquivo.");
        return;
    }

    char tag[16] = {};
    int intervalo = 10;
    if (fscanf(f, "%15s %d", tag, &intervalo) != 2) {
        fclose(f);
        mensagem(L"Arquivo de macro inválido.");
        return;
    }
    bool v1 = (strcmp(tag, "MACRO1") == 0);
    bool v2 = (strcmp(tag, "MACRO2") == 0);
    bool v3 = (strcmp(tag, "MACRO3") == 0);
    bool v4 = (strcmp(tag, "MACRO4") == 0);
    if (!v1 && !v2 && !v3 && !v4) {
        fclose(f);
        mensagem(L"Arquivo de macro inválido.");
        return;
    }
    bool temRaw = (v3 || v4);

    int nAm = 0, nTe = 0;
    if (!v1) {
        if (fscanf(f, "%d %d", &nAm, &nTe) != 2 ||
            nAm < 0 || nAm > MAX_ITENS_ARQUIVO || nTe < 0 || nTe > MAX_ITENS_ARQUIVO) {
            fclose(f);
            mensagem(L"Arquivo de macro inválido.");
            return;
        }
    }

    std::vector<Amostra> nova;
    std::vector<EventoTecla> teclas;
    nova.reserve(nAm);
    teclas.reserve(nTe);
    int x, y, e, d, dx, dy;

    if (v1) {
        while (fscanf(f, "%d %d %d %d", &x, &y, &e, &d) == 4) {
            Amostra a;
            a.x = x;
            a.y = y;
            a.dx = 0;
            a.dy = 0;
            a.esquerdo = (e != 0);
            a.direito = (d != 0);
            nova.push_back(a);
        }
    }
    else {
        for (int i = 0; i < nAm; i++) {
            dx = 0;
            dy = 0;
            if (temRaw) {
                if (fscanf(f, "%d %d %d %d %d %d", &x, &y, &e, &d, &dx, &dy) != 6) break;
            }
            else {
                if (fscanf(f, "%d %d %d %d", &x, &y, &e, &d) != 4) break;
            }
            Amostra a;
            a.x = x;
            a.y = y;
            a.dx = dx;
            a.dy = dy;
            a.esquerdo = (e != 0);
            a.direito = (d != 0);
            nova.push_back(a);
        }

        HKL hklLocal = GetKeyboardLayout(0);
        for (int i = 0; i < nTe; i++) {
            EventoTecla ev;
            int idx, vk, p, sc = 0, ex = 0;
            if (v4) {
                if (fscanf(f, "%d %d %d %d %d", &idx, &vk, &sc, &ex, &p) != 5) break;
            }
            else {
                if (fscanf(f, "%d %d %d", &idx, &vk, &p) != 3) break;
            }
            if (idx < 0 || idx >= (int)nova.size() || vk < 8 || vk >= 255) continue;

            ev.indice = idx;
            ev.vk = vk;
            ev.pressionada = (p != 0);
            if (v4) {
                if (sc < 0 || sc > 255) sc = 0;
                ev.scan = sc;
                ev.ext = (ex != 0);
            }
            else {
                vkParaScan(vk, hklLocal, ev.scan, ev.ext);
            }
            teclas.push_back(ev);
        }
    }
    fclose(f);

    if (nova.empty()) {
        mensagem(L"A macro está vazia.");
        return;
    }

    if (!temRaw) {
        for (size_t i = 1; i < nova.size(); i++) {
            nova[i].dx = nova[i].x - nova[i - 1].x;
            nova[i].dy = nova[i].y - nova[i - 1].y;
        }
    }

    if (intervalo < 1) intervalo = 1;

    EnterCriticalSection(&cs);
    gravacao = nova;
    eventosTeclas = teclas;
    LeaveCriticalSection(&cs);

    g_intervaloGravado = intervalo;
    SetDlgItemInt(g_hwnd, ID_EDT_INTERVALO, intervalo, FALSE);
    SetDlgItemTextW(g_hwnd, ID_EDT_NOME, nome.c_str());

    setAmostras(textoContagem());
    setStatus(L"Macro carregada: " + nome);
    mensagem(L"Macro carregada: " + nome);

    TabCtrl_SetCurSel(g_tab, 0);
    mostrarPagina(0);
}

void excluirMacro() {
    std::wstring nome;
    if (!nomeSelecionado(nome)) {
        mensagem(L"Selecione uma macro na lista.");
        return;
    }
    std::wstring pergunta = L"Excluir a macro \"" + nome + L"\"?";
    if (MessageBoxW(g_hwnd, pergunta.c_str(), L"Mimic", MB_YESNO | MB_ICONWARNING) != IDYES)
        return;

    DeleteFileW(caminhoMacro(nome).c_str());
    atualizarLista();
    mensagem(L"Macro excluída: " + nome);
}

void abrirPasta() {
    ShellExecuteW(g_hwnd, L"open", pastaMacros().c_str(), NULL, NULL, SW_SHOWNORMAL);
}

void mostrarPagina(int indice) {
    for (int i = 0; i < NUM_PAGINAS; i++)
        for (HWND h : paginas[i])
            ShowWindow(h, i == indice ? SW_SHOW : SW_HIDE);
}

HWND criar(int pagina, LPCWSTR classe, LPCWSTR texto, DWORD estilo, DWORD estiloEx,
    int x, int y, int w, int h, int id) {
    HWND c = CreateWindowExW(estiloEx, classe, texto, WS_CHILD | estilo, x, y, w, h,
        g_hwnd, (HMENU)(INT_PTR)id, GetModuleHandleW(NULL), NULL);
    paginas[pagina].push_back(c);
    return c;
}

BOOL CALLBACK aplicarFonte(HWND filho, LPARAM fonte) {
    SendMessageW(filho, WM_SETFONT, (WPARAM)fonte, TRUE);
    return TRUE;
}

void preencherVelocidades(int id) {
    for (int i = 0; i < NUM_VELOCIDADES; i++)
        SendDlgItemMessageW(g_hwnd, id, CB_ADDSTRING, 0, (LPARAM)ROTULOS_VEL[i]);
    SendDlgItemMessageW(g_hwnd, id, CB_SETCURSEL, VEL_PADRAO, 0);
}

void criarInterface() {
    NONCLIENTMETRICSW ncm = {};
    ncm.cbSize = sizeof(ncm);
    SystemParametersInfoW(SPI_GETNONCLIENTMETRICS, sizeof(ncm), &ncm, 0);
    g_fonte = CreateFontIndirectW(&ncm.lfMessageFont);
    g_fonteStatus = CreateFontW(26, 0, 0, 0, FW_BOLD, FALSE, FALSE, FALSE, DEFAULT_CHARSET,
        OUT_DEFAULT_PRECIS, CLIP_DEFAULT_PRECIS, CLEARTYPE_QUALITY,
        DEFAULT_PITCH | FF_DONTCARE, L"Segoe UI");

    g_tab = CreateWindowExW(0, WC_TABCONTROLW, L"", WS_CHILD | WS_VISIBLE | WS_CLIPSIBLINGS,
        10, 10, 400, 350, g_hwnd, (HMENU)ID_TAB, GetModuleHandleW(NULL), NULL);
    const wchar_t* titulos[] = { L"Gravar", L"Macros", L"Auto Click", L"Configurações", L"Sobre" };
    for (int i = 0; i < NUM_PAGINAS; i++) {
        TCITEMW item = {};
        item.mask = TCIF_TEXT;
        item.pszText = (LPWSTR)titulos[i];
        SendMessageW(g_tab, TCM_INSERTITEMW, i, (LPARAM)&item);
    }

    criar(0, L"STATIC", L"Parado", WS_VISIBLE | SS_CENTER, 0, 30, 55, 360, 36, ID_LBL_STATUS);
    criar(0, L"STATIC", L"Amostras: 0  •  Teclas: 0", WS_VISIBLE | SS_CENTER, 0, 30, 100, 360, 20, ID_LBL_AMOSTRAS);
    criar(0, L"BUTTON", L"●  Gravar (F8)", WS_VISIBLE | WS_TABSTOP | BS_PUSHBUTTON, 0, 30, 140, 175, 44, ID_BTN_GRAVAR);
    criar(0, L"BUTTON", L"▶  Repetir (F9)", WS_VISIBLE | WS_TABSTOP | BS_PUSHBUTTON, 0, 215, 140, 175, 44, ID_BTN_REPETIR);
    criar(0, L"BUTTON", L"Limpar gravação", WS_VISIBLE | WS_TABSTOP | BS_PUSHBUTTON, 0, 30, 196, 175, 30, ID_BTN_LIMPAR);
    criar(0, L"STATIC", L"Velocidade:", WS_VISIBLE | SS_RIGHT, 0, 215, 203, 70, 20, ID_LBL_VEL);
    criar(0, L"COMBOBOX", L"", WS_VISIBLE | WS_TABSTOP | WS_VSCROLL | CBS_DROPDOWNLIST, 0, 292, 199, 98, 240, ID_CMB_VEL);
    criar(0, L"STATIC", L"Atalhos globais: F8 grava  •  F9 repete  •  F6 auto click", WS_VISIBLE | SS_CENTER, 0, 30, 250, 360, 20, ID_LBL_DICA);

    criar(1, L"STATIC", L"Macros salvas:", SS_LEFT, 0, 30, 54, 360, 18, 0);
    criar(1, L"LISTBOX", L"", WS_TABSTOP | WS_VSCROLL | LBS_NOTIFY | LBS_SORT | LBS_NOINTEGRALHEIGHT,
        WS_EX_CLIENTEDGE, 30, 74, 360, 96, ID_LST_MACROS);
    criar(1, L"BUTTON", L"Carregar", WS_TABSTOP | BS_PUSHBUTTON, 0, 30, 178, 110, 28, ID_BTN_CARREGAR);
    criar(1, L"BUTTON", L"Excluir", WS_TABSTOP | BS_PUSHBUTTON, 0, 150, 178, 110, 28, ID_BTN_EXCLUIR);
    criar(1, L"BUTTON", L"Abrir pasta", WS_TABSTOP | BS_PUSHBUTTON, 0, 270, 178, 120, 28, ID_BTN_PASTA);
    criar(1, L"STATIC", L"Nome para salvar a gravação atual:", SS_LEFT, 0, 30, 214, 360, 18, 0);
    criar(1, L"EDIT", L"", WS_TABSTOP | ES_AUTOHSCROLL, WS_EX_CLIENTEDGE, 30, 234, 230, 24, ID_EDT_NOME);
    criar(1, L"BUTTON", L"Salvar", WS_TABSTOP | BS_PUSHBUTTON, 0, 270, 232, 120, 28, ID_BTN_SALVAR);
    criar(1, L"STATIC", L"", SS_CENTER, 0, 30, 270, 360, 20, ID_LBL_MSG);
    SendDlgItemMessageW(g_hwnd, ID_EDT_NOME, EM_LIMITTEXT, 60, 0);

    criar(2, L"STATIC", L"Parado", SS_CENTER, 0, 30, 44, 360, 34, ID_LBL_AC_STATUS);
    criar(2, L"LISTBOX", L"", WS_TABSTOP | WS_VSCROLL | LBS_NOTIFY | LBS_NOINTEGRALHEIGHT,
        WS_EX_CLIENTEDGE, 30, 84, 230, 88, ID_LST_PONTOS);
    criar(2, L"BUTTON", L"Definir ponto", WS_TABSTOP | BS_PUSHBUTTON, 0, 270, 84, 120, 26, ID_BTN_DEFINIR);
    criar(2, L"BUTTON", L"Remover ponto", WS_TABSTOP | BS_PUSHBUTTON, 0, 270, 114, 120, 26, ID_BTN_REMOVER);
    criar(2, L"BUTTON", L"Limpar pontos", WS_TABSTOP | BS_PUSHBUTTON, 0, 270, 144, 120, 26, ID_BTN_LIMPAR_PONTOS);
    criar(2, L"STATIC", L"Intervalo (ms):", SS_LEFT, 0, 30, 190, 95, 20, 0);
    criar(2, L"EDIT", L"100", WS_TABSTOP | ES_NUMBER | ES_CENTER, WS_EX_CLIENTEDGE, 128, 186, 60, 24, ID_EDT_AC_INTERVALO);
    criar(2, L"STATIC", L"Velocidade:", SS_LEFT, 0, 205, 190, 70, 20, 0);
    criar(2, L"COMBOBOX", L"", WS_TABSTOP | WS_VSCROLL | CBS_DROPDOWNLIST, 0, 280, 186, 110, 240, ID_CMB_AC_VEL);
    criar(2, L"BUTTON", L"▶  Iniciar auto click (F6)", WS_TABSTOP | BS_PUSHBUTTON, 0, 30, 218, 360, 36, ID_BTN_AC_INICIAR);
    criar(2, L"STATIC", L"Pontos salvos (digite um nome para salvar):", SS_LEFT, 0, 30, 264, 360, 18, 0);
    criar(2, L"COMBOBOX", L"", WS_TABSTOP | WS_VSCROLL | CBS_DROPDOWN | CBS_AUTOHSCROLL | CBS_SORT, 0, 30, 284, 170, 200, ID_CMB_PONTOS);
    criar(2, L"BUTTON", L"Salvar", WS_TABSTOP | BS_PUSHBUTTON, 0, 206, 283, 56, 26, ID_BTN_PTS_SALVAR);
    criar(2, L"BUTTON", L"Carregar", WS_TABSTOP | BS_PUSHBUTTON, 0, 266, 283, 66, 26, ID_BTN_PTS_CARREGAR);
    criar(2, L"BUTTON", L"Excluir", WS_TABSTOP | BS_PUSHBUTTON, 0, 336, 283, 54, 26, ID_BTN_PTS_EXCLUIR);
    criar(2, L"STATIC", L"", SS_CENTER, 0, 30, 318, 360, 20, ID_LBL_AC_MSG);
    SendDlgItemMessageW(g_hwnd, ID_EDT_AC_INTERVALO, EM_LIMITTEXT, 5, 0);
    SendDlgItemMessageW(g_hwnd, ID_CMB_PONTOS, CB_LIMITTEXT, 60, 0);

    criar(3, L"STATIC", L"Intervalo entre amostras (ms):", SS_LEFT, 0, 30, 68, 220, 20, 0);
    criar(3, L"EDIT", L"10", WS_TABSTOP | ES_NUMBER | ES_CENTER, WS_EX_CLIENTEDGE, 260, 64, 80, 24, ID_EDT_INTERVALO);
    criar(3, L"STATIC", L"Repetições (0 = infinito):", SS_LEFT, 0, 30, 103, 220, 20, 0);
    criar(3, L"EDIT", L"0", WS_TABSTOP | ES_NUMBER | ES_CENTER, WS_EX_CLIENTEDGE, 260, 99, 80, 24, ID_EDT_REPETICOES);
    criar(3, L"BUTTON", L"Gravar cliques do mouse", WS_TABSTOP | BS_AUTOCHECKBOX, 0, 30, 140, 340, 22, ID_CHK_CLIQUES);
    criar(3, L"BUTTON", L"Gravar teclado", WS_TABSTOP | BS_AUTOCHECKBOX, 0, 30, 168, 340, 22, ID_CHK_TECLADO);
    criar(3, L"BUTTON", L"Manter janela sempre no topo", WS_TABSTOP | BS_AUTOCHECKBOX, 0, 30, 196, 340, 22, ID_CHK_TOPO);
    criar(3, L"BUTTON", L"Modo relativo (forçar movimento bruto, câmeras 3D)", WS_TABSTOP | BS_AUTOCHECKBOX, 0, 30, 224, 360, 22, ID_CHK_RELATIVO);
    SendDlgItemMessageW(g_hwnd, ID_EDT_INTERVALO, EM_LIMITTEXT, 4, 0);
    SendDlgItemMessageW(g_hwnd, ID_EDT_REPETICOES, EM_LIMITTEXT, 7, 0);
    CheckDlgButton(g_hwnd, ID_CHK_CLIQUES, BST_CHECKED);
    CheckDlgButton(g_hwnd, ID_CHK_TECLADO, BST_CHECKED);

    criar(4, L"STATIC",
        L"Mimic\n\n"
        L"Grava o movimento do mouse, os cliques e as teclas do teclado e repete em loop até você parar.\n\n"
        L"F8  →  iniciar/parar gravação\n"
        L"F9  →  iniciar/parar repetição\n"
        L"F6  →  iniciar/parar auto click\n"
        L"F7  →  adicionar ponto do auto click na posição do mouse\n"
        L"(F6 a F9 e a tecla Windows não entram na gravação)\n\n"
        L"Sem pontos definidos, o auto click clica onde o mouse estiver.\n\n"
        L"As macros e os pontos salvos ficam em Documentos\\Mimic.\n\n"
        L"Dica: se o jogo estiver como administrador, abra este programa como administrador também.",
        SS_LEFT, 0, 30, 60, 360, 280, 0);

    EnumChildWindows(g_hwnd, aplicarFonte, (LPARAM)g_fonte);
    SendDlgItemMessageW(g_hwnd, ID_LBL_STATUS, WM_SETFONT, (WPARAM)g_fonteStatus, TRUE);
    SendDlgItemMessageW(g_hwnd, ID_LBL_AC_STATUS, WM_SETFONT, (WPARAM)g_fonteStatus, TRUE);

    preencherVelocidades(ID_CMB_VEL);
    preencherVelocidades(ID_CMB_AC_VEL);

    atualizarLista();
    atualizarListaPontosSalvos();
    mostrarPagina(0);
}

LRESULT CALLBACK WndProc(HWND hwnd, UINT msg, WPARAM wParam, LPARAM lParam) {
    switch (msg) {
    case WM_CREATE: {
        g_hwnd = hwnd;
        InitializeCriticalSection(&cs);
        g_evParar = CreateEventW(NULL, TRUE, FALSE, NULL);

        bool okF6 = RegisterHotKey(hwnd, 3, MOD_NOREPEAT, VK_F6) != 0;
        bool okF7 = RegisterHotKey(hwnd, 4, MOD_NOREPEAT, VK_F7) != 0;
        bool okF8 = RegisterHotKey(hwnd, 1, MOD_NOREPEAT, VK_F8) != 0;
        bool okF9 = RegisterHotKey(hwnd, 2, MOD_NOREPEAT, VK_F9) != 0;

        criarInterface();

        if (!okF6 || !okF7 || !okF8 || !okF9)
            setStatus(L"⚠ F6–F9 em uso por outro programa");
        return 0;
    }

    case WM_INPUT:
        if (gravando) {
            RAWINPUT ri;
            UINT tam = sizeof(ri);
            UINT lido = GetRawInputData((HRAWINPUT)lParam, RID_INPUT, &ri, &tam, sizeof(RAWINPUTHEADER));
            if (lido != (UINT)-1 && ri.header.dwType == RIM_TYPEMOUSE &&
                !(ri.data.mouse.usFlags & MOUSE_MOVE_ABSOLUTE)) {
                g_rawDx += ri.data.mouse.lLastX;
                g_rawDy += ri.data.mouse.lLastY;
            }
        }
        break;

    case WM_NOTIFY: {
        NMHDR* nm = (NMHDR*)lParam;
        if (nm->idFrom == ID_TAB && nm->code == TCN_SELCHANGE)
            mostrarPagina(TabCtrl_GetCurSel(g_tab));
        return 0;
    }

    case WM_TIMER:
        if (wParam == ID_TIMER_PONTO) tratarTimerPonto();
        return 0;

    case WM_COMMAND:
        switch (LOWORD(wParam)) {
        case ID_BTN_GRAVAR:   alternarGravacao(); break;
        case ID_BTN_REPETIR:  alternarRepeticao(); break;
        case ID_BTN_LIMPAR:
            if (!gravando && !repetindo) {
                EnterCriticalSection(&cs);
                gravacao.clear();
                eventosTeclas.clear();
                LeaveCriticalSection(&cs);
                setAmostras(textoContagem());
                setStatus(L"Parado");
            }
            break;
        case ID_BTN_SALVAR:   salvarMacro(); break;
        case ID_BTN_CARREGAR: carregarMacro(); break;
        case ID_BTN_EXCLUIR:  excluirMacro(); break;
        case ID_BTN_PASTA:    abrirPasta(); break;
        case ID_BTN_DEFINIR:        iniciarDefinicaoDePonto(); break;
        case ID_BTN_REMOVER:        removerPonto(); break;
        case ID_BTN_LIMPAR_PONTOS:  limparPontos(); break;
        case ID_BTN_AC_INICIAR:     alternarAutoClick(); break;
        case ID_BTN_PTS_SALVAR:     salvarPontos(); break;
        case ID_BTN_PTS_CARREGAR:   carregarPontos(); break;
        case ID_BTN_PTS_EXCLUIR:    excluirPontos(); break;
        case ID_LST_MACROS:
            if (HIWORD(wParam) == LBN_DBLCLK) {
                carregarMacro();
            }
            else if (HIWORD(wParam) == LBN_SELCHANGE) {
                std::wstring n;
                if (nomeSelecionado(n)) SetDlgItemTextW(hwnd, ID_EDT_NOME, n.c_str());
            }
            break;
        case ID_CHK_TOPO:
            SetWindowPos(hwnd,
                IsDlgButtonChecked(hwnd, ID_CHK_TOPO) == BST_CHECKED ? HWND_TOPMOST : HWND_NOTOPMOST,
                0, 0, 0, 0, SWP_NOMOVE | SWP_NOSIZE);
            break;
        }
        return 0;

    case WM_HOTKEY:
        if (wParam == 1) alternarGravacao();
        if (wParam == 2) alternarRepeticao();
        if (wParam == 3) alternarAutoClick();
        if (wParam == 4) adicionarPonto();
        return 0;

    case WM_ATUALIZAR:
        switch (wParam) {
        case 1: setStatus(L"Começando em " + std::to_wstring((int)lParam) + L"..."); break;
        case 2: setStatus(L"● Gravando"); break;
        case 3: setAmostras(textoContagem()); break;
        case 4: if (repetindo) setStatus(L"▶ Repetindo (ciclo " + std::to_wstring((int)lParam) + L")"); break;
        case 5:
            if (!repetindo) {
                esperar(hRepetir);
                setStatus(L"Parado");
                atualizarBotoes();
            }
            break;
        case 6:
            if (!autoclicando) {
                esperar(hAuto);
                setStatusAc(L"Parado");
                mensagemAc(L"Cliques realizados: " + std::to_wstring((int)lParam));
                atualizarBotoes();
            }
            break;
        case 7:
            if (autoclicando) setStatusAc(L"▶ Clicando... " + std::to_wstring((int)lParam));
            break;
        }
        return 0;

    case WM_CTLCOLORSTATIC:
    case WM_CTLCOLORBTN: {
        HDC hdc = (HDC)wParam;
        HWND alvo = (HWND)lParam;
        SetBkColor(hdc, GetSysColor(COLOR_WINDOW));
        if (alvo == GetDlgItem(hwnd, ID_LBL_STATUS))
            SetTextColor(hdc, gravando ? RGB(200, 30, 30) : (repetindo ? RGB(30, 120, 30) : RGB(60, 60, 60)));
        else if (alvo == GetDlgItem(hwnd, ID_LBL_AC_STATUS))
            SetTextColor(hdc, autoclicando ? RGB(30, 120, 30) : RGB(60, 60, 60));
        return (LRESULT)GetSysColorBrush(COLOR_WINDOW);
    }

    case WM_DESTROY: {
        KillTimer(hwnd, ID_TIMER_PONTO);
        pararAutoClick();
        pararGravacao();
        pararRepeticao();

        UnregisterHotKey(hwnd, 1);
        UnregisterHotKey(hwnd, 2);
        UnregisterHotKey(hwnd, 3);
        UnregisterHotKey(hwnd, 4);
        if (g_evParar) CloseHandle(g_evParar);
        DeleteCriticalSection(&cs);
        DeleteObject(g_fonte);
        DeleteObject(g_fonteStatus);
        PostQuitMessage(0);
        return 0;
    }
    }
    return DefWindowProcW(hwnd, msg, wParam, lParam);
}

int WINAPI wWinMain(_In_ HINSTANCE hInst, _In_opt_ HINSTANCE, _In_ PWSTR, _In_ int nShow) {
    HANDLE hMutex = CreateMutexW(NULL, TRUE, L"MimicApp_InstanciaUnica");
    if (GetLastError() == ERROR_ALREADY_EXISTS) {
        HWND outra = FindWindowW(L"MimicApp", NULL);
        if (outra) {
            ShowWindow(outra, SW_RESTORE);
            SetForegroundWindow(outra);
        }
        if (hMutex) CloseHandle(hMutex);
        return 0;
    }

    timeBeginPeriod(1);
    desativarLimiteDeEnergia();

    INITCOMMONCONTROLSEX icc = { sizeof(icc), ICC_TAB_CLASSES };
    InitCommonControlsEx(&icc);

    WNDCLASSEXW wc = {};
    wc.cbSize = sizeof(wc);
    wc.lpfnWndProc = WndProc;
    wc.hInstance = hInst;
    wc.lpszClassName = L"MimicApp";
    wc.hCursor = LoadCursor(NULL, IDC_ARROW);
    wc.hbrBackground = (HBRUSH)(COLOR_WINDOW + 1);
    wc.hIcon = (HICON)LoadImageW(hInst, MAKEINTRESOURCEW(IDI_ICON1), IMAGE_ICON,
        GetSystemMetrics(SM_CXICON), GetSystemMetrics(SM_CYICON), LR_DEFAULTCOLOR);
    wc.hIconSm = (HICON)LoadImageW(hInst, MAKEINTRESOURCEW(IDI_ICON1), IMAGE_ICON,
        GetSystemMetrics(SM_CXSMICON), GetSystemMetrics(SM_CYSMICON), LR_DEFAULTCOLOR);
    RegisterClassExW(&wc);

    DWORD estilo = WS_OVERLAPPED | WS_CAPTION | WS_SYSMENU | WS_MINIMIZEBOX;
    RECT r = { 0, 0, 420, 370 };
    AdjustWindowRect(&r, estilo, FALSE);

    HWND hwnd = CreateWindowW(L"MimicApp", L"Mimic", estilo,
        CW_USEDEFAULT, CW_USEDEFAULT, r.right - r.left, r.bottom - r.top,
        NULL, NULL, hInst, NULL);
    ShowWindow(hwnd, nShow);
    UpdateWindow(hwnd);

    MSG m;
    while (GetMessageW(&m, NULL, 0, 0)) {
        if (!IsDialogMessageW(hwnd, &m)) {
            TranslateMessage(&m);
            DispatchMessageW(&m);
        }
    }

    timeEndPeriod(1);
    if (hMutex) CloseHandle(hMutex);
    return 0;
}