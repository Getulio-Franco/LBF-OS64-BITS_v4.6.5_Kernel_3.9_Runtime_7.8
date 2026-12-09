/* ============================================================================
   LBF DISK MANAGER v1.3
   Gerenciador de Unidades de Disco
   
   ---------------------------------------------------------------------------
   NOVIDADES v1.3
   ---------------------------------------------------------------------------
   [FIX 1] ARRANQUE SO LE C:. A versao anterior lia as tres unidades ao
           abrir. Com um pendrive cheio de 57 GB isso percorria a FAT
           inteira e demorava minutos, prendendo a abertura do software.
           Agora so o SATA e lido no arranque (rapido). O USB fica marcado
           como "nao lida" e so e activado quando o utilizador carrega em D.
   
   [FIX 2] SO C: E D: visiveis. O terceiro slot (E:) continua na estrutura
           para quando houver suporte a dois pendrives, mas nao aparece
           na tabela nem tem botao.
   
   [FIX 3] TOOLBAR PREENCHIDO. Larguras calculadas para ocupar a linha,
           com RELATORIO e LIMPAR ancorados a direita. O botao LIMPAR
           voltou ao topo (texto curto, cabe).
   
   [FIX 4] OVERLAY DE ESPERA. Antes de qualquer operacao demorada
           desenhamos "LENDO DISCO AGUARDE" por cima da janela e
           forcamos dois flips, para o utilizador ver que nao travou.
           Mesmo padrao dos jogos em pausa.
   
   ---------------------------------------------------------------------------
   INTERFACE COM O KERNEL
   
   Usa apenas sys_disk_info(dev, out) — SC2, sem modo. A syscall conta
   sempre os clusters, por isso cada leitura de USB pode demorar.
   Daí a importancia do arranque lazy e do overlay.
   
   Atalhos: C D unidade | M montar | S espaco | B bus | T teste
            N inventario | A todas | R relatorio | L limpar | F5 actualizar
   ============================================================================ */

#include "sdk/libgui.h"
#include "../system/graphics.h"
#include "../gui/wm.h"
#include "../system/string.h"
#include "../system/liblib.h"
#include "../system/sysutils.h"
#include "components/TOS_IPC.h"

void gui_draw_form(TForm* form);
void gui_render_form(TForm* form);
extern void events_process_mouse(int x, int y, int pressed, int button);
extern void* g_focused_control;

/* ============================================================================
   [1] IDENTIDADE E LAYOUT
============================================================================ */

#define APP_NAME   "LBF Disk Manager"
#define APP_VER    "v1.3"
#define APP_TITLE  "LBF Disk Manager v1.3 - Gerenciador de Unidades de Disco"
#define APP_SHORT  "Disk Manager v1.3"
#define BUILD_TAG  "DISK-SYS98"

#define WIN_W      940
#define WIN_H      800

#define MSG_LEN    256
#define N_DEV      3      /* slots na estrutura (E: reservado) */
#define N_VIS      2      /* unidades mostradas: C: e D: */
#define HIST_LEN   40

#define CLICK_COOLDOWN 8
#define CLICK_QUIET    3
#define K_F5           133

#define LY_TOOLBAR  38
#define TOOLBAR_H   28
#define LY_SEC1     78
#define LY_CARDS    96
#define CARDS_H     66
#define LY_SEC2     176
#define LY_UNITS    194
#define LY_SEC3     268
#define LY_OCUP     286
#define OCUP_H      70
#define LY_SEC4     370
#define LY_GEOM     388
#define LY_SEC5     518
#define LY_TEST     536
#define TEST_H      62
#define LY_SEC6     612
#define LY_LOG      630
#define LOG_H       126
#define LY_STATUS   774

#define MX          14
#define CONTENT_W   (WIN_W - MX*2)

/* --- Paleta --- */
#define C_JANELA       0xD8D8D8
#define C_FUNDO_SEC    0xECECEC
#define C_CARD         0xF4F4F4
#define C_BRANCO       0xFFFFFF
#define C_TEXTO        0x202020
#define C_TEXTO_FRACO  0x606060
#define C_TEXTO_MUTED  0x888888
#define C_BORDA_CLARA  0xFFFFFF
#define C_BORDA_ESCURA 0x909090
#define C_BORDA_MEDIA  0xB0B0B0
#define C_GRADE        0xD8D8D8

#define C_AZUL         0x1B4F8A
#define C_VERDE        0x1D7A3E
#define C_VERDE_CLARO  0x35B05F
#define C_AMBAR        0xC07800
#define C_VERMELHO     0xA32020
#define C_CIANO        0x1B7A8A
#define C_ROXO         0x6B3FA0
#define C_GRAF_FUNDO   0xFAFAFA

#define FREE_INVALIDO_32  0xFFFFFFFFULL
#define FREE_INVALIDO_64  0xFFFFFFFFFFFFFFFFULL

int my_app_slot = -1;
TGUIEnvironment MyApp;

static TGUIControl *BtnC, *BtnD, *BtnTodas, *BtnMontar, *BtnEspaco;
static TGUIControl *BtnBus, *BtnTeste, *BtnInvent, *BtnRelat, *BtnClear;
static TGUIControl *MemoLog, *LblStatus;

/* ============================================================================
   [2] ESTADO
============================================================================ */

typedef struct {
    disk_info_t si;
    bool     ok;
    bool     lida;            /* [NOVO] ja foi lida alguma vez nesta sessao */
    bool     presente;
    bool     montada;
    bool     ocupada;
    bool     auto_montou;
    char     letra;

    int      teste_estado;
    char     teste_nota[64];
    uint64_t teste_ticks;

    int      inv_estado;
    uint32_t inv_arquivos;
    uint32_t inv_pastas;
    uint64_t inv_bytes;
} unidade_t;

static unidade_t g_u[N_DEV];
static int       g_sel = 0;
static uint32_t  g_leituras = 0;
static uint32_t  g_auto_montagens = 0;
static uint64_t  g_tick_base = 0;
static bool      g_rodando = false;
static char      g_status[MSG_LEN] = "Pronto.";

/* Overlay de espera */
static bool      g_overlay = false;
static char      g_overlay_msg[96] = "";
static char      g_overlay_sub[96] = "";

static uint64_t g_hist[HIST_LEN];
static int      g_hist_n = 0;
static int      g_hist_head = 0;

static void Flush_Grafico(void);
static void Set_Status(const char* m);
static void log_line(const char* m);
static void Overlay_Mostrar(const char* msg, const char* sub);
static void Overlay_Esconder(void);

/* ============================================================================
   [3] HELPERS
============================================================================ */

static void s_copy(char* o, size_t n, const char* i) {
    if (!o || n == 0) return;
    if (!i) i = "";
    strncpy(o, i, n-1); o[n-1] = '\0';
}
static void s_cat(char* o, size_t n, const char* i) {
    if (!o || n == 0 || !i) return;
    size_t u = strlen(o);
    if (u >= n-1) return;
    strncat(o, i, n-u-1); o[n-1] = '\0';
}
static void u64_cat(char* o, size_t n, uint64_t v) {
    char b[24]; itoa(v, b, 10); s_cat(o, n, b);
}
static void hex_cat(char* o, size_t n, uint64_t v) {
    static const char hx[] = "0123456789ABCDEF";
    char h[20]; int k = 0;
    if (v == 0) h[k++] = '0';
    else { char t[20]; int j=0; while(v>0&&j<16){t[j++]=hx[v&0xF];v>>=4;} while(j>0)h[k++]=t[--j]; }
    h[k]=0; s_cat(o,n,h);
}
static void Label_Set(TGUIControl* l, const char* t) {
    if (!l || !l->KernelHandle || !t) return;
    gui_set_prop((void*)l->KernelHandle, PROP_CAPTION, (uintptr_t)t);
}
static void Set_Status(const char* m) {
    s_copy(g_status,sizeof(g_status),m);
    Label_Set(LblStatus,g_status);
}
static int dentro(TGUIControl* c,int x,int y){
    return c && x>=c->Left && x<(c->Left+c->Width) && y>=c->Top && y<(c->Top+c->Height);
}

static void fmt_bytes(char* o, size_t n, uint64_t b) {
    o[0]='\0';
    if (b >= 1073741824ULL) {
        u64_cat(o,n,b/1073741824ULL); s_cat(o,n,".");
        u64_cat(o,n,(b%1073741824ULL)/107374183ULL); s_cat(o,n," GB");
    } else if (b >= 1048576) {
        u64_cat(o,n,b/1048576); s_cat(o,n,".");
        u64_cat(o,n,(b%1048576)/104857); s_cat(o,n," MB");
    } else if (b >= 1024) {
        u64_cat(o,n,b/1024); s_cat(o,n,".");
        u64_cat(o,n,(b%1024)/102); s_cat(o,n," KB");
    } else {
        u64_cat(o,n,b); s_cat(o,n," B");
    }
}

static bool Free_Valido(const unidade_t* u) {
    if (!u->ok || !u->montada) return false;
    if (u->si.free_clusters == FREE_INVALIDO_32) return false;
    if (u->si.free_clusters == FREE_INVALIDO_64) return false;
    if (u->si.cluster_bytes == 0) return false;
    return true;
}
static uint64_t Cap_Total(const unidade_t* u) {
    return u->si.total_sectors * (uint64_t)u->si.bytes_per_sector;
}
static uint64_t Cap_Livre(const unidade_t* u) {
    if (!Free_Valido(u)) return 0;
    return u->si.free_clusters * (uint64_t)u->si.cluster_bytes;
}
static uint64_t Cap_Uso(const unidade_t* u) {
    uint64_t t = Cap_Total(u), l = Cap_Livre(u);
    return (t > l) ? (t - l) : 0;
}
static uint64_t Ocup_Pct(const unidade_t* u) {
    uint64_t t = Cap_Total(u);
    if (t == 0) return 0;
    return (Cap_Uso(u) * 100ULL) / t;
}
static bool Tem_Espaco(const unidade_t* u) { return Free_Valido(u); }

/* ============================================================================
   [4] LOG
============================================================================ */

static void log_raw(const char* m){
    char b[600]; s_copy(b,sizeof(b),m); s_cat(b,sizeof(b),"\n");
    if(MemoLog) GUI_Memo_AddStr(MemoLog,b);
}
static void log_line(const char* m){
    uint64_t seg=(get_system_ticks()-g_tick_base)/100;
    char b[600];
    s_copy(b,sizeof(b),"[");
    u64_cat(b,sizeof(b),seg/60); s_cat(b,sizeof(b),":");
    uint64_t ss=seg%60; if(ss<10)s_cat(b,sizeof(b),"0");
    u64_cat(b,sizeof(b),ss); s_cat(b,sizeof(b),"] ");
    s_cat(b,sizeof(b),m);
    log_raw(b);
}

/* ============================================================================
   [5] LEITURA
============================================================================ */

static void Hist_Push(uint64_t v){
    g_hist[g_hist_head]=v;
    g_hist_head=(g_hist_head+1)%HIST_LEN;
    if(g_hist_n<HIST_LEN)g_hist_n++;
}
static uint64_t Hist_Get(int i){
    if(i<0||i>=g_hist_n)return 0;
    int st=(g_hist_n<HIST_LEN)?0:g_hist_head;
    return g_hist[(st+i)%HIST_LEN];
}

static void Ler_Unidade(int d) {
    if (d < 0 || d >= N_DEV) return;
    unidade_t* u = &g_u[d];
    u->letra = 'C' + (char)d;
    u->ocupada = false;
    u->lida = true;

    int rc = sys_disk_info((uint8_t)d, &u->si);
    u->ok = (rc == 0);
    g_leituras++;

    if (!u->ok) {
        u->presente = false;
        u->montada = false;
        return;
    }

    u->montada = (u->si.montada != 0);

    /* USB nao montado: tenta activar antes de concluir ausente */
    if (d > 0 && !u->montada) {
        int conseguiu = sys_fs_bind((uint8_t)d);
        if (!conseguiu) {
            sys_ehci_bus_retry();
            if (sys_ehci_bus_ready() == 1)
                conseguiu = sys_fs_bind((uint8_t)d);
        }
        if (conseguiu) {
            sys_fs_release();
            rc = sys_disk_info((uint8_t)d, &u->si);
            if (rc == 0) {
                u->montada = (u->si.montada != 0);
                u->presente = true;
                if (u->montada) { u->auto_montou = true; g_auto_montagens++; }
                return;
            }
        }
        if (u->si.reservada_por != 0) {
            u->presente = true; u->ocupada = true; u->montada = false;
            return;
        }
        u->presente = false;
        u->montada = false;
        return;
    }

    u->presente = (u->si.presente != 0) || u->montada;
}

/* Regista o estado de uma unidade no log */
static void Log_Unidade(int d) {
    unidade_t* u = &g_u[d];
    char m[MSG_LEN], v[32];

    if (u->auto_montou) {
        char mm[MSG_LEN];
        char ll[3]; ll[0]=u->letra; ll[1]=':'; ll[2]=0;
        s_copy(mm,sizeof(mm),"  ");
        s_cat(mm,sizeof(mm),ll);
        s_cat(mm,sizeof(mm)," montada automaticamente.");
        log_line(mm);
        u->auto_montou = false;
    }

    s_copy(m,sizeof(m),"");
    char l[2]; l[0]=u->letra; l[1]=0;
    s_cat(m,sizeof(m),l); s_cat(m,sizeof(m),": ");

    if (!u->lida) { s_cat(m,sizeof(m),"nao lida (clique na unidade)"); log_line(m); return; }
    if (!u->ok) { s_cat(m,sizeof(m),"syscall indisponivel"); log_line(m); continue_placeholder: ; log_line(m); return; }
    if (u->ocupada) { s_cat(m,sizeof(m),"ocupada por outro processo"); log_line(m); return; }
    if (!u->presente) { s_cat(m,sizeof(m),"ausente"); log_line(m); return; }

    s_cat(m,sizeof(m),u->si.name);
    s_cat(m,sizeof(m),"  ");
    fmt_bytes(v,sizeof(v),Cap_Total(u)); s_cat(m,sizeof(m),v);

    if (u->montada) {
        s_cat(m,sizeof(m),"  ");
        s_cat(m,sizeof(m),u->si.fs_type);
        if (Tem_Espaco(u)) {
            s_cat(m,sizeof(m),"  livre ");
            fmt_bytes(v,sizeof(v),Cap_Livre(u)); s_cat(m,sizeof(m),v);
            s_cat(m,sizeof(m)," (");
            u64_cat(m,sizeof(m),100-Ocup_Pct(u)); s_cat(m,sizeof(m),"%)");
        }
        if (u->si.label[0]) {
            s_cat(m,sizeof(m),"  \"");
            s_cat(m,sizeof(m),u->si.label);
            s_cat(m,sizeof(m),"\"");
        }
    } else s_cat(m,sizeof(m),"  nao montada");
    log_line(m);
}

/* Le todas as unidades VISIVEIS, com overlay */
static void Ler_Todas(bool registar) {
    char sub[96];
    s_copy(sub,sizeof(sub),"a percorrer a FAT de cada unidade");
    Overlay_Mostrar("LENDO DISCOS, AGUARDE!", sub);

    for (int d = 0; d < N_VIS; d++) Ler_Unidade(d);
    if (Tem_Espaco(&g_u[g_sel])) Hist_Push(Ocup_Pct(&g_u[g_sel]));

    Overlay_Esconder();
    if (registar) for (int d = 0; d < N_VIS; d++) Log_Unidade(d);
}

/* ============================================================================
   [6] ACCOES
============================================================================ */

static void Selecionar(int d) {
    if (d < 0 || d >= N_VIS) return;
    g_sel = d;

    unidade_t* u = &g_u[d];
    char l[3]; l[0]='C'+(char)d; l[1]=':'; l[2]=0;

    /* primeira leitura desta unidade: avisa que pode demorar */
    if (!u->lida && d > 0) {
        char sub[96];
        s_copy(sub,sizeof(sub),"primeira leitura de ");
        s_cat(sub,sizeof(sub),l);
        s_cat(sub,sizeof(sub)," — pode levar alguns segundos");
        Overlay_Mostrar("LENDO DISCO, AGUARDE!", sub);
    } else if (d > 0) {
        Overlay_Mostrar("A ATUALIZAR UNIDADE", l);
    }

    Ler_Unidade(d);
    Overlay_Esconder();

    if (u->lida && u->ok) Log_Unidade(d);

    char m[MSG_LEN];
    s_copy(m,sizeof(m),"Unidade ");
    s_cat(m,sizeof(m),l);
    s_cat(m,sizeof(m)," seleccionada.");
    Set_Status(m);
}

static void Montar_Selecionada(void) {
    if (g_rodando) return;
    g_rodando = true;
    unidade_t* u = &g_u[g_sel];

    char l[3]; l[0]=u->letra; l[1]=':'; l[2]=0;
    Overlay_Mostrar("A ACTIVAR UNIDADE", l);

    uint64_t t0 = get_system_ticks();
    int rc = sys_set_drive((uint8_t)g_sel);

    if (rc == DRIVE_ABSENT && g_sel > 0) {
        Overlay_Mostrar("A INICIAR BARRAMENTO USB", "bringup do EHCI");
        sys_ehci_bus_retry();
        if (sys_ehci_bus_ready() == 1) {
            Overlay_Mostrar("A ACTIVAR UNIDADE", l);
            rc = sys_set_drive((uint8_t)g_sel);
        }
    }

    uint64_t dt = get_system_ticks() - t0;
    Ler_Unidade(g_sel);
    Overlay_Esconder();

    char m[MSG_LEN];
    s_copy(m,sizeof(m),"  resultado rc=");
    if (rc == DRIVE_OK) s_cat(m,sizeof(m),"OK");
    else if (rc == DRIVE_ABSENT) s_cat(m,sizeof(m),"AUSENTE");
    else if (rc == DRIVE_BUSY) s_cat(m,sizeof(m),"OCUPADA");
    else u64_cat(m,sizeof(m),(uint64_t)(int64_t)rc);
    s_cat(m,sizeof(m),"  "); u64_cat(m,sizeof(m),dt); s_cat(m,sizeof(m)," ticks");
    log_line(m);

    if (rc == DRIVE_OK) {
        s_copy(m,sizeof(m),"Unidade "); s_cat(m,sizeof(m),l);
        s_cat(m,sizeof(m)," activa.");
        Set_Status(m);
    } else Set_Status("Falha ao activar. Ver registo.");

    g_rodando = false;
}

static void Calcular_Espaco(void) {
    if (g_rodando) return;
    unidade_t* u = &g_u[g_sel];
    if (!u->lida) { Set_Status("Unidade ainda nao lida. Clique nela primeiro."); return; }
    if (!u->montada) { Set_Status("Unidade nao montada. M monta."); return; }

    g_rodando = true;
    char l[3]; l[0]=u->letra; l[1]=':'; l[2]=0;
    Overlay_Mostrar("A CONTAR ESPACO, AGUARDE!", l);

    uint64_t t0 = get_system_ticks();
    Ler_Unidade(g_sel);
    uint64_t dt = get_system_ticks() - t0;
    Overlay_Esconder();

    char m[MSG_LEN], v[32];
    if (Tem_Espaco(u)) {
        s_copy(m,sizeof(m),"  livre ");
        fmt_bytes(v,sizeof(v),Cap_Livre(u)); s_cat(m,sizeof(m),v);
        s_cat(m,sizeof(m),"  ocupacao ");
        u64_cat(m,sizeof(m),Ocup_Pct(u)); s_cat(m,sizeof(m),"%");
        s_cat(m,sizeof(m),"  "); u64_cat(m,sizeof(m),dt); s_cat(m,sizeof(m)," ticks");
        log_line(m);
        Hist_Push(Ocup_Pct(u));
        Set_Status("Espaco actualizado.");
    } else {
        log_line("  contagem indisponivel.");
        Set_Status("Nao foi possivel contar o espaco.");
    }
    g_rodando = false;
}

static void Bus_Retry(void) {
    if (g_rodando) return;
    g_rodando = true;

    Overlay_Mostrar("A REINICIAR BARRAMENTO USB", "bringup do EHCI");
    sys_ehci_bus_retry();
    int ready = sys_ehci_bus_ready();
    int addr  = sys_ehci_bus_addr();
    Overlay_Esconder();

    log_line("--- BRINGUP DO BARRAMENTO USB ---");
    char m[MSG_LEN];
    s_copy(m,sizeof(m),"  ready=");
    u64_cat(m,sizeof(m),(uint64_t)ready);
    s_cat(m,sizeof(m),"  addr=");
    u64_cat(m,sizeof(m),(uint64_t)addr);
    log_line(m);

    Set_Status(ready ? "Barramento operacional." : "Barramento indisponivel.");
    g_rodando = false;
}

static void Teste_IO(void) {
    if (g_rodando) return;
    unidade_t* u = &g_u[g_sel];
    if (!u->lida || !u->montada) { Set_Status("Unidade nao montada. M monta."); return; }

    g_rodando = true;
    char l[3]; l[0]=u->letra; l[1]=':'; l[2]=0;
    Overlay_Mostrar("TESTE DE I/O EM CURSO", "write + read + verify + delete");

    char nome[40];
    char ls[2]; ls[0]=u->letra; ls[1]=0;
    s_copy(nome,sizeof(nome),ls);
    s_cat(nome,sizeof(nome),":/DSKTEST.TMP");

    static unsigned char buf_w[512], buf_r[512];
    for (int i = 0; i < 512; i++) buf_w[i] = (unsigned char)((i * 7 + 13) & 0xFF);
    memset(buf_r, 0, 512);

    uint64_t t0 = get_system_ticks();
    int wr = sys_fat_write(nome, buf_w, 512);
    int rd = -1, iguais = 0, rm = -1;

    if (wr == FS_SUCCESS) {
        rd = sys_fat_read(nome, buf_r, 512);
        if (rd == 512) {
            iguais = 1;
            for (int i = 0; i < 512; i++) if (buf_r[i] != buf_w[i]) { iguais = 0; break; }
        }
        rm = sys_fat_rm(nome);
    }
    uint64_t dt = get_system_ticks() - t0;
    Overlay_Esconder();

    u->teste_ticks = dt;
    if (wr != FS_SUCCESS) {
        u->teste_estado = 2;
        s_copy(u->teste_nota,sizeof(u->teste_nota),"escrita rc=");
        u64_cat(u->teste_nota,sizeof(u->teste_nota),(uint64_t)(int64_t)wr);
    } else if (rd != 512) {
        u->teste_estado = 2;
        s_copy(u->teste_nota,sizeof(u->teste_nota),"leitura rc=");
        u64_cat(u->teste_nota,sizeof(u->teste_nota),(uint64_t)(int64_t)rd);
    } else if (!iguais) {
        u->teste_estado = 2;
        s_copy(u->teste_nota,sizeof(u->teste_nota),"DADOS DIVERGENTES");
    } else if (rm != FS_SUCCESS) {
        u->teste_estado = 2;
        s_copy(u->teste_nota,sizeof(u->teste_nota),"delete falhou");
    } else {
        u->teste_estado = 1;
        s_copy(u->teste_nota,sizeof(u->teste_nota),"write+read+verify+delete OK");
    }

    char m[MSG_LEN];
    s_copy(m,sizeof(m),"TESTE ");
    s_cat(m,sizeof(m),l); s_cat(m,sizeof(m),": ");
    s_cat(m,sizeof(m),u->teste_estado==1?"OK":"FALHA");
    s_cat(m,sizeof(m),"  "); s_cat(m,sizeof(m),u->teste_nota);
    s_cat(m,sizeof(m),"  "); u64_cat(m,sizeof(m),dt); s_cat(m,sizeof(m)," ticks");
    log_line(m);

    Set_Status(u->teste_estado==1?"Teste de I/O passou.":"Teste de I/O FALHOU.");
    g_rodando = false;
}

static void Inventario(void) {
    if (g_rodando) return;
    unidade_t* u = &g_u[g_sel];
    if (!u->lida || !u->montada) { Set_Status("Unidade nao montada."); return; }

    g_rodando = true;
    char l[3]; l[0]=u->letra; l[1]=':'; l[2]=0;
    Overlay_Mostrar("A CONTAR FICHEIROS DA RAIZ", l);

    char path[8];
    path[0]=u->letra; path[1]=':'; path[2]='/'; path[3]=0;
    if (sys_fat_chdir(path) != 0) {
        Overlay_Esconder();
        log_line("INVENTARIO: falha ao navegar para a raiz.");
        Set_Status("Falha ao abrir a raiz.");
        g_rodando = false;
        return;
    }

    uint32_t arq=0, pas=0; uint64_t bytes=0;
    char nome[64]; file_info_t fi;
    int idx=0;
    uint64_t t0=get_system_ticks();

    while (idx < 4096 && sys_fat_readdir(idx, nome, &fi) == 1) {
        if (strcmp(nome,".")!=0 && strcmp(nome,"..")!=0) {
            if (fi.attributes & ATTR_DIR) pas++;
            else { arq++; bytes += fi.size; }
        }
        idx++;
    }
    uint64_t dt=get_system_ticks()-t0;
    Overlay_Esconder();

    u->inv_estado=1;
    u->inv_arquivos=arq;
    u->inv_pastas=pas;
    u->inv_bytes=bytes;

    char m[MSG_LEN], v[32];
    s_copy(m,sizeof(m),"INVENTARIO raiz de ");
    s_cat(m,sizeof(m),l);
    s_cat(m,sizeof(m),": "); u64_cat(m,sizeof(m),arq); s_cat(m,sizeof(m)," arquivos, ");
    u64_cat(m,sizeof(m),pas); s_cat(m,sizeof(m)," pastas, ");
    fmt_bytes(v,sizeof(v),bytes); s_cat(m,sizeof(m),v);
    s_cat(m,sizeof(m),"  "); u64_cat(m,sizeof(m),dt); s_cat(m,sizeof(m)," ticks");
    log_line(m);

    Set_Status("Inventario concluido.");
    g_rodando=false;
}

/* ============================================================================
   [7] DESENHO
============================================================================ */

static void Ret(int x,int y,int w,int h,uint32_t c){ if(w>0&&h>0) sys_draw_rect(x,y,w,h,c); }
static void Moldura(int x,int y,int w,int h){
    Ret(x,y,w,1,C_BORDA_CLARA); Ret(x,y,1,h,C_BORDA_CLARA);
    Ret(x,y+h-1,w,1,C_BORDA_ESCURA); Ret(x+w-1,y,1,h,C_BORDA_ESCURA);
}
static void Contorno(int x,int y,int w,int h,uint32_t c){
    Ret(x,y,w,1,c); Ret(x,y+h-1,w,1,c); Ret(x,y,1,h,c); Ret(x+w-1,y,1,h,c);
}
static void Texto(int x,int y,const char* s,uint32_t c,int sc){ sys_draw_string(x,y,(char*)s,c,sc); }
static int TextoW(const char* s,int sc){ return (int)strlen(s)*8*sc; }
static void TextoCentro(int cx,int y,const char* s,uint32_t c,int sc){ Texto(cx-TextoW(s,sc)/2,y,s,c,sc); }
static void TextoDir(int rx,int y,const char* s,uint32_t c,int sc){ Texto(rx-TextoW(s,sc),y,s,c,sc); }

static void Secao(int y,const char* tit,const char* nota){
    Ret(MX,y,CONTENT_W,16,C_FUNDO_SEC);
    Texto(MX+4,y+4,tit,C_TEXTO,1);
    if(nota&&nota[0]) TextoDir(MX+CONTENT_W-4,y+4,nota,C_TEXTO_MUTED,1);
    Ret(MX,y+16,CONTENT_W,1,C_BORDA_MEDIA);
}
static void Card(int x,int y,int w,int h,const char* tit,const char* val,
                 const char* sub,uint32_t cv,uint32_t cf){
    Ret(x,y,w,h,C_CARD); Moldura(x,y,w,h);
    Ret(x+1,y+1,w-2,3,cf);
    Texto(x+10,y+11,tit,C_TEXTO_FRACO,1);
    Texto(x+10,y+27,val,cv,2);
    if(sub&&sub[0]) Texto(x+10,y+h-15,sub,C_TEXTO_MUTED,1);
}
static void Linha(int x,int y,int w,const char* r,const char* v,uint32_t c){
    Texto(x,y,r,C_TEXTO_FRACO,1);
    TextoDir(x+w,y,v,c,1);
}

static void Desenhar_Cards(void){
    int gap=10, cw=(CONTENT_W-gap*3)/4;
    char v[40], sub[90];
    unidade_t* u=&g_u[g_sel];

    if (!u->lida) {
        s_copy(v,sizeof(v),"--");
        s_copy(sub,sizeof(sub),"clique na unidade para ler");
        Card(MX,LY_CARDS,cw,CARDS_H,"CAPACIDADE TOTAL",v,sub,C_TEXTO_MUTED,C_AMBAR);
        Card(MX+cw+gap,LY_CARDS,cw,CARDS_H,"EM USO",v,sub,C_TEXTO_MUTED,C_AMBAR);
        Card(MX+(cw+gap)*2,LY_CARDS,cw,CARDS_H,"LIVRE",v,sub,C_TEXTO_MUTED,C_AMBAR);
        Card(MX+(cw+gap)*3,LY_CARDS,cw,CARDS_H,"OCUPACAO",v,sub,C_TEXTO_MUTED,C_AMBAR);
        return;
    }

    if (u->presente) {
        fmt_bytes(v,sizeof(v),Cap_Total(u));
        s_copy(sub,sizeof(sub),"");
        u64_cat(sub,sizeof(sub),u->si.total_sectors);
        s_cat(sub,sizeof(sub)," sectores");
        Card(MX,LY_CARDS,cw,CARDS_H,"CAPACIDADE TOTAL",v,sub,C_AZUL,C_AZUL);
    } else {
        s_copy(v,sizeof(v),"--");
        s_copy(sub,sizeof(sub),u->ok?"hardware ausente":"sem dados");
        Card(MX,LY_CARDS,cw,CARDS_H,"CAPACIDADE TOTAL",v,sub,C_TEXTO_MUTED,C_AMBAR);
    }

    if (Tem_Espaco(u)) {
        fmt_bytes(v,sizeof(v),Cap_Uso(u));
        s_copy(sub,sizeof(sub),"");
        u64_cat(sub,sizeof(sub),u->si.used_clusters);
        s_cat(sub,sizeof(sub)," clusters");
        Card(MX+cw+gap,LY_CARDS,cw,CARDS_H,"EM USO",v,sub,C_ROXO,C_ROXO);
    } else {
        s_copy(v,sizeof(v),"--");
        s_copy(sub,sizeof(sub),u->montada?"S recalcula":"nao montada");
        Card(MX+cw+gap,LY_CARDS,cw,CARDS_H,"EM USO",v,sub,C_TEXTO_MUTED,C_AMBAR);
    }

    if (Tem_Espaco(u)) {
        fmt_bytes(v,sizeof(v),Cap_Livre(u));
        s_copy(sub,sizeof(sub),"");
        u64_cat(sub,sizeof(sub),u->si.free_clusters);
        s_cat(sub,sizeof(sub)," clusters livres");
        uint64_t lp = 100-Ocup_Pct(u);
        uint32_t cl = (lp<5)?C_VERMELHO:((lp<15)?C_AMBAR:C_VERDE);
        Card(MX+(cw+gap)*2,LY_CARDS,cw,CARDS_H,"LIVRE",v,sub,cl,cl);
    } else {
        s_copy(v,sizeof(v),"--");
        s_copy(sub,sizeof(sub),u->ocupada?"unidade ocupada":"active a unidade");
        Card(MX+(cw+gap)*2,LY_CARDS,cw,CARDS_H,"LIVRE",v,sub,C_TEXTO_MUTED,C_AMBAR);
    }

    if (Tem_Espaco(u)) {
        uint64_t p=Ocup_Pct(u);
        s_copy(v,sizeof(v),""); u64_cat(v,sizeof(v),p); s_cat(v,sizeof(v),"%");
        s_copy(sub,sizeof(sub),u->si.fs_type);
        s_cat(sub,sizeof(sub),"  cluster ");
        fmt_bytes(sub,sizeof(sub),u->si.cluster_bytes);
        uint32_t co=(p>90)?C_VERMELHO:((p>75)?C_AMBAR:C_VERDE);
        Card(MX+(cw+gap)*3,LY_CARDS,cw,CARDS_H,"OCUPACAO",v,sub,co,co);
    } else {
        s_copy(v,sizeof(v),"--");
        s_copy(sub,sizeof(sub),u->presente?u->si.name:"ausente");
        Card(MX+(cw+gap)*3,LY_CARDS,cw,CARDS_H,"OCUPACAO",v,sub,C_TEXTO_MUTED,C_AMBAR);
    }
}

static void Desenhar_Unidades(void){
    int y0=LY_UNITS;
    int c_l=34, c_nome=170, c_est=130, c_fs=70, c_cap=110, c_livre=110;
    int xl=MX+4, xn=xl+c_l, xe=xn+c_nome, xf=xe+c_est, xc=xf+c_fs, xv=xc+c_cap;
    int xlab=xv+c_livre;

    Ret(MX,y0,CONTENT_W,16,C_FUNDO_SEC);
    Texto(xl,y0+3,"UN",C_TEXTO_FRACO,1);
    Texto(xn,y0+3,"DISPOSITIVO",C_TEXTO_FRACO,1);
    Texto(xe,y0+3,"ESTADO",C_TEXTO_FRACO,1);
    Texto(xf,y0+3,"FS",C_TEXTO_FRACO,1);
    Texto(xc,y0+3,"CAPACIDADE",C_TEXTO_FRACO,1);
    Texto(xv,y0+3,"LIVRE",C_TEXTO_FRACO,1);
    Texto(xlab,y0+3,"LABEL",C_TEXTO_FRACO,1);
    Ret(MX,y0+16,CONTENT_W,1,C_BORDA_MEDIA);

    int yy=y0+22;
    for(int d=0;d<N_VIS;d++){
        unidade_t* u=&g_u[d];
        if(d==g_sel) Ret(MX,yy-3,CONTENT_W,20,0xE4EEF8);
        else if(d%2==0) Ret(MX,yy-3,CONTENT_W,20,0xF8F8F8);

        char l[3]; l[0]=u->letra; l[1]=':'; l[2]=0;
        Texto(xl,yy,l,d==g_sel?C_AZUL:C_TEXTO,1);

        char b[48];
        if(!u->lida){
            Texto(xn,yy,d==0?"SATA HDD (AHCI)":"USB Flash 1 (EHCI)",C_TEXTO_MUTED,1);
            Texto(xe,yy,"NAO LIDA",C_AMBAR,1);
            Texto(xf,yy,"-",C_TEXTO_MUTED,1);
            Texto(xc,yy,"-",C_TEXTO_MUTED,1);
            Texto(xv,yy,"-",C_TEXTO_MUTED,1);
            Texto(xlab,yy,"(clique para ler)",C_TEXTO_MUTED,1);
            yy+=20; continue;
        }

        Texto(xn,yy,u->ok?(u->presente?u->si.name:"(ausente)"):"(sem dados)",C_TEXTO_FRACO,1);

        if(!u->ok) Texto(xe,yy,"SEM SYSCALL",C_VERMELHO,1);
        else if(u->ocupada) Texto(xe,yy,"OCUPADA",C_AMBAR,1);
        else if(!u->presente) Texto(xe,yy,"AUSENTE",C_TEXTO_MUTED,1);
        else if(!u->montada) Texto(xe,yy,"NAO MONTADA",C_AMBAR,1);
        else {
            s_copy(b,sizeof(b),"MONTADA");
            if(u->auto_montou) s_cat(b,sizeof(b)," *");
            if(u->si.reservada_por) s_cat(b,sizeof(b)," R");
            Texto(xe,yy,b,C_VERDE,1);
        }

        Texto(xf,yy,u->montada?u->si.fs_type:"-",C_TEXTO,1);

        if(u->presente){ fmt_bytes(b,sizeof(b),Cap_Total(u)); Texto(xc,yy,b,C_TEXTO,1); }
        else Texto(xc,yy,"-",C_TEXTO_MUTED,1);

        if(Tem_Espaco(u)){ fmt_bytes(b,sizeof(b),Cap_Livre(u)); Texto(xv,yy,b,C_VERDE,1); }
        else if(u->montada) Texto(xv,yy,"(S)",C_TEXTO_MUTED,1);
        else Texto(xv,yy,"-",C_TEXTO_MUTED,1);

        Texto(xlab,yy,(u->montada&&u->si.label[0])?u->si.label:"(sem label)",
              (u->montada&&u->si.label[0])?C_CIANO:C_TEXTO_MUTED,1);
        yy+=20;
    }

    /* nota sobre o E: reservado */
    Texto(MX+4,yy+2,"E: reservado — suporte a dois pendrives ainda nao implementado.",C_TEXTO_MUTED,1);
}

static void Desenhar_Ocupacao(void){
    int gx=MX,gy=LY_OCUP,gw=CONTENT_W,gh=OCUP_H;
    Ret(gx,gy,gw,gh,C_GRAF_FUNDO);
    Contorno(gx,gy,gw,gh,C_BORDA_ESCURA);

    unidade_t* u=&g_u[g_sel];
    int padl=14,padr=14,padt=22,padb=22;
    int px=gx+padl,py=gy+padt,pw=gw-padl-padr,ph=gh-padt-padb;

    char lb[140], v[32];
    char l[3]; l[0]=u->letra; l[1]=':'; l[2]=0;
    s_copy(lb,sizeof(lb),"OCUPACAO DE ");
    s_cat(lb,sizeof(lb),l);
    Texto(gx+8,gy+6,lb,C_TEXTO,1);

    if(Tem_Espaco(u)){
        s_copy(lb,sizeof(lb),"");
        fmt_bytes(v,sizeof(v),Cap_Uso(u)); s_cat(lb,sizeof(lb),v);
        s_cat(lb,sizeof(lb)," de ");
        fmt_bytes(v,sizeof(v),Cap_Total(u)); s_cat(lb,sizeof(lb),v);
        TextoDir(gx+gw-8,gy+6,lb,C_TEXTO_FRACO,1);
    } else {
        TextoDir(gx+gw-8,gy+6,u->lida?"S recalcula o espaco":"unidade nao lida",C_AMBAR,1);
    }

    Ret(px,py,pw,ph,0xE8E8E8);
    Contorno(px,py,pw,ph,C_BORDA_MEDIA);

    if(Tem_Espaco(u)){
        uint64_t p=Ocup_Pct(u);
        int wu=(int)((p*pw)/100);
        if(wu>pw)wu=pw;
        uint32_t cor=(p>90)?C_VERMELHO:((p>75)?C_AMBAR:C_VERDE_CLARO);
        if(wu>0) Ret(px,py,wu,ph,cor);
        for(int k=1;k<10;k++) Ret(px+(pw*k)/10,py,1,ph,C_GRADE);
        if(wu>50){
            s_copy(lb,sizeof(lb),""); u64_cat(lb,sizeof(lb),p); s_cat(lb,sizeof(lb),"%");
            TextoDir(px+wu-6,py+ph/2-4,lb,0xFFFFFF,1);
        }
        Texto(px,py+ph+5,"0%",C_TEXTO_MUTED,1);
        TextoCentro(px+pw/2,py+ph+5,"50%",C_TEXTO_MUTED,1);
        TextoDir(px+pw,py+ph+5,"100%",C_TEXTO_MUTED,1);
    } else {
        TextoCentro(px+pw/2,py+ph/2-4,
            !u->lida?"clique na unidade para a ler":
            (u->ocupada?"reservada por outro processo":
            (u->montada?"contagem indisponivel":"unidade nao montada")),
            C_TEXTO_MUTED,1);
    }
}

static void Desenhar_Geometria(void){
    int y0=LY_GEOM, colw=(CONTENT_W-24)/3;
    unidade_t* u=&g_u[g_sel];
    char v[56];
    int x=MX+4, yy=y0;

    Texto(x,yy,"GEOMETRIA",C_TEXTO,1); yy+=16;
    if(u->lida && u->presente){
        s_copy(v,sizeof(v),""); u64_cat(v,sizeof(v),u->si.bytes_per_sector); s_cat(v,sizeof(v)," B");
        Linha(x,yy,colw,"bytes por sector",v,C_TEXTO); yy+=13;
        s_copy(v,sizeof(v),""); u64_cat(v,sizeof(v),u->si.sectors_per_cluster);
        Linha(x,yy,colw,"sectors por cluster",v,C_TEXTO); yy+=13;
        fmt_bytes(v,sizeof(v),u->si.cluster_bytes);
        Linha(x,yy,colw,"tamanho do cluster",v,C_CIANO); yy+=13;
        s_copy(v,sizeof(v),""); u64_cat(v,sizeof(v),u->si.total_clusters);
        Linha(x,yy,colw,"total de clusters",v,C_TEXTO); yy+=13;
        s_copy(v,sizeof(v),""); u64_cat(v,sizeof(v),u->si.total_sectors);
        Linha(x,yy,colw,"total de sectores",v,C_TEXTO_FRACO); yy+=13;
        s_copy(v,sizeof(v),""); u64_cat(v,sizeof(v),u->si.block_size);
        Linha(x,yy,colw,"block size reportado",v,C_TEXTO_FRACO);
    } else {
        Texto(x,yy,u->lida?"unidade ausente":"nao lida",C_TEXTO_MUTED,1);
    }

    x=MX+colw+16; yy=y0;
    Texto(x,yy,"LAYOUT FAT32",C_TEXTO,1); yy+=16;
    if(u->lida && u->montada){
        s_copy(v,sizeof(v),""); u64_cat(v,sizeof(v),u->si.partition_offset);
        Linha(x,yy,colw,"partition offset",v,C_TEXTO); yy+=13;
        s_copy(v,sizeof(v),""); u64_cat(v,sizeof(v),u->si.fat_start);
        Linha(x,yy,colw,"fat start (LBA)",v,C_TEXTO); yy+=13;
        s_copy(v,sizeof(v),""); u64_cat(v,sizeof(v),u->si.data_start);
        Linha(x,yy,colw,"data start (LBA)",v,C_TEXTO); yy+=13;
        s_copy(v,sizeof(v),""); u64_cat(v,sizeof(v),u->si.root_cluster);
        Linha(x,yy,colw,"root cluster",v,C_TEXTO); yy+=13;
        s_copy(v,sizeof(v),""); u64_cat(v,sizeof(v),u->si.num_fats);
        s_cat(v,sizeof(v)," x ");
        u64_cat(v,sizeof(v),u->si.sectors_per_fat);
        s_cat(v,sizeof(v)," sec");
        Linha(x,yy,colw,"FATs",v,C_TEXTO_FRACO); yy+=13;
        s_copy(v,sizeof(v),""); u64_cat(v,sizeof(v),u->si.reserved_sectors);
        Linha(x,yy,colw,"sectores reservados",v,C_TEXTO_FRACO);
    } else {
        Texto(x,yy,u->lida?"nao montada":"nao lida",C_TEXTO_MUTED,1);
    }

    x=MX+(colw+16)*2; yy=y0;
    Texto(x,yy,"VOLUME E ESTADO",C_TEXTO,1); yy+=16;
    if(u->lida && u->ok){
        Linha(x,yy,colw,"filesystem",u->montada?u->si.fs_type:"-",C_TEXTO); yy+=13;
        Linha(x,yy,colw,"label",(u->montada&&u->si.label[0])?u->si.label:"(nenhum)",
              (u->montada&&u->si.label[0])?C_CIANO:C_TEXTO_MUTED); yy+=13;
        s_copy(v,sizeof(v),"0x"); hex_cat(v,sizeof(v),u->si.volume_serial);
        Linha(x,yy,colw,"serial",u->montada?v:"-",C_TEXTO_FRACO); yy+=13;
        s_copy(v,sizeof(v),"dev "); u64_cat(v,sizeof(v),u->si.dev_id);
        if(u->si.usb_addr){ s_cat(v,sizeof(v),"  usb "); u64_cat(v,sizeof(v),u->si.usb_addr); }
        Linha(x,yy,colw,"identificacao",v,C_TEXTO_FRACO); yy+=13;
        s_copy(v,sizeof(v),"");
        if(u->si.reservada_por){ s_cat(v,sizeof(v),"pid "); u64_cat(v,sizeof(v),u->si.reservada_por); }
        else s_cat(v,sizeof(v),"livre");
        Linha(x,yy,colw,"reserva",v,u->si.reservada_por?C_AMBAR:C_VERDE); yy+=13;
        Linha(x,yy,colw,"escrita",u->si.write_ok?"permitida":"BLOQUEADA",
              u->si.write_ok?C_VERDE:C_VERMELHO);
    } else {
        Texto(x,yy,u->lida?"syscall 98 indisponivel":"nao lida",C_TEXTO_MUTED,1);
    }
}

static void Desenhar_Testes(void){
    int y=LY_TEST;
    Ret(MX,y,CONTENT_W,TEST_H,C_CARD);
    Contorno(MX,y,CONTENT_W,TEST_H,C_BORDA_MEDIA);
    unidade_t* u=&g_u[g_sel];
    char b[220], v[32];

    Texto(MX+10,y+8,"TESTE DE I/O",C_TEXTO,1);
    if(u->teste_estado==0) Texto(MX+120,y+8,"nao executado  (T executa)",C_TEXTO_MUTED,1);
    else {
        s_copy(b,sizeof(b),u->teste_estado==1?"OK":"FALHA");
        s_cat(b,sizeof(b),"  "); s_cat(b,sizeof(b),u->teste_nota);
        s_cat(b,sizeof(b),"  "); u64_cat(b,sizeof(b),u->teste_ticks); s_cat(b,sizeof(b)," ticks");
        Texto(MX+120,y+8,b,u->teste_estado==1?C_VERDE:C_VERMELHO,1);
    }

    Texto(MX+10,y+26,"INVENTARIO DA RAIZ",C_TEXTO,1);
    if(u->inv_estado==0) Texto(MX+170,y+26,"nao executado  (N conta)",C_TEXTO_MUTED,1);
    else {
        s_copy(b,sizeof(b),"");
        u64_cat(b,sizeof(b),u->inv_arquivos); s_cat(b,sizeof(b)," arquivos, ");
        u64_cat(b,sizeof(b),u->inv_pastas); s_cat(b,sizeof(b)," pastas, ");
        fmt_bytes(v,sizeof(v),u->inv_bytes); s_cat(b,sizeof(b),v);
        s_cat(b,sizeof(b)," somados");
        Texto(MX+170,y+26,b,C_TEXTO_FRACO,1);
    }

    if(u->inv_estado==1 && Tem_Espaco(u))
        Texto(MX+10,y+44,"NOTA: o inventario cobre so a raiz. O espaco usado inclui subpastas.",C_TEXTO_MUTED,1);
    else
        Texto(MX+10,y+44,"O teste escreve DSKTEST.TMP, verifica byte a byte e apaga.",C_TEXTO_MUTED,1);

    if(g_hist_n>0){
        int bx=MX+CONTENT_W-190,by=y+8,bw=180,bh=TEST_H-16;
        Ret(bx,by,bw,bh,C_GRAF_FUNDO);
        Contorno(bx,by,bw,bh,C_BORDA_MEDIA);
        Texto(bx+4,by+3,"OCUPACAO %",C_TEXTO_MUTED,1);
        int n=g_hist_n; if(n>28)n=28;
        int st=g_hist_n-n, cw=(bw-8)/28;
        for(int i=0;i<n;i++){
            uint64_t p=Hist_Get(st+i);
            int hh=(int)((p*(bh-20))/100);
            if(hh<1)hh=1;
            uint32_t c=(p>90)?C_VERMELHO:((p>75)?C_AMBAR:C_AZUL);
            Ret(bx+4+i*cw,by+bh-4-hh,cw-1,hh,c);
        }
    }
}

/* ============================================================================
   [7b] OVERLAY DE ESPERA
   
   Desenhado POR CIMA de tudo, depois do conteudo normal. Forcamos dois
   flips porque o double-buffering pode precisar de duas passagens para
   mostrar o que acabou de ser desenhado.
============================================================================ */

static void Desenhar_Overlay(void) {
    if (!g_overlay) return;

    int bw = 460, bh = 110;
    int bx = (WIN_W - bw)/2;
    int by = (WIN_H - bh)/2 - 20;

    /* sombra */
    Ret(bx+4, by+4, bw, bh, 0x606060);
    /* corpo */
    Ret(bx, by, bw, bh, 0xF0F0F0);
    Contorno(bx, by, bw, bh, C_AZUL);
    Ret(bx+2, by+2, bw-4, 4, C_AZUL);
    Moldura(bx, by, bw, bh);

    TextoCentro(bx+bw/2, by+24, g_overlay_msg, C_AZUL, 2);
    if (g_overlay_sub[0])
        TextoCentro(bx+bw/2, by+58, g_overlay_sub, C_TEXTO_FRACO, 1);

    /* barra animada simples, baseada nos ticks */
    {
        int px = bx+20, py = by+82, pw = bw-40, ph = 8;
        Ret(px, py, pw, ph, 0xD8D8D8);
        Contorno(px, py, pw, ph, C_BORDA_MEDIA);
        uint64_t t = get_system_ticks();
        int fase = (int)((t/8) % 20);
        int bloco = pw/5;
        int pos = (fase * (pw - bloco)) / 19;
        Ret(px+pos, py+1, bloco, ph-2, C_VERDE_CLARO);
    }
}

static void Overlay_Mostrar(const char* msg, const char* sub) {
    s_copy(g_overlay_msg,sizeof(g_overlay_msg),msg);
    s_copy(g_overlay_sub,sizeof(g_overlay_sub),sub?sub:"");
    g_overlay = true;
    Set_Status(msg);
    /* dois flips para garantir que chega ao ecra antes do bloqueio */
    Flush_Grafico();
    Flush_Grafico();
}

static void Overlay_Esconder(void) {
    g_overlay = false;
    g_overlay_msg[0]='\0';
    g_overlay_sub[0]='\0';
    Flush_Grafico();
}

static void Desenhar_Tudo(void){
    char nota[140];
    s_copy(nota,sizeof(nota),"leituras ");
    u64_cat(nota,sizeof(nota),g_leituras);
    s_cat(nota,sizeof(nota),"  auto-mount ");
    u64_cat(nota,sizeof(nota),g_auto_montagens);
    s_cat(nota,sizeof(nota),"  |  "); s_cat(nota,sizeof(nota),BUILD_TAG);
    Secao(LY_SEC1,"RESUMO DA UNIDADE SELECCIONADA",nota);
    Desenhar_Cards();

    Secao(LY_SEC2,"UNIDADES DO SISTEMA","C D selecciona | M monta | * auto-montada");
    Desenhar_Unidades();

    Secao(LY_SEC3,"MAPA DE OCUPACAO","verde <75% | ambar <90% | vermelho >=90%");
    Desenhar_Ocupacao();

    Secao(LY_SEC4,"GEOMETRIA, LAYOUT E VOLUME","valores reportados pelo kernel");
    Desenhar_Geometria();

    Secao(LY_SEC5,"TESTES E INVENTARIO","T teste I/O | N inventario");
    Desenhar_Testes();

    Secao(LY_SEC6,"REGISTO","F5 actualizar | S espaco | A todas | R relatorio | L limpar");
}

static void Flush_Grafico(void){
    if(my_app_slot<0||!MyApp.MainWindow)return;
    gui_draw_form((TForm*)MyApp.MainWindow);
    gui_render_form((TForm*)MyApp.MainWindow);
    Desenhar_Tudo();
    Desenhar_Overlay();          /* por cima de tudo */
    OS_IPC_FlipBuffers(my_app_slot,WIN_W,WIN_H);
}

/* ============================================================================
   [8] RELATORIO
============================================================================ */

static void Relatorio(void){
    char cab[2600], v[32], nome[32];

    Overlay_Mostrar("A GERAR RELATORIO", "a reler as unidades");
    for (int d=0; d<N_VIS; d++) Ler_Unidade(d);
    Overlay_Esconder();

    s_copy(cab,sizeof(cab),APP_NAME); s_cat(cab,sizeof(cab)," ");
    s_cat(cab,sizeof(cab),APP_VER); s_cat(cab,sizeof(cab)," - RELATORIO DE UNIDADES\n");
    s_cat(cab,sizeof(cab),"BUILD: "); s_cat(cab,sizeof(cab),BUILD_TAG);
    s_cat(cab,sizeof(cab),"\nSYSCALL: SYS_DISK_INFO (98)\nPID: ");
    u64_cat(cab,sizeof(cab),sys_get_pid());
    s_cat(cab,sizeof(cab),"\n");

    for(int d=0;d<N_VIS;d++){
        unidade_t* u=&g_u[d];
        char l[3]; l[0]=u->letra; l[1]=':'; l[2]=0;
        s_cat(cab,sizeof(cab),"\n--- "); s_cat(cab,sizeof(cab),l);
        s_cat(cab,sizeof(cab)," ---\n");
        if(!u->ok){ s_cat(cab,sizeof(cab),"syscall indisponivel\n"); continue; }
        s_cat(cab,sizeof(cab),"Dispositivo: "); s_cat(cab,sizeof(cab),u->si.name);
        s_cat(cab,sizeof(cab),"\nPresente: "); s_cat(cab,sizeof(cab),u->presente?"sim":"nao");
        s_cat(cab,sizeof(cab),"\nMontada: "); s_cat(cab,sizeof(cab),u->montada?"sim":"nao");
        if(u->ocupada) s_cat(cab,sizeof(cab),"\nOcupada por outro processo");
        if(!u->presente){ s_cat(cab,sizeof(cab),"\n"); continue; }
        s_cat(cab,sizeof(cab),"\nCapacidade: "); fmt_bytes(v,sizeof(v),Cap_Total(u));
        s_cat(cab,sizeof(cab),v);
        s_cat(cab,sizeof(cab)," ("); u64_cat(cab,sizeof(cab),u->si.total_sectors);
        s_cat(cab,sizeof(cab)," sectores de "); u64_cat(cab,sizeof(cab),u->si.bytes_per_sector);
        s_cat(cab,sizeof(cab)," B)\n");
        if(u->montada){
            s_cat(cab,sizeof(cab),"Filesystem: "); s_cat(cab,sizeof(cab),u->si.fs_type);
            s_cat(cab,sizeof(cab),"\nLabel: ");
            s_cat(cab,sizeof(cab),u->si.label[0]?u->si.label:"(nenhum)");
            s_cat(cab,sizeof(cab),"\nSerial: 0x"); hex_cat(cab,sizeof(cab),u->si.volume_serial);
            s_cat(cab,sizeof(cab),"\nCluster: "); u64_cat(cab,sizeof(cab),u->si.sectors_per_cluster);
            s_cat(cab,sizeof(cab)," sec = "); fmt_bytes(v,sizeof(v),u->si.cluster_bytes);
            s_cat(cab,sizeof(cab),v);
            s_cat(cab,sizeof(cab),"\nTotal clusters: "); u64_cat(cab,sizeof(cab),u->si.total_clusters);
            if(Tem_Espaco(u)){
                s_cat(cab,sizeof(cab),"\nLivres: "); u64_cat(cab,sizeof(cab),u->si.free_clusters);
                s_cat(cab,sizeof(cab)," ("); fmt_bytes(v,sizeof(v),Cap_Livre(u));
                s_cat(cab,sizeof(cab),v); s_cat(cab,sizeof(cab),")");
                s_cat(cab,sizeof(cab),"\nUsados: "); u64_cat(cab,sizeof(cab),u->si.used_clusters);
                s_cat(cab,sizeof(cab),"\nOcupacao: "); u64_cat(cab,sizeof(cab),Ocup_Pct(u));
                s_cat(cab,sizeof(cab),"%");
            } else s_cat(cab,sizeof(cab),"\nContagem de clusters: indisponivel");
            s_cat(cab,sizeof(cab),"\nLayout: part_off=");
            u64_cat(cab,sizeof(cab),u->si.partition_offset);
            s_cat(cab,sizeof(cab)," fat_start="); u64_cat(cab,sizeof(cab),u->si.fat_start);
            s_cat(cab,sizeof(cab)," data_start="); u64_cat(cab,sizeof(cab),u->si.data_start);
            s_cat(cab,sizeof(cab)," root="); u64_cat(cab,sizeof(cab),u->si.root_cluster);
            s_cat(cab,sizeof(cab),"\nEscrita: ");
            s_cat(cab,sizeof(cab),u->si.write_ok?"permitida":"BLOQUEADA");
        }
        if(u->teste_estado){
            s_cat(cab,sizeof(cab),"\nTeste I/O: ");
            s_cat(cab,sizeof(cab),u->teste_estado==1?"OK":"FALHA");
            s_cat(cab,sizeof(cab),"  "); s_cat(cab,sizeof(cab),u->teste_nota);
        }
        if(u->inv_estado){
            s_cat(cab,sizeof(cab),"\nRaiz: "); u64_cat(cab,sizeof(cab),u->inv_arquivos);
            s_cat(cab,sizeof(cab)," arquivos, "); u64_cat(cab,sizeof(cab),u->inv_pastas);
            s_cat(cab,sizeof(cab)," pastas, "); fmt_bytes(v,sizeof(v),u->inv_bytes);
            s_cat(cab,sizeof(cab),v);
        }
        s_cat(cab,sizeof(cab),"\n");
    }

    s_cat(cab,sizeof(cab),"\n--- REGISTO ---\n");
    const char* txt=MemoLog?GUI_Memo_GetText(MemoLog):NULL;

    s_copy(nome,sizeof(nome),"DISK_");
    u64_cat(nome,sizeof(nome),sys_get_pid());
    s_cat(nome,sizeof(nome),".TXT");

    Overlay_Mostrar("A GRAVAR RELATORIO", nome);
    sys_fat_chdir("/");
    int r1=sys_fat_write(nome,(void*)cab,(uint32_t)strlen(cab));
    int r2=(txt&&txt[0])?sys_fat_append(nome,(char*)txt,(uint32_t)strlen(txt)):0;
    Overlay_Esconder();

    if(r1==0&&r2==0){
        char m[MSG_LEN]; s_copy(m,sizeof(m),"Exportado: C:/"); s_cat(m,sizeof(m),nome);
        log_line(m); Set_Status(m);
    } else Set_Status("Falha ao exportar.");
}

/* ============================================================================
   [9] IPC
============================================================================ */

typedef struct {
    uint8_t dummy[sizeof(IPC_WINDOW_LIST[0])];
    volatile uint8_t fila_teclado_virtual;
    volatile uint8_t tem_evento_teclado;
} __attribute__((packed)) AppWindowInfoExtended;

static char Obter_Tecla(void){
    if(my_app_slot<0)return 0;
    AppWindowInfoExtended* e=(AppWindowInfoExtended*)&IPC_WINDOW_LIST[my_app_slot];
    if(e->tem_evento_teclado==1){
        char k=(char)e->fila_teclado_virtual;
        e->tem_evento_teclado=0; return k;
    }
    return get_key();
}
static void Fechar_Software(void){
    if(my_app_slot<0)return;
    if(MyApp.MainWindow)gui_set_prop(MyApp.MainWindow,PROP_VISIBLE,0);
    uint32_t* b0=(uint32_t*)(uintptr_t)IPC_WINDOW_LIST[my_app_slot].buffer_ptr_0;
    uint32_t* b1=(uint32_t*)(uintptr_t)IPC_WINDOW_LIST[my_app_slot].buffer_ptr_1;
    if(b0)memset(b0,0,WIN_W*WIN_H*4);
    if(b1)memset(b1,0,WIN_W*WIN_H*4);
    IPC_WINDOW_LIST[my_app_slot].is_active=0;
    sys_sleep(50);
}

/* ============================================================================
   [10] ACCOES E TECLADO
============================================================================ */

static void OnC(void* s){(void)s;Selecionar(0);}
static void OnD(void* s){(void)s;Selecionar(1);}
static void OnTodas(void* s){(void)s;Ler_Todas(true);Set_Status("Todas as unidades lidas.");}
static void OnMontar(void* s){(void)s;Montar_Selecionada();}
static void OnEspaco(void* s){(void)s;Calcular_Espaco();}
static void OnBus(void* s){(void)s;Bus_Retry();}
static void OnTeste(void* s){(void)s;Teste_IO();}
static void OnInvent(void* s){(void)s;Inventario();}
static void OnRelat(void* s){(void)s;Relatorio();}
static void OnClear(void* s){
    (void)s;
    if(MemoLog)GUI_Memo_Clear(MemoLog);
    g_tick_base=get_system_ticks();
    log_line("Registo limpo.");
    Set_Status("Pronto.");
}

static bool Handle_Key(char key){
    if(key==0)return false;
    unsigned char k=(unsigned char)key;
    if(k=='c'||k=='C'){OnC(NULL);return true;}
    if(k=='d'||k=='D'){OnD(NULL);return true;}
    if(k=='m'||k=='M'){OnMontar(NULL);return true;}
    if(k=='s'||k=='S'){OnEspaco(NULL);return true;}
    if(k=='b'||k=='B'){OnBus(NULL);return true;}
    if(k=='t'||k=='T'){OnTeste(NULL);return true;}
    if(k=='n'||k=='N'){OnInvent(NULL);return true;}
    if(k=='r'||k=='R'){OnRelat(NULL);return true;}
    if(k=='a'||k=='A'){OnTodas(NULL);return true;}
    if(k=='l'||k=='L'){OnClear(NULL);return true;}
    if(k==K_F5){
        Overlay_Mostrar("A ACTUALIZAR","unidades ja lidas");
        for(int d=0;d<N_VIS;d++) if(g_u[d].lida) Ler_Unidade(d);
        Overlay_Esconder();
        Set_Status("Estado actualizado.");
        return true;
    }
    return false;
}

static TGUIControl* Botoes[12];
static int n_botoes=0;
static void Reg(TGUIControl* b){if(b&&n_botoes<12)Botoes[n_botoes++]=b;}
static void Button_Press(TGUIControl* b){
    if(b&&b->KernelHandle)gui_set_prop((void*)b->KernelHandle,PROP_STATE,2);
}
static void Buttons_Release(void){
    for(int i=0;i<n_botoes;i++)
        if(Botoes[i]&&Botoes[i]->KernelHandle)
            gui_set_prop((void*)Botoes[i]->KernelHandle,PROP_STATE,0);
}

/* ============================================================================
   [11] LAYOUT DOS BOTOES
   
   [FIX] O RELATORIO estava ancorado a extrema direita, deixando um vazio
         de ~100 px entre o INVENTARIO e ele. Agora todos os botoes sao
         sequenciais, da esquerda para a direita, sem espaco morto.
   
       C: D:  TODAS MONTAR ESPACO BUS  TESTE  INVENTARIO RELATORIO LIMPAR
       44 44   76    84     84     92   100      108       108      84
   
   Total: 824 px + gaps = 864, de x=14 a x=878. Janela util ate 926.
============================================================================ */

static void Criar_Layout(void){
    int y = LY_TOOLBAR;
    int h = TOOLBAR_H;
    int x = MX;
    int gap = 4;

    /* ---- unidades: botoes curtos, so duas letras ---- */
    BtnC = GUI_CreateButton(&MyApp, x, y, 44, h, "C:", OnC);
    x += 44 + gap;

    BtnD = GUI_CreateButton(&MyApp, x, y, 44, h, "D:", OnD);
    x += 44 + gap + 4;          /* pequena separacao visual apos as unidades */

    /* ---- accoes, em sequencia continua ---- */
    BtnTodas = GUI_CreateButton(&MyApp, x, y, 76, h, "TODAS", OnTodas);
    x += 76 + gap;

    BtnMontar = GUI_CreateButton(&MyApp, x, y, 84, h, "MONTAR", OnMontar);
    x += 84 + gap;

    BtnEspaco = GUI_CreateButton(&MyApp, x, y, 84, h, "ESPACO", OnEspaco);
    x += 84 + gap;

    BtnBus = GUI_CreateButton(&MyApp, x, y, 92, h, "BUS USB", OnBus);
    x += 92 + gap;

    BtnTeste = GUI_CreateButton(&MyApp, x, y, 100, h, "TESTE I/O", OnTeste);
    x += 100 + gap;

    BtnInvent = GUI_CreateButton(&MyApp, x, y, 108, h, "INVENTARIO", OnInvent);
    x += 108 + gap;

    /* ---- RELATORIO logo a seguir ao INVENTARIO, sem vazio ---- */
    BtnRelat = GUI_CreateButton(&MyApp, x, y, 108, h, "RELATORIO", OnRelat);
    x += 108 + gap;

    /* ---- LIMPAR com texto completo, em seguida ---- */
    BtnClear = GUI_CreateButton(&MyApp, x, y, 84, h, "LIMPAR", OnClear);

    /* ---- registo e estado ---- */
    MemoLog = GUI_CreateMemo(&MyApp, MX, LY_LOG, CONTENT_W, LOG_H);
    if (MemoLog && MemoLog->KernelHandle)
        gui_set_prop((void*)MemoLog->KernelHandle, PROP_COLOR, C_BRANCO);

    LblStatus = GUI_CreateLabel(&MyApp, MX, LY_STATUS, "Pronto.");

    Reg(BtnC); Reg(BtnD); Reg(BtnTodas); Reg(BtnMontar); Reg(BtnEspaco);
    Reg(BtnBus); Reg(BtnTeste); Reg(BtnInvent); Reg(BtnRelat); Reg(BtnClear);
}

/* ============================================================================
   [12] MAIN
============================================================================ */

int main(int argc,char* argv[]){
    (void)argc;(void)argv;
    static int ultimo_x=0,ultimo_y=0,mouse_hold=0;
    static int click_cool=0,click_quiet=CLICK_QUIET,mouse_down=0;
    bool primeiro=true,ultimo_foco=false;

    graphics_init_app(WIN_W,WIN_H);
    wm_init();
    my_app_slot=OS_IPC_RegisterApp(APP_SHORT,WIN_W,WIN_H);
    if(my_app_slot==-1)return -1;
    graphics_set_slot(my_app_slot);
    GUI_InitApplication(&MyApp,my_app_slot,APP_TITLE,WIN_W,WIN_H);
    if(MyApp.MainWindow)gui_set_prop(MyApp.MainWindow,PROP_COLOR,C_JANELA);

    Criar_Layout();

    log_raw("==========================================================");
    log_raw(APP_NAME " " APP_VER);
    log_raw("Gerenciador de Unidades de Disco - LBF-OS 64 bits");
    log_raw("==========================================================");
    log_raw("");
    log_raw("ARRANQUE RAPIDO: so o SATA (C:) e lido ao abrir.");
    log_raw("O USB (D:) e activado e lido quando clicar nele — pode");
    log_raw("demorar alguns segundos se o volume for grande.");
    log_raw("");
    log_raw("Atalhos: C D unidade | M montar | S espaco | B bus USB");
    log_raw("         T teste I/O | N inventario | A todas | R relatorio");
    log_raw("         L limpar | F5 actualizar");
    log_raw("");

    g_tick_base=get_system_ticks();
    for(int d=0;d<N_DEV;d++){
        memset(&g_u[d],0,sizeof(unidade_t));
        g_u[d].letra='C'+(char)d;
        g_u[d].lida=false;
    }

    /* ---- SO LE C: no arranque ---- */
    Ler_Unidade(0);
    Log_Unidade(0);
    log_line("D: nao lida. Clique em D: ou prima D para activar e ler.");

    {
        char m[MSG_LEN];
        s_copy(m,sizeof(m),"Build "); s_cat(m,sizeof(m),BUILD_TAG);
        s_cat(m,sizeof(m),"  |  pid "); u64_cat(m,sizeof(m),sys_get_pid());
        s_cat(m,sizeof(m),"  |  sizeof(disk_info_t)=");
        u64_cat(m,sizeof(m),(uint64_t)sizeof(disk_info_t));
        log_raw(m);
    }
    log_raw("");

    if(!g_u[0].ok) Set_Status("SYS_DISK_INFO indisponivel. Ver case 98 no kernel.");
    else Set_Status("Pronto. D: le o pendrive, T testa, R gera relatorio.");

    Flush_Grafico();

    while(1){
        if(IPC_WINDOW_LIST[my_app_slot].is_active==0){Fechar_Software();break;}
        bool focado=(IPC_CONTROL->active_focus_slot==my_app_slot);
        bool redraw=false;

        if(primeiro){primeiro=false;redraw=true;}
        if(focado!=ultimo_foco){
            ultimo_foco=focado;
            if(MyApp.MainWindow)((TForm*)MyApp.MainWindow)->ActiveFocus=focado;
            redraw=true;
        }

        if(focado && !g_rodando){
            char key=Obter_Tecla();
            if(key!=0){
                if(!Handle_Key(key))GUI_ProcessKeyboard(&MyApp,key);
                redraw=true;
            }
        }

        if(click_cool>0)click_cool--;
        if(IPC_WINDOW_LIST[my_app_slot].has_click_event==1){
            IPC_WINDOW_LIST[my_app_slot].has_click_event=0;
            click_quiet=0;
            if(focado && !g_rodando){
                int rx=IPC_WINDOW_LIST[my_app_slot].local_click_x;
                int ry=IPC_WINDOW_LIST[my_app_slot].local_click_y;
                ultimo_x=rx;ultimo_y=ry;

                /* clique numa linha da tabela selecciona a unidade */
                if(ry>=LY_UNITS+22 && ry<LY_UNITS+22+N_VIS*20 &&
                   rx>=MX && rx<MX+CONTENT_W){
                    int d=(ry-(LY_UNITS+22))/20;
                    if(d>=0&&d<N_VIS){ Selecionar(d); redraw=true; }
                }

                if(dentro(MemoLog,rx,ry)){
                    mouse_down=1;mouse_hold=0;
                    events_process_mouse(rx,ry,1,0);
                    if(GUI_ProcessMouseClick(&MyApp,rx,ry))redraw=true;
                } else if(click_cool==0){
                    click_cool=CLICK_COOLDOWN;mouse_hold=3;mouse_down=1;
                    for(int i=0;i<n_botoes;i++)
                        if(dentro(Botoes[i],rx,ry)){Button_Press(Botoes[i]);break;}
                    events_process_mouse(rx,ry,1,0);
                    if(GUI_ProcessMouseClick(&MyApp,rx,ry))redraw=true;
                }
            }
        } else { if(click_quiet<CLICK_QUIET)click_quiet++; }

        if(mouse_hold>0){mouse_hold--;if(mouse_hold==0){Buttons_Release();redraw=true;}}
        if(click_quiet>=CLICK_QUIET&&mouse_down){
            events_process_mouse(ultimo_x,ultimo_y,0,0);
            GUI_MouseRelease(&MyApp);mouse_down=0;redraw=true;
        }

        if(redraw)Flush_Grafico();
        sys_sleep(focado?16:32);
    }
    sys_exit();
    return 0;
}
