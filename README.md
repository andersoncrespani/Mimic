# Mimic

Gravador de macros de mouse e teclado para Windows. Você grava o que faz e o Mimic repete em loop até você mandar parar.

Feito em C++ puro com a API do Windows (Win32), em um único arquivo de código, sem bibliotecas externas e sem instalador.

## Recursos

- Grava e repete o movimento do mouse, os cliques (esquerdo e direito) e as teclas do teclado
- Repetição em loop infinito ou com um número de repetições definido
- Atalhos globais que funcionam com qualquer janela em foco
- Macros salvas com nome, para carregar depois
- Teclas gravadas por scancode, então a macro segue a posição física das teclas (útil para WASD em layouts diferentes)
- Suporte a câmera de jogos 3D: grava o movimento bruto do mouse (Raw Input), então funciona mesmo quando o jogo trava o cursor
- Interface com abas: Gravar, Macros, Configurações e Sobre
- Um único `.exe`, sem instalação

## Download

Baixe o `Mimic.exe` na página de [Releases](../../releases). Requer Windows 10 (versão 1803 ou mais nova) ou Windows 11, 64 bits.

Cada release traz o hash SHA-256 do arquivo e o link do relatório do VirusTotal, para você conferir a integridade do download.

> **Aviso do Windows:** como o programa não tem assinatura digital, o SmartScreen pode mostrar "O Windows protegeu seu computador". Clique em **Mais informações > Executar assim mesmo**. Alguns antivírus também podem marcar o programa como suspeito (falso positivo), por ele simular mouse e teclado. O código-fonte está aqui para você conferir.

## Como usar

| Atalho | Ação |
|--------|------|
| `F8` | Iniciar/parar gravação |
| `F9` | Iniciar/parar repetição |

1. Aperte `F8`. Há uma contagem de 3 segundos para você ir até a janela desejada.
2. Faça o que quer gravar e aperte `F8` de novo.
3. Aperte `F9` para repetir em loop. Aperte `F9` outra vez para parar.
4. Para guardar a macro, abra a aba **Macros**, digite um nome e clique em **Salvar**. Para usar depois, selecione na lista e clique em **Carregar** (ou dê um duplo clique).

`F8`, `F9` e a tecla Windows não entram na gravação.

### Configurações

| Opção | O que faz |
|-------|-----------|
| Intervalo entre amostras (ms) | De quanto em quanto tempo o Mimic grava e repete (padrão: 10 ms) |
| Repetições | Quantas vezes repetir (0 = infinito) |
| Gravar cliques do mouse | Liga/desliga a gravação dos cliques |
| Gravar teclado | Liga/desliga a gravação das teclas |
| Manter janela sempre no topo | Deixa o Mimic acima das outras janelas |
| Modo relativo | Força o uso do movimento bruto do mouse, útil em câmeras 3D |

## Macros salvas

As macros ficam na pasta `Documentos\Mimic`, uma por arquivo `.mac`. Para compartilhar uma macro, basta enviar o arquivo; quem receber coloca na mesma pasta e ela aparece na lista.

O `.mac` é um arquivo de texto simples:

```
MACRO4 <intervalo_ms> <n_amostras> <n_teclas>
<x> <y> <esquerdo> <direito> <dx> <dy>                (uma linha por amostra)
<indice> <vk> <scancode> <estendida> <pressionada>    (uma linha por evento de tecla)
```

Os formatos antigos (`MACRO1`, `MACRO2` e `MACRO3`) continuam abrindo normalmente.

## Compilar

Testado com o Visual Studio (carga de trabalho **Desenvolvimento para desktop com C++**).

1. Crie um **Projeto Vazio** em C++ e adicione ao projeto os arquivos `main.cpp`, `resource.h`, `Mimic.rc` e `Mimic.ico`.
2. Salve o `main.cpp` como **UTF-8 com assinatura** (para os acentos e símbolos aparecerem corretamente).
3. Em **Propriedades do projeto**, com *Todas as Configurações* e *Todas as Plataformas*:
   - **Vinculador > Sistema > SubSistema**: `Windows (/SUBSYSTEM:WINDOWS)`
   - **C/C++ > Linha de Comando > Opções Adicionais**: `/utf-8`
4. Para distribuir, compile em **Release | x64** e, em **C/C++ > Geração de Código > Biblioteca em Tempo de Execução**, use **Multi-threaded (/MT)**. Assim o `.exe` não depende do Visual C++ Redistributable.
5. O executável sai em `x64\Release\`.

## Como funciona

- **Entrada simulada:** `SendInput`, com teclas enviadas por *scancode* (mais compatível com jogos)
- **Gravação:** amostragem periódica da posição do cursor e do estado de botões e teclas (`GetCursorPos`, `GetAsyncKeyState`)
- **Movimento bruto:** `Raw Input` (`WM_INPUT`), para capturar o movimento mesmo com o cursor travado pelo jogo
- **Atalhos globais:** `RegisterHotKey`
- **Gravação e repetição** rodam em threads separadas, para a interface não travar
- **Precisão de tempo:** cada passo é agendado em horário absoluto, então o atraso de um passo não se acumula nos seguintes

O Mimic não injeta código, não abre outros processos e não lê nem escreve na memória de nenhum programa ou jogo.

## Limitações

- A repetição usa posições da tela: mantenha a janela do jogo no mesmo tamanho, posição e resolução de quando gravou.
- Em câmeras 3D, a repetição não é pixel-perfect, porque pequenas diferenças de tempo mudam o movimento aos poucos. Funciona melhor com ciclos curtos.
- Se o programa-alvo estiver rodando como administrador, abra o Mimic como administrador também. Caso contrário, o Windows descarta a entrada simulada e nada acontece no programa.
- A entrada vai para a janela que estiver em foco: se você trocar de janela durante a repetição, as teclas e cliques vão para a nova janela.
- Não digite senhas ou dados sensíveis durante a gravação: todas as teclas pressionadas, de qualquer janela, ficam salvas no arquivo `.mac` em texto puro.
- O Windows marca a entrada gerada por `SendInput` como simulada, e jogos com anti-cheat podem detectar e punir o uso de macros, mesmo sem nenhuma injeção de código.
- O Windows não pode bloquear a tela nem desligar o monitor durante a repetição.

## Aviso

Use com responsabilidade. Verifique as regras do jogo ou programa antes de usar macros: cada um tem a sua política, e o uso é por sua conta e risco. Este projeto não oferece nenhuma forma de contornar anti-cheats.

## Licença

Distribuído sob a licença MIT. Veja o arquivo [LICENSE](LICENSE) para mais detalhes.
