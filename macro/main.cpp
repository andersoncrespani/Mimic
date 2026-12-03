#define _CRT_SECURE_NO_WARNINGS
#include <windows.h>
#include <commctrl.h>
#include <shellapi.h>
#include <atomic>
#include <cstdio>
#include <string>
#include <vector>

#pragma comment(lib, "comctl32.lib")
// Ativa o visual moderno dos controles (abas, botões) no Visual Studio
#pragma comment(linker, "\"/manifestdependency:type='win32' name='Microsoft.Windows.Common-Controls' version='6.0.0.0' processorArchitecture='*' publicKeyToken='6595b64144ccf1df' language='*'\"")

// ---------- IDs ----------
enum {
    ID_TAB = 100,
    ID_BTN_GRAVAR, ID_BTN_REPETIR, ID_BTN_LIMPAR,
    ID_LBL_STATUS, ID_LBL_AMOSTRAS, ID_LBL_DICA,
    ID_EDT_INTERVALO, ID_EDT_REPETICOES,
    ID_CHK_CLIQUES, ID_CHK_TOPO, ID_CHK_RELATIVO,
    ID_LST_MACROS, ID_BTN_CARREGAR, ID_BTN_EXCLUIR, ID_BTN_PASTA,
    ID_EDT_NOME, ID_BTN_SALVAR, ID_LBL_MSG
};

const UINT WM_ATUALIZAR = WM_APP + 1;
const int NUM_PAGINAS = 4;

// ---------- Dados ----------
struct Amostra {
    int x, y;
    bool esquerdo, direito;
};

std::vector<Amostra> gravacao;
CRITICAL_SECTION cs;

std::atomic<bool> gravando(false);
std::atomic<bool> repetindo(false);
std::atomic<int> g_intervalo(10);
std::atomic<int> g_repeticoes(0);
std::atomic<bool> g_cliques(true);
std::atomic<bool> g_relativo(false);
int g_intervaloGravado = 10; // intervalo usado na última gravação (é o que vai no arquivo)

HANDLE hGravar = NULL;
HANDLE hRepetir = NULL;

HWND g_hwnd = NULL;
HWND g_tab = NULL;
std::vector<HWND> paginas[NUM_PAGINAS];
HFONT g_fonte = NULL;
HFONT g_fonteStatus = NULL;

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

void atualizarBotoes() {
    SetDlgItemTextW(g_hwnd, ID_BTN_GRAVAR,
        gravando ? L"■  Parar gravação (F8)" : L"●  Gravar (F8)");
    SetDlgItemTextW(g_hwnd, ID_BTN_REPETIR,
        repetindo ? L"■  Parar repetição (F9)" : L"▶  Repetir (F9)");
}

void lerConfiguracoes() {
    int intervalo = (int)GetDlgItemInt(g_hwnd, ID_EDT_INTERVALO, NULL, FALSE);
    if (intervalo < 1) intervalo = 1;
    g_intervalo = intervalo;
    g_repeticoes = (int)GetDlgItemInt(g_hwnd, ID_EDT_REPETICOES, NULL, FALSE);
    g_cliques = (IsDlgButtonChecked(g_hwnd, ID_CHK_CLIQUES) == BST_CHECKED);
    g_relativo = (IsDlgButtonChecked(g_hwnd, ID_CHK_RELATIVO) == BST_CHECKED);
}

// ---------- Threads ----------
DWORD WINAPI threadGravar(LPVOID) {
    // contagem regressiva de 3 segundos
    for (int i = 0; i < 30 && gravando; i++) {
        if (i % 10 == 0) PostMessageW(g_hwnd, WM_ATUALIZAR, 1, 3 - i / 10);
        Sleep(100);
    }
    if (!gravando) return 0;

    PostMessageW(g_hwnd, WM_ATUALIZAR, 2, 0);

    while (gravando) {
        POINT p;
        GetCursorPos(&p);

        Amostra a;
        a.x = p.x;
        a.y = p.y;
        a.esquerdo = g_cliques && (GetAsyncKeyState(VK_LBUTTON) & 0x8000) != 0;
        a.direito = g_cliques && (GetAsyncKeyState(VK_RBUTTON) & 0x8000) != 0;

        EnterCriticalSection(&cs);
        gravacao.push_back(a);
        size_t n = gravacao.size();
        LeaveCriticalSection(&cs);

        if (n % 20 == 0) PostMessageW(g_hwnd, WM_ATUALIZAR, 3, (LPARAM)n);
        Sleep(g_intervalo);
    }
    return 0;
}

DWORD WINAPI threadRepetir(LPVOID) {
    std::vector<Amostra> copia;
    EnterCriticalSection(&cs);
    copia = gravacao;
    LeaveCriticalSection(&cs);

    bool esq = false, dir = false;
    int ciclo = 0;
    int total = g_repeticoes;
    bool relativo = g_relativo;

    while (repetindo && (total == 0 || ciclo < total)) {
        bool primeiro = true;
        int px = 0, py = 0;

        for (const Amostra& a : copia) {
            if (!repetindo) break;

            if (relativo && !primeiro)
                moverRelativo(a.x - px, a.y - py);
            else
                moverAbsoluto(a.x, a.y);

            primeiro = false;
            px = a.x;
            py = a.y;

            atualizarCliques(a.esquerdo, a.direito, esq, dir);
            Sleep(g_intervalo);
        }
        ciclo++;
        PostMessageW(g_hwnd, WM_ATUALIZAR, 4, ciclo);
    }

    atualizarCliques(false, false, esq, dir); // solta botões presos
    repetindo = false;
    PostMessageW(g_hwnd, WM_ATUALIZAR, 5, 0);
    return 0;
}

// ---------- Controle de estado ----------
void pararGravacao() {
    if (!gravando && !hGravar) return;
    gravando = false;
    esperar(hGravar);

    // remove cliques do final (o clique no botão de parar)
    EnterCriticalSection(&cs);
    while (!gravacao.empty() && (gravacao.back().esquerdo || gravacao.back().direito))
        gravacao.pop_back();
    LeaveCriticalSection(&cs);
}

void pararRepeticao() {
    if (!repetindo && !hRepetir) return;
    repetindo = false;
    esperar(hRepetir);
}

void alternarGravacao() {
    if (gravando) {
        pararGravacao();
        setStatus(L"Parado");
        setAmostras(L"Amostras gravadas: " + std::to_wstring(tamanhoGravacao()));
    }
    else {
        pararRepeticao();
        lerConfiguracoes();
        g_intervaloGravado = g_intervalo;
        EnterCriticalSection(&cs);
        gravacao.clear();
        LeaveCriticalSection(&cs);
        setAmostras(L"Amostras gravadas: 0");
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
            setAmostras(L"Amostras gravadas: " + std::to_wstring(tamanhoGravacao()));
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
    std::wstring pasta = std::wstring(perfil) + L"\\Documents\\MacroMouse";
    CreateDirectoryW(pasta.c_str(), NULL);
    return pasta;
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
        if (MessageBoxW(g_hwnd, pergunta.c_str(), L"Macro de Mouse", MB_YESNO | MB_ICONQUESTION) != IDYES)
            return;
    }

    FILE* f = _wfopen(caminho.c_str(), L"w");
    if (!f) {
        mensagem(L"Não foi possível salvar o arquivo.");
        return;
    }

    fprintf(f, "MACRO1 %d\n", g_intervaloGravado);
    EnterCriticalSection(&cs);
    for (const Amostra& a : gravacao)
        fprintf(f, "%d %d %d %d\n", a.x, a.y, a.esquerdo ? 1 : 0, a.direito ? 1 : 0);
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

    int intervalo = 10;
    if (fscanf(f, "MACRO1 %d", &intervalo) != 1) {
        fclose(f);
        mensagem(L"Arquivo de macro inválido.");
        return;
    }

    std::vector<Amostra> nova;
    int x, y, e, d;
    while (fscanf(f, "%d %d %d %d", &x, &y, &e, &d) == 4) {
        Amostra a;
        a.x = x;
        a.y = y;
        a.esquerdo = (e != 0);
        a.direito = (d != 0);
        nova.push_back(a);
    }
    fclose(f);

    if (nova.empty()) {
        mensagem(L"A macro está vazia.");
        return;
    }
    if (intervalo < 1) intervalo = 1;

    EnterCriticalSection(&cs);
    gravacao = nova;
    LeaveCriticalSection(&cs);

    g_intervaloGravado = intervalo;
    SetDlgItemInt(g_hwnd, ID_EDT_INTERVALO, intervalo, FALSE);
    SetDlgItemTextW(g_hwnd, ID_EDT_NOME, nome.c_str());

    setAmostras(L"Amostras gravadas: " + std::to_wstring(nova.size()));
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
    if (MessageBoxW(g_hwnd, pergunta.c_str(), L"Macro de Mouse", MB_YESNO | MB_ICONWARNING) != IDYES)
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
    criar(0, L"STATIC", L"Amostras gravadas: 0", WS_VISIBLE | SS_CENTER, 0, 30, 100, 360, 20, ID_LBL_AMOSTRAS);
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
    criar(2, L"BUTTON", L"Gravar cliques do mouse", WS_TABSTOP | BS_AUTOCHECKBOX, 0, 30, 145, 340, 22, ID_CHK_CLIQUES);
    criar(2, L"BUTTON", L"Manter janela sempre no topo", WS_TABSTOP | BS_AUTOCHECKBOX, 0, 30, 175, 340, 22, ID_CHK_TOPO);
    criar(2, L"BUTTON", L"Modo relativo (jogos que ignoram posição absoluta)", WS_TABSTOP | BS_AUTOCHECKBOX, 0, 30, 205, 360, 22, ID_CHK_RELATIVO);
    CheckDlgButton(g_hwnd, ID_CHK_CLIQUES, BST_CHECKED);

    // ----- Aba 3: Sobre -----
    criar(3, L"STATIC",
        L"Macro de Mouse\n\n"
        L"Grava o movimento e os cliques do mouse e repete em loop até você parar.\n\n"
        L"F8  →  iniciar/parar gravação\n"
        L"F9  →  iniciar/parar repetição\n\n"
        L"As macros salvas ficam em Documentos\\MacroMouse.\n\n"
        L"Dica: se o jogo estiver como administrador, abra este programa como administrador também.",
        SS_LEFT, 0, 30, 60, 360, 220, 0);

    EnumChildWindows(g_hwnd, aplicarFonte, (LPARAM)g_fonte);
    SendDlgItemMessageW(g_hwnd, ID_LBL_STATUS, WM_SETFONT, (WPARAM)g_fonteStatus, TRUE);

    atualizarLista();
    mostrarPagina(0);
}

LRESULT CALLBACK WndProc(HWND hwnd, UINT msg, WPARAM wParam, LPARAM lParam) {
    switch (msg) {
    case WM_CREATE:
        g_hwnd = hwnd;
        InitializeCriticalSection(&cs);
        RegisterHotKey(hwnd, 1, 0, VK_F8);
        RegisterHotKey(hwnd, 2, 0, VK_F9);
        criarInterface();
        return 0;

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
                LeaveCriticalSection(&cs);
                setAmostras(L"Amostras gravadas: 0");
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
        case 3: setAmostras(L"Amostras gravadas: " + std::to_wstring((long long)lParam)); break;
        case 4: if (repetindo) setStatus(L"▶ Repetindo (ciclo " + std::to_wstring((int)lParam) + L")"); break;
        case 5:
            esperar(hRepetir);
            setStatus(L"Parado");
            atualizarBotoes();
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

    case WM_DESTROY:
        pararGravacao();
        pararRepeticao();
        UnregisterHotKey(hwnd, 1);
        UnregisterHotKey(hwnd, 2);
        DeleteCriticalSection(&cs);
        DeleteObject(g_fonte);
        DeleteObject(g_fonteStatus);
        PostQuitMessage(0);
        return 0;
    }
    return DefWindowProcW(hwnd, msg, wParam, lParam);
}

int WINAPI wWinMain(_In_ HINSTANCE hInst, _In_opt_ HINSTANCE, _In_ PWSTR, _In_ int nShow) {
    INITCOMMONCONTROLSEX icc = { sizeof(icc), ICC_TAB_CLASSES };
    InitCommonControlsEx(&icc);

    WNDCLASSW wc = {};
    wc.lpfnWndProc = WndProc;
    wc.hInstance = hInst;
    wc.lpszClassName = L"MacroMouseApp";
    wc.hCursor = LoadCursor(NULL, IDC_ARROW);
    wc.hbrBackground = (HBRUSH)(COLOR_WINDOW + 1);
    RegisterClassW(&wc);

    DWORD estilo = WS_OVERLAPPED | WS_CAPTION | WS_SYSMENU | WS_MINIMIZEBOX;
    RECT r = { 0, 0, 420, 320 };
    AdjustWindowRect(&r, estilo, FALSE);

    HWND hwnd = CreateWindowW(L"MacroMouseApp", L"Macro de Mouse", estilo,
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
    return 0;
}