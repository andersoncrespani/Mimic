#define _CRT_SECURE_NO_WARNINGS
#include <windows.h>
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
// Ativa o visual moderno dos controles (abas, botões) no Visual Studio
#pragma comment(linker, "\"/manifestdependency:type='win32' name='Microsoft.Windows.Common-Controls' version='6.0.0.0' processorArchitecture='*' publicKeyToken='6595b64144ccf1df' language='*'\"")

// Flag do timer de alta resolução (Windows 10 1803+); define caso o SDK não traga
#ifndef CREATE_WAITABLE_TIMER_HIGH_RESOLUTION
#define CREATE_WAITABLE_TIMER_HIGH_RESOLUTION 0x00000002
#endif

// ---------- IDs ----------
enum {
    ID_TAB = 100,
    ID_BTN_GRAVAR, ID_BTN_REPETIR, ID_BTN_LIMPAR,
    ID_LBL_STATUS, ID_LBL_AMOSTRAS, ID_LBL_DICA,
    ID_EDT_INTERVALO, ID_EDT_REPETICOES,
    ID_CHK_CLIQUES, ID_CHK_TECLADO, ID_CHK_TOPO, ID_CHK_RELATIVO,
    ID_LST_MACROS, ID_BTN_CARREGAR, ID_BTN_EXCLUIR, ID_BTN_PASTA,
    ID_EDT_NOME, ID_BTN_SALVAR, ID_LBL_MSG
};

const UINT WM_ATUALIZAR = WM_APP + 1;
const int NUM_PAGINAS = 4;

// Limites das configurações
const UINT INTERVALO_MIN_MS = 5;
const UINT INTERVALO_MAX_MS = 1000;
const UINT REPETICOES_MAX = 1000000;
const int MAX_ITENS_ARQUIVO = 20000000;

// ---------- Dados ----------
struct Amostra {
    int x, y;          // posição do cursor na tela
    int dx, dy;        // movimento bruto do mouse desde a amostra anterior (Raw Input)
    bool esquerdo, direito;
};

// Evento de teclado: a tecla foi apertada/solta no momento da amostra "indice"
struct EventoTecla {
    int indice;
    int vk;            // código virtual (informativo e plano B)
    int scan;          // scancode da tecla física (0 = desconhecido)
    bool ext;          // tecla estendida (setas, Ctrl/Alt direitos, etc.)
    bool pressionada;
};

// Tecla mantida pressionada durante a repetição (para soltar corretamente)
struct TeclaMantida {
    bool ativa;
    int scan;
    bool ext;
};

std::vector<Amostra> gravacao;
std::vector<EventoTecla> eventosTeclas;
CRITICAL_SECTION cs;

std::atomic<bool> gravando(false);
std::atomic<bool> repetindo(false);
std::atomic<int> g_intervalo(10);
std::atomic<int> g_repeticoes(0);
std::atomic<bool> g_cliques(true);
std::atomic<bool> g_teclado(true);
std::atomic<bool> g_relativo(false);
std::atomic<int> g_rawDx(0); // movimento bruto acumulado (preenchido pelo WM_INPUT)
std::atomic<int> g_rawDy(0);
int g_intervaloGravado = 10; // intervalo usado na última gravação (é o que vai no arquivo)

HANDLE hGravar = NULL;
HANDLE hRepetir = NULL;
HANDLE g_evParar = NULL;     // evento que acorda as threads para parar na hora

HWND g_hwnd = NULL;
HWND g_tab = NULL;
std::vector<HWND> paginas[NUM_PAGINAS];
HFONT g_fonte = NULL;
HFONT g_fonteStatus = NULL;

// ---------- Relógio de precisão ----------
// Agenda cada passo em horário absoluto (início + n * intervalo), então o atraso
// de um passo não se acumula nos seguintes. Usa timer de alta resolução e,
// nos últimos microssegundos, espera ativa.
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

    // Espera até o próximo passo. Retorna false se pediram para parar.
    bool aguardar(int ms) {
        LONGLONG passo = freq * ms / 1000;
        proximo += passo;

        for (;;) {
            LARGE_INTEGER agora;
            QueryPerformanceCounter(&agora);
            LONGLONG falta = proximo - agora.QuadPart;

            if (falta <= 0) {
                // se atrasou muito (PC travou), não tenta compensar em rajada
                if (-falta > passo * 4) proximo = agora.QuadPart;
                return true;
            }

            if (falta > freq / 5000) { // mais de 0,2 ms: dorme
                if (timer) {
                    LARGE_INTEGER due;
                    due.QuadPart = -(falta * 10000000LL / freq); // 100 ns, relativo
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
                YieldProcessor(); // últimos microssegundos: espera ativa
            }
        }
    }
};

// ---------- Entrada simulada (SendInput) ----------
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

// ---------- Teclado: layout e scancodes ----------
// Layout de teclado da janela que está em foco (é ele que gera os códigos virtuais)
HKL layoutDaJanelaAtiva() {
    HWND fg = GetForegroundWindow();
    DWORD tid = fg ? GetWindowThreadProcessId(fg, NULL) : 0;
    HKL h = GetKeyboardLayout(tid); // tid 0 = thread atual
    return h ? h : GetKeyboardLayout(0);
}

// Converte código virtual em scancode da tecla física, usando o layout informado
void vkParaScan(int vk, HKL hkl, int& scan, bool& ext) {
    UINT s = MapVirtualKeyExW((UINT)vk, MAPVK_VK_TO_VSC_EX, hkl);
    if (s != 0 && (s & 0xFF00) != 0xE100) { // E1 (Pause) fica sem scancode: usa o vk
        scan = (int)(s & 0xFF);
        ext = ((s & 0xFF00) == 0xE000);
    }
    else {
        scan = 0;
        ext = false;
    }
}

// Envia a tecla física (scancode), que é o que os jogos costumam ler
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

// Solta todas as teclas que ficaram pressionadas
void soltarTeclas(TeclaMantida(&mantidas)[256]) {
    for (int vk = 0; vk < 256; vk++) {
        if (mantidas[vk].ativa) {
            enviarTecla(vk, mantidas[vk].scan, mantidas[vk].ext, false);
            mantidas[vk].ativa = false;
        }
    }
}

// Teclas que nunca são gravadas
bool teclaIgnorada(int vk) {
    switch (vk) {
    case VK_SHIFT:      // versões genéricas: gravamos só as esquerda/direita
    case VK_CONTROL:
    case VK_MENU:
    case VK_LWIN:       // evita abrir o menu Iniciar no meio da macro
    case VK_RWIN:
    case VK_SLEEP:
    case VK_F8:         // atalhos do próprio app
    case VK_F9:
    case VK_PROCESSKEY:
    case VK_PACKET:
        return true;
    }
    return false;
}

// ---------- Utilidades ----------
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

void setAmostras(const std::wstring& texto) {
    SetDlgItemTextW(g_hwnd, ID_LBL_AMOSTRAS, texto.c_str());
}

void mensagem(const std::wstring& texto) {
    SetDlgItemTextW(g_hwnd, ID_LBL_MSG, texto.c_str());
}

size_t tamanhoGravacao() {
    EnterCriticalSection(&cs);
    size_t n = gravacao.size();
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
}

void lerConfiguracoes() {
    UINT intervalo = GetDlgItemInt(g_hwnd, ID_EDT_INTERVALO, NULL, FALSE);
    if (intervalo < INTERVALO_MIN_MS) intervalo = INTERVALO_MIN_MS;
    if (intervalo > INTERVALO_MAX_MS) intervalo = INTERVALO_MAX_MS;
    SetDlgItemInt(g_hwnd, ID_EDT_INTERVALO, intervalo, FALSE); // mostra o valor realmente usado
    g_intervalo = (int)intervalo;

    UINT repeticoes = GetDlgItemInt(g_hwnd, ID_EDT_REPETICOES, NULL, FALSE);
    if (repeticoes > REPETICOES_MAX) repeticoes = REPETICOES_MAX;
    SetDlgItemInt(g_hwnd, ID_EDT_REPETICOES, repeticoes, FALSE);
    g_repeticoes = (int)repeticoes;

    g_cliques = (IsDlgButtonChecked(g_hwnd, ID_CHK_CLIQUES) == BST_CHECKED);
    g_teclado = (IsDlgButtonChecked(g_hwnd, ID_CHK_TECLADO) == BST_CHECKED);
    g_relativo = (IsDlgButtonChecked(g_hwnd, ID_CHK_RELATIVO) == BST_CHECKED);
}

// Raw Input do mouse: só fica ligado enquanto grava
void registrarRawInput(bool ligar) {
    RAWINPUTDEVICE rid = {};
    rid.usUsagePage = 0x01; // desktop genérico
    rid.usUsage = 0x02;     // mouse
    rid.dwFlags = ligar ? RIDEV_INPUTSINK : RIDEV_REMOVE;
    rid.hwndTarget = ligar ? g_hwnd : NULL;
    RegisterRawInputDevices(&rid, 1, sizeof(rid));
}

// Evita que o Windows limite o Mimic quando está minimizado (economia de energia)
void desativarLimiteDeEnergia() {
    PROCESS_POWER_THROTTLING_STATE st = {};
    st.Version = PROCESS_POWER_THROTTLING_CURRENT_VERSION;
    st.ControlMask = PROCESS_POWER_THROTTLING_EXECUTION_SPEED;
#ifdef PROCESS_POWER_THROTTLING_IGNORE_TIMER_RESOLUTION
    st.ControlMask |= PROCESS_POWER_THROTTLING_IGNORE_TIMER_RESOLUTION;
#endif
    st.StateMask = 0; // 0 = não limitar
    SetProcessInformation(GetCurrentProcess(), ProcessPowerThrottling, &st, sizeof(st));
}

// ---------- Threads ----------
DWORD WINAPI threadGravar(LPVOID) {
    SetThreadPriority(GetCurrentThread(), THREAD_PRIORITY_ABOVE_NORMAL);

    // contagem regressiva de 3 segundos (pode ser interrompida)
    for (int i = 0; i < 30 && gravando; i++) {
        if (i % 10 == 0) PostMessageW(g_hwnd, WM_ATUALIZAR, 1, 3 - i / 10);
        if (WaitForSingleObject(g_evParar, 100) == WAIT_OBJECT_0) break;
    }
    if (!gravando) return 0;

    const int intervalo = g_intervalo;
    const bool teclado = g_teclado;
    const bool cliques = g_cliques;

    // lista das teclas monitoradas (calculada uma vez só)
    std::vector<int> monitoradas;
    bool estadoAnt[256] = {};
    int scanAtivo[256] = {};   // scancode usado quando a tecla foi apertada
    bool extAtivo[256] = {};
    if (teclado) {
        for (int vk = 8; vk < 255; vk++) {
            if (teclaIgnorada(vk)) continue;
            monitoradas.push_back(vk);
            // estado inicial: teclas já pressionadas agora não contam como "novas"
            estadoAnt[vk] = (GetAsyncKeyState(vk) & 0x8000) != 0;
        }
    }

    // descarta o movimento bruto acumulado durante a contagem regressiva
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
        a.dx = g_rawDx.exchange(0); // movimento bruto desde a amostra anterior
        a.dy = g_rawDy.exchange(0);
        a.esquerdo = cliques && (GetAsyncKeyState(VK_LBUTTON) & 0x8000) != 0;
        a.direito = cliques && (GetAsyncKeyState(VK_RBUTTON) & 0x8000) != 0;

        // detecta teclas apertadas/soltas desde a última amostra
        novos.clear();
        HKL hkl = NULL; // layout da janela em foco, calculado só se houver mudança
        for (int vk : monitoradas) {
            bool atual = (GetAsyncKeyState(vk) & 0x8000) != 0;
            if (atual != estadoAnt[vk]) {
                estadoAnt[vk] = atual;

                // aperto: descobre o scancode físico; soltura: reaproveita o do aperto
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

        if (!relogio.aguardar(intervalo)) break;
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

    const int intervalo = g_intervalo;
    const int total = g_repeticoes;
    const bool relativo = g_relativo;

    bool esq = false, dir = false;
    TeclaMantida mantidas[256] = {};
    int ciclo = 0;

    Relogio relogio;

    while (repetindo && (total == 0 || ciclo < total)) {
        size_t j = 0; // próximo evento de teclado a enviar

        for (size_t i = 0; i < copia.size(); i++) {
            if (!repetindo) break;
            const Amostra& a = copia[i];

            // teclas desta amostra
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
                // primeira amostra: posiciona o cursor no ponto de partida
                moverAbsoluto(a.x, a.y);
            }
            else {
                const Amostra& ant = copia[i - 1];
                bool temDelta = (a.dx != 0 || a.dy != 0);
                // cursor (quase) parado na tela mas mouse se mexendo = o jogo travou o cursor (ex.: câmera)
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

            if (!relogio.aguardar(intervalo)) break;
        }

        soltarTeclas(mantidas); // não deixa tecla presa entre um ciclo e outro
        if (!repetindo) break;

        ciclo++;
        PostMessageW(g_hwnd, WM_ATUALIZAR, 4, ciclo);
    }

    atualizarCliques(false, false, esq, dir); // solta botões presos
    soltarTeclas(mantidas);
    repetindo = false;
    PostMessageW(g_hwnd, WM_ATUALIZAR, 5, 0);
    return 0;
}

// ---------- Controle de estado ----------
void pararGravacao() {
    if (!gravando && !hGravar) return;
    gravando = false;
    SetEvent(g_evParar);   // acorda a thread na hora
    esperar(hGravar);
    ResetEvent(g_evParar);
    registrarRawInput(false);

    EnterCriticalSection(&cs);
    // remove cliques do final (o clique no botão de parar)
    while (!gravacao.empty() && (gravacao.back().esquerdo || gravacao.back().direito))
        gravacao.pop_back();
    // descarta eventos de teclado que ficaram além do fim da gravação
    while (!eventosTeclas.empty() && eventosTeclas.back().indice >= (int)gravacao.size())
        eventosTeclas.pop_back();
    LeaveCriticalSection(&cs);
}

void pararRepeticao() {
    if (!repetindo && !hRepetir) return;
    repetindo = false;
    SetEvent(g_evParar);   // acorda a thread na hora
    esperar(hRepetir);
    ResetEvent(g_evParar);
}

void alternarGravacao() {
    if (gravando) {
        pararGravacao();
        setStatus(L"Parado");
        setAmostras(textoContagem());
    }
    else {
        pararRepeticao();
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
    }
    atualizarBotoes();
}

void alternarRepeticao() {
    if (repetindo) {
        pararRepeticao();
        setStatus(L"Parado");
    }
    else {
        if (gravando) {
            pararGravacao();
            setAmostras(textoContagem());
        }
        if (tamanhoGravacao() == 0) {
            setStatus(L"Nada gravado ainda");
            atualizarBotoes();
            return;
        }
        pararRepeticao(); // garante que a thread anterior foi finalizada
        lerConfiguracoes();
        repetindo = true;
        setStatus(L"▶ Repetindo...");
        hRepetir = CreateThread(NULL, 0, threadRepetir, NULL, 0, NULL);
    }
    atualizarBotoes();
}

// ---------- Macros salvas ----------
std::wstring pastaMacros() {
    wchar_t perfil[MAX_PATH] = {};
    GetEnvironmentVariableW(L"USERPROFILE", perfil, MAX_PATH);
    std::wstring base = std::wstring(perfil) + L"\\Documents\\";
    std::wstring nova = base + L"Mimic";
    std::wstring antiga = base + L"MacroMouse";

    // migra a pasta antiga (nome anterior do app), se existir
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

bool nomeSelecionado(std::wstring& nome) {
    HWND lb = GetDlgItem(g_hwnd, ID_LST_MACROS);
    int i = (int)SendMessageW(lb, LB_GETCURSEL, 0, 0);
    if (i == LB_ERR) return false;
    wchar_t buf[MAX_PATH] = {};
    SendMessageW(lb, LB_GETTEXT, i, (LPARAM)buf);
    nome = buf;
    return true;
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

    pararGravacao();
    pararRepeticao();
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
    bool v1 = (strcmp(tag, "MACRO1") == 0); // só mouse (posição)
    bool v2 = (strcmp(tag, "MACRO2") == 0); // mouse + teclado
    bool v3 = (strcmp(tag, "MACRO3") == 0); // mouse + teclado + movimento bruto
    bool v4 = (strcmp(tag, "MACRO4") == 0); // + scancode das teclas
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

        HKL hklLocal = GetKeyboardLayout(0); // usado só nos formatos antigos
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
                // macros antigas não têm scancode: usa o layout deste PC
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

    // macros antigas não têm movimento bruto: usa a diferença entre posições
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

    // volta para a aba Gravar, pronta para o F9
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

// ---------- Interface ----------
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

void criarInterface() {
    // Fonte padrão do sistema
    NONCLIENTMETRICSW ncm = {};
    ncm.cbSize = sizeof(ncm);
    SystemParametersInfoW(SPI_GETNONCLIENTMETRICS, sizeof(ncm), &ncm, 0);
    g_fonte = CreateFontIndirectW(&ncm.lfMessageFont);
    g_fonteStatus = CreateFontW(26, 0, 0, 0, FW_BOLD, FALSE, FALSE, FALSE, DEFAULT_CHARSET,
        OUT_DEFAULT_PRECIS, CLIP_DEFAULT_PRECIS, CLEARTYPE_QUALITY,
        DEFAULT_PITCH | FF_DONTCARE, L"Segoe UI");

    // Abas
    g_tab = CreateWindowExW(0, WC_TABCONTROLW, L"", WS_CHILD | WS_VISIBLE | WS_CLIPSIBLINGS,
        10, 10, 400, 300, g_hwnd, (HMENU)ID_TAB, GetModuleHandleW(NULL), NULL);
    const wchar_t* titulos[] = { L"Gravar", L"Macros", L"Configurações", L"Sobre" };
    for (int i = 0; i < NUM_PAGINAS; i++) {
        TCITEMW item = {};
        item.mask = TCIF_TEXT;
        item.pszText = (LPWSTR)titulos[i];
        SendMessageW(g_tab, TCM_INSERTITEMW, i, (LPARAM)&item);
    }

    // ----- Aba 0: Gravar -----
    criar(0, L"STATIC", L"Parado", WS_VISIBLE | SS_CENTER, 0, 30, 55, 360, 36, ID_LBL_STATUS);
    criar(0, L"STATIC", L"Amostras: 0  •  Teclas: 0", WS_VISIBLE | SS_CENTER, 0, 30, 100, 360, 20, ID_LBL_AMOSTRAS);
    criar(0, L"BUTTON", L"●  Gravar (F8)", WS_VISIBLE | WS_TABSTOP | BS_PUSHBUTTON, 0, 30, 140, 175, 44, ID_BTN_GRAVAR);
    criar(0, L"BUTTON", L"▶  Repetir (F9)", WS_VISIBLE | WS_TABSTOP | BS_PUSHBUTTON, 0, 215, 140, 175, 44, ID_BTN_REPETIR);
    criar(0, L"BUTTON", L"Limpar gravação", WS_VISIBLE | WS_TABSTOP | BS_PUSHBUTTON, 0, 30, 196, 175, 30, ID_BTN_LIMPAR);
    criar(0, L"STATIC", L"Atalhos globais: F8 grava/para  •  F9 repete/para", WS_VISIBLE | SS_CENTER, 0, 30, 250, 360, 20, ID_LBL_DICA);

    // ----- Aba 1: Macros -----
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

    // ----- Aba 2: Configurações -----
    criar(2, L"STATIC", L"Intervalo entre amostras (ms):", SS_LEFT, 0, 30, 68, 220, 20, 0);
    criar(2, L"EDIT", L"10", WS_TABSTOP | ES_NUMBER | ES_CENTER, WS_EX_CLIENTEDGE, 260, 64, 80, 24, ID_EDT_INTERVALO);
    criar(2, L"STATIC", L"Repetições (0 = infinito):", SS_LEFT, 0, 30, 103, 220, 20, 0);
    criar(2, L"EDIT", L"0", WS_TABSTOP | ES_NUMBER | ES_CENTER, WS_EX_CLIENTEDGE, 260, 99, 80, 24, ID_EDT_REPETICOES);
    criar(2, L"BUTTON", L"Gravar cliques do mouse", WS_TABSTOP | BS_AUTOCHECKBOX, 0, 30, 140, 340, 22, ID_CHK_CLIQUES);
    criar(2, L"BUTTON", L"Gravar teclado", WS_TABSTOP | BS_AUTOCHECKBOX, 0, 30, 168, 340, 22, ID_CHK_TECLADO);
    criar(2, L"BUTTON", L"Manter janela sempre no topo", WS_TABSTOP | BS_AUTOCHECKBOX, 0, 30, 196, 340, 22, ID_CHK_TOPO);
    criar(2, L"BUTTON", L"Modo relativo (forçar movimento bruto, câmeras 3D)", WS_TABSTOP | BS_AUTOCHECKBOX, 0, 30, 224, 360, 22, ID_CHK_RELATIVO);
    SendDlgItemMessageW(g_hwnd, ID_EDT_INTERVALO, EM_LIMITTEXT, 4, 0);
    SendDlgItemMessageW(g_hwnd, ID_EDT_REPETICOES, EM_LIMITTEXT, 7, 0);
    CheckDlgButton(g_hwnd, ID_CHK_CLIQUES, BST_CHECKED);
    CheckDlgButton(g_hwnd, ID_CHK_TECLADO, BST_CHECKED);

    // ----- Aba 3: Sobre -----
    criar(3, L"STATIC",
        L"Mimic\n\n"
        L"Grava o movimento do mouse, os cliques e as teclas do teclado e repete em loop até você parar.\n\n"
        L"F8  →  iniciar/parar gravação\n"
        L"F9  →  iniciar/parar repetição\n"
        L"(F8, F9 e a tecla Windows não entram na gravação)\n\n"
        L"As macros salvas ficam em Documentos\\Mimic.\n\n"
        L"Dica: se o jogo estiver como administrador, abra este programa como administrador também.",
        SS_LEFT, 0, 30, 60, 360, 220, 0);

    EnumChildWindows(g_hwnd, aplicarFonte, (LPARAM)g_fonte);
    SendDlgItemMessageW(g_hwnd, ID_LBL_STATUS, WM_SETFONT, (WPARAM)g_fonteStatus, TRUE);

    atualizarLista();
    mostrarPagina(0);
}

LRESULT CALLBACK WndProc(HWND hwnd, UINT msg, WPARAM wParam, LPARAM lParam) {
    switch (msg) {
    case WM_CREATE: {
        g_hwnd = hwnd;
        InitializeCriticalSection(&cs);
        g_evParar = CreateEventW(NULL, TRUE, FALSE, NULL); // manual-reset

        // MOD_NOREPEAT: segurar a tecla não dispara o atalho várias vezes
        bool okF8 = RegisterHotKey(hwnd, 1, MOD_NOREPEAT, VK_F8) != 0;
        bool okF9 = RegisterHotKey(hwnd, 2, MOD_NOREPEAT, VK_F9) != 0;

        criarInterface();

        if (!okF8 || !okF9)
            setStatus(L"⚠ F8/F9 em uso por outro programa");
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
        break; // segue para o DefWindowProc (necessário no WM_INPUT)

    case WM_NOTIFY: {
        NMHDR* nm = (NMHDR*)lParam;
        if (nm->idFrom == ID_TAB && nm->code == TCN_SELCHANGE)
            mostrarPagina(TabCtrl_GetCurSel(g_tab));
        return 0;
    }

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
        return 0;

    case WM_ATUALIZAR:
        switch (wParam) {
        case 1: setStatus(L"Começando em " + std::to_wstring((int)lParam) + L"..."); break;
        case 2: setStatus(L"● Gravando"); break;
        case 3: setAmostras(textoContagem()); break;
        case 4: if (repetindo) setStatus(L"▶ Repetindo (ciclo " + std::to_wstring((int)lParam) + L")"); break;
        case 5:
            // ignora mensagem atrasada de uma repetição antiga se já há outra rodando
            if (!repetindo) {
                esperar(hRepetir);
                setStatus(L"Parado");
                atualizarBotoes();
            }
            break;
        }
        return 0;

    case WM_CTLCOLORSTATIC:
    case WM_CTLCOLORBTN: {
        // fundo branco para combinar com o corpo das abas
        HDC hdc = (HDC)wParam;
        SetBkColor(hdc, GetSysColor(COLOR_WINDOW));
        if ((HWND)lParam == GetDlgItem(hwnd, ID_LBL_STATUS))
            SetTextColor(hdc, gravando ? RGB(200, 30, 30) : (repetindo ? RGB(30, 120, 30) : RGB(60, 60, 60)));
        return (LRESULT)GetSysColorBrush(COLOR_WINDOW);
    }

    case WM_DESTROY: {
        pararGravacao();   // também desliga o Raw Input
        pararRepeticao();

        UnregisterHotKey(hwnd, 1);
        UnregisterHotKey(hwnd, 2);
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
    // Só uma cópia do Mimic por vez (senão as duas disputam os atalhos F8/F9)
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
    // ícone grande (barra de tarefas, Alt+Tab) e pequeno (canto da janela)
    wc.hIcon = (HICON)LoadImageW(hInst, MAKEINTRESOURCEW(IDI_ICON1), IMAGE_ICON,
        GetSystemMetrics(SM_CXICON), GetSystemMetrics(SM_CYICON), LR_DEFAULTCOLOR);
    wc.hIconSm = (HICON)LoadImageW(hInst, MAKEINTRESOURCEW(IDI_ICON1), IMAGE_ICON,
        GetSystemMetrics(SM_CXSMICON), GetSystemMetrics(SM_CYSMICON), LR_DEFAULTCOLOR);
    RegisterClassExW(&wc);

    DWORD estilo = WS_OVERLAPPED | WS_CAPTION | WS_SYSMENU | WS_MINIMIZEBOX;
    RECT r = { 0, 0, 420, 320 };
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

    if (hMutex) CloseHandle(hMutex);
    return 0;
}