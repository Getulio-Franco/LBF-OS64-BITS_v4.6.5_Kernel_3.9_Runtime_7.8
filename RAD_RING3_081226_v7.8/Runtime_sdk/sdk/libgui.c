/* ============================================================================
   LIBGUI.C - Motor central de eventos da SDK (Ring 3)
   
   [FIX] ARRASTO vs CLIQUE NOVO no TEdit/TMemo:
   Antes, o criterio era "app->ActiveFocus == ctrl" (ja tinha o foco).
   Isso confundia o 2o clique num componente focado com continuacao de
   arrasto, e ele estendia a selecao em vez de mover o cursor.
   Agora passa-se sempre true e o componente decide pela flag interna
   MouseArrastando, que so fica true dentro do MESMO pressionamento.
   
   O release e sinalizado por GUI_MouseRelease(app). Para os apps que
   ainda nao chamam isso, ha um fallback por quiet ticks: se nenhum
   clique chega por ~5 frames, considera solto.
============================================================================ */

#include "libgui.h"
#include "../system/graphics.h"
#include "../gui/wm.h"

/* ============================================================================
 * DECLARAÇÕES DE PROTÓTIPOS EXTERNOS
 * ============================================================================ */
extern void GUI_ComboBox_Rotate(TGUIControl* combo);
extern void GUI_CheckBox_Toggle(TGUIControl* cb);
extern void GUI_RadioButton_Select(TGUIEnvironment* app, TGUIControl* target_rb);
extern void GUI_Edit_SetFocus(TGUIControl* edit);
extern void GUI_Memo_SetFocus(TGUIControl* memo);
extern void GUI_Memo_AddChar(TGUIControl* memo, char key);
extern void GUI_Memo_SetScroll(TGUIControl* memo, int value);
extern void GUI_ScrollBar_SetPosition(TGUIControl* sb, int position);

// --- StringGrid (implementados em TStringGrid.c) ---
extern void GUI_Grid_SetScroll(TGUIControl* grid, int value);
extern void GUI_Grid_SetScrollX(TGUIControl* grid, int value);
extern void GUI_Grid_BeginEdit(TGUIControl* grid, int row, int col);
extern void GUI_Grid_EndEdit(TGUIControl* grid, bool commit);
extern void GUI_Grid_SelectCell(TGUIControl* grid, int row, int col);
extern void GUI_Grid_SetColWidth(TGUIControl* grid, int col, int width);

// Variável global de controle de foco do subsistema do Kernel
extern void* g_focused_control;
extern int64_t sys_gui_get_prop(void* handle, int prop);

// ComboBoxEx
extern void GUI_ComboBoxEx_Toggle(TGUIControl* combo);
extern void GUI_ComboBoxEx_Close(TGUIControl* combo);
extern void GUI_ComboBoxEx_SetIndex(TGUIControl* combo, int index);

// TEdit
extern void GUI_Edit_MousePos(TGUIControl* e, int local_x, bool arrasto);
extern bool GUI_Edit_HandleKey(TGUIControl* e, char key);
extern void GUI_Edit_MouseRelease(TGUIControl* e);

// TMemo
extern bool GUI_Memo_HandleKey(TGUIControl* m, char key);
extern void GUI_Memo_MousePos(TGUIControl* m, int lx, int ly, bool arrasto);
extern void GUI_Memo_MouseRelease(TGUIControl* m);

/* ============================================================================
 * FALLBACK DE RELEASE POR QUIET TICKS
 * O Explorer reenvia has_click_event a cada ~10ms enquanto o botao esta
 * segurado. Se passam varios frames sem clique, o botao soltou.
 * Isso permite o arrasto funcionar mesmo em apps que ainda nao chamam
 * GUI_MouseRelease explicitamente.
 * ============================================================================ */
#define RELEASE_QUIET_TICKS 6

static int  g_quiet_ticks = 0;
static bool g_algum_arrastando = false;

/* Chamada no inicio de cada GUI_ProcessMouseClick: houve clique, zera */
static void Marque_Clique(void) {
    g_quiet_ticks = 0;
}

/* ============================================================================
 * HELPERS DE ORDENAÇÃO DO STRINGGRID
 * ============================================================================ */
static TGUIControl* g_sort_grid = NULL;
static int g_sort_col = 0, g_sort_dir = 1;

static bool grid_is_number(const char* s) {
    if (!s || !*s) return false;
    for (int i = 0; s[i]; i++) if (s[i] < '0' || s[i] > '9') return false;
    return true;
}

static int grid_row_cmp(int r1, int r2) {
    char* a = g_sort_grid->GridCells[r1][g_sort_col];
    char* b = g_sort_grid->GridCells[r2][g_sort_col];
    int res;
    if (grid_is_number(a) && grid_is_number(b)) {
        long n1 = 0, n2 = 0;
        for (int i = 0; a[i]; i++) n1 = n1 * 10 + (a[i] - '0');
        for (int i = 0; b[i]; i++) n2 = n2 * 10 + (b[i] - '0');
        res = (n1 > n2) - (n1 < n2);
    } else {
        res = strcmp(a ? a : "", b ? b : "");
    }
    return res * g_sort_dir;
}

static void grid_swap_rows(TGUIControl* g, int r1, int r2) {
    for (int c = 0; c < g->ColCount; c++) {
        char* t = g->GridCells[r1][c];
        g->GridCells[r1][c] = g->GridCells[r2][c];
        g->GridCells[r2][c] = t;
    }
}

static void grid_sort_rows(TGUIControl* g, int col, int dir) {
    g_sort_grid = g; g_sort_col = col; g_sort_dir = dir;
    int start = g->FixedRows, end = g->RowCount - 1;
    for (int a = start; a < end; a++)
        for (int b = a + 1; b <= end; b++)
            if (grid_row_cmp(a, b) > 0) grid_swap_rows(g, a, b);
}

/* ============================================================================
 * GERENCIAMENTO E REGISTRO
 * ============================================================================ */
void GUI_InitApplication(TGUIEnvironment* app, int slot_id, const char* title, int w, int h) {
    if (!app) return;
    app->SlotID = slot_id;
    app->ControlCount = 0;
    app->ActiveFocus = NULL;
    app->MainWindow = gui_create_form("MainApp", (char*)title, 1);
    if (app->MainWindow) {
        gui_set_prop(app->MainWindow, PROP_LEFT, 0);
        gui_set_prop(app->MainWindow, PROP_TOP, 0);
        gui_set_prop(app->MainWindow, PROP_WIDTH, w);
        gui_set_prop(app->MainWindow, PROP_HEIGHT, h);
        app->MainWindow->Win.Draggable = true;
        wm_add_window(app->MainWindow);
    }
    g_quiet_ticks = 0;
    g_algum_arrastando = false;
}

void GUI_RegisterControl(TGUIEnvironment* app, TGUIControl* ctrl, const char* prefix) {
    if (!app || !ctrl || app->ControlCount >= MAX_APP_CONTROLS) return;
    int id = app->ControlCount + 1;
    char id_str[8];
    int idx = 0;
    if (id >= 10) id_str[idx++] = '0' + (id / 10);
    id_str[idx++] = '0' + (id % 10);
    id_str[idx] = '\0';
    strcpy(ctrl->Name, prefix);
    strcat(ctrl->Name, id_str);
    app->Controls[app->ControlCount++] = ctrl;
}

static void GetAbsolutePosition(TGUIControl* ctrl, int* abs_x, int* abs_y) {
    int x = 0, y = 0;
    TGUIControl* current = ctrl;
    while (current != NULL) {
        x += current->Left;
        y += current->Top;
        current = current->Parent;
    }
    *abs_x = x;
    *abs_y = y;
}

/* ============================================================================
 * [NOVO] RELEASE DO MOUSE
 * Os apps chamam isso quando detectam que o botao soltou. Limpa a flag
 * de arrasto de todos os Edits/Memos e descarta selecao vazia.
 * ============================================================================ */
void GUI_MouseRelease(TGUIEnvironment* app) {
    if (!app) return;
    for (int i = 0; i < app->ControlCount; i++) {
        TGUIControl* c = app->Controls[i];
        if (!c) continue;
        if (c->Type == TYPE_EDIT)      GUI_Edit_MouseRelease(c);
        else if (c->Type == TYPE_MEMO) GUI_Memo_MouseRelease(c);
    }
    g_algum_arrastando = false;
    g_quiet_ticks = 0;
}

/* ============================================================================
 * [NOVO] TICK DE OCIOSIDADE
 * Apps que ainda nao chamam GUI_MouseRelease podem chamar isso a cada
 * frame do loop. Apos alguns frames sem clique, libera o arrasto.
 * ============================================================================ */
void GUI_MouseTick(TGUIEnvironment* app) {
    if (!app || !g_algum_arrastando) return;
    g_quiet_ticks++;
    if (g_quiet_ticks >= RELEASE_QUIET_TICKS) GUI_MouseRelease(app);
}

/* ============================================================================
 * MOTOR CENTRAL DE EVENTOS (MOUSE)
 * ============================================================================ */
bool GUI_ProcessMouseClick(TGUIEnvironment* app, int mouse_x, int mouse_y) {
    if (!app) return false;

    /* Houve clique: reinicia a contagem de ociosidade */
    Marque_Clique();

    /* ------------------------------------------------------------------
     * PASSO 5: identifica o TGUIControl do form modal ativo
     * ------------------------------------------------------------------ */
    TGUIControl* modal_ctrl = NULL;
    if (g_modal_form) {
        for (int i = 0; i < app->ControlCount; i++) {
            TGUIControl* c = app->Controls[i];
            if (c && c->Type == TYPE_FORM && (void*)c->KernelHandle == (void*)g_modal_form) {
                modal_ctrl = c;
                break;
            }
        }
    }

    /* ------------------------------------------------------------------
     * FASE 0: ComboBox com popup ABERTO é overlay topmost.
     * ------------------------------------------------------------------ */
    for (int i = 0; i < app->ControlCount; i++) {
        TGUIControl* c = app->Controls[i];
        if (!c || !c->DroppedDown) continue;
        if (c->Type != TYPE_COMBOBOX && c->Type != TYPE_COMBOBOX_EX) continue;

        int ax, ay;
        GetAbsolutePosition(c, &ax, &ay);
        int field_h = 22, item_h = 20;
        int total_h = field_h + (c->ItemCount * item_h);

        bool inside = (mouse_x >= ax && mouse_x < ax + c->Width &&
                       mouse_y >= ay && mouse_y < ay + total_h);

        if (!inside) {
            GUI_ComboBoxEx_Close(c);
            return true;
        }

        if (app->ActiveFocus && app->ActiveFocus->Type == TYPE_STRINGGRID &&
            app->ActiveFocus->Editing) {
            GUI_Grid_EndEdit(app->ActiveFocus, true);
        }

        int local_y = mouse_y - ay;
        if (local_y < field_h) {
            GUI_ComboBoxEx_Close(c);
        } else {
            int idx = (local_y - field_h) / item_h;
            if (idx >= 0 && idx < c->ItemCount) GUI_ComboBoxEx_SetIndex(c, idx);
            else                                GUI_ComboBoxEx_Close(c);
        }
        return true;
    }

    /* ------------------------------------------------------------------
     * FASE 1: varredura Z-Order dos demais controles
     * ------------------------------------------------------------------ */
    for (int i = app->ControlCount - 1; i >= 0; i--) {
        TGUIControl* ctrl = app->Controls[i];
        if (!ctrl) continue;
        int abs_x, abs_y;
        GetAbsolutePosition(ctrl, &abs_x, &abs_y);
        if (mouse_x < abs_x || mouse_x > (abs_x + ctrl->Width) ||
            mouse_y < abs_y || mouse_y > (abs_y + ctrl->Height)) continue;

        if (modal_ctrl) {
            bool dentro = false;
            for (TGUIControl* p = ctrl; p; p = p->Parent)
                if (p == modal_ctrl) { dentro = true; break; }
            if (!dentro) continue;
        }

        if (ctrl->Type != TYPE_STRINGGRID && app->ActiveFocus &&
            app->ActiveFocus->Type == TYPE_STRINGGRID && app->ActiveFocus->Editing) {
            GUI_Grid_EndEdit(app->ActiveFocus, true);
        }

        if (ctrl->Type == TYPE_BUTTON) {
            if (ctrl->OnClick != NULL) ctrl->OnClick(ctrl);
            return true;
        }

        if (ctrl->Type == TYPE_COMBOBOX_EX) {
            GUI_ComboBoxEx_Toggle(ctrl);
            return true;
        }

        if (ctrl->Type == TYPE_COMBOBOX)    { GUI_ComboBox_Rotate(ctrl); return true; }
        if (ctrl->Type == TYPE_CHECKBOX)    { GUI_CheckBox_Toggle(ctrl); return true; }
        if (ctrl->Type == TYPE_RADIOBUTTON) { GUI_RadioButton_Select(app, ctrl); return true; }

        /* --------------------------------------------------------------
         * TEdit
         * [FIX] Passa true: o componente usa MouseArrastando para saber
         * se este clique continua um arrasto ou comeca um novo. Antes
         * usava "ja tinha o foco", que fazia o 2o clique selecionar.
         * -------------------------------------------------------------- */
        if (ctrl->Type == TYPE_EDIT) {
            app->ActiveFocus = ctrl;
            g_focused_control = (void*)ctrl->KernelHandle;
            GUI_Edit_SetFocus(ctrl);
            GUI_Edit_MousePos(ctrl, mouse_x - abs_x, true);
            g_algum_arrastando = true;
            return true;
        }

        /* --------------------------------------------------------------
         * TMemo — mesma correcao do Edit
         * -------------------------------------------------------------- */
        if (ctrl->Type == TYPE_MEMO) {
            app->ActiveFocus = ctrl;
            g_focused_control = (void*)ctrl->KernelHandle;

            int limite_barra_x = abs_x + ctrl->Width - 18;
            if (mouse_x >= limite_barra_x && mouse_x <= (abs_x + ctrl->Width)) {
                int metade = abs_y + (ctrl->Height / 2);
                GUI_Memo_SetScroll(ctrl, ctrl->ScrollY + (mouse_y < metade ? -2 : 2));
            } else {
                GUI_Memo_SetFocus(ctrl);
                GUI_Memo_MousePos(ctrl, mouse_x - abs_x, mouse_y - abs_y, true);
                g_algum_arrastando = true;
            }
            return true;
        }

        // --- ScrollBar ---
        if (ctrl->Type == TYPE_SCROLLBAR) {
            int metade_vertical = ctrl->Height / 2;
            int local_y = mouse_y - abs_y;
            int jump = (ctrl->PageSize > 0) ? ctrl->PageSize : 1;
            GUI_ScrollBar_SetPosition(ctrl, ctrl->Position + (local_y < metade_vertical ? -jump : jump));
            return true;
        }

        // --- ListView ---
        if (ctrl->Type == TYPE_LISTVIEW) {
            app->ActiveFocus = ctrl;
            g_focused_control = (void*)ctrl->KernelHandle;
            TListView* kernel_lv = (TListView*)ctrl->KernelHandle;
            if (kernel_lv) {
                int local_y = mouse_y - abs_y - 4;
                int current_scroll = (int)gui_get_prop((void*)ctrl->KernelHandle, PROP_SCROLL_Y);
                int calculated_index = (local_y / 18) + current_scroll;
                if (calculated_index < 0) calculated_index = 0;
                if (calculated_index >= kernel_lv->ItemCount) calculated_index = kernel_lv->ItemCount - 1;
                kernel_lv->ItemIndex = calculated_index;
                ctrl->LVItemIndex = calculated_index;

                if (ctrl->OnItemClick != NULL) {
                    ctrl->OnItemClick(ctrl, calculated_index);
                } else if (ctrl->OnChange != NULL) {
                    ctrl->OnChange(ctrl);
                }
            }
            return true;
        }

        // --- WebPage ---
        if (ctrl->Type == TYPE_WEBPAGE) {
            app->ActiveFocus = ctrl;
            int limite_barra_x = abs_x + ctrl->Width - 18;
            if (mouse_x >= limite_barra_x && mouse_x <= (abs_x + ctrl->Width)) {
                int metade = abs_y + (ctrl->Height / 2);
                int delta = (mouse_y < metade) ? -3 : 3;
                int novo = ctrl->ScrollY + delta;
                if (novo < 0) novo = 0;
                ctrl->ScrollY = novo;
                gui_set_prop((void*)ctrl->KernelHandle, PROP_SCROLL_Y, (uint64_t)novo);
            } else {
                TWebPage* kpg = (TWebPage*)ctrl->KernelHandle;
                if (kpg && kpg->Doc) {
                    int local_y = mouse_y - abs_y - 5;
                    int line = (local_y / 16) + kpg->ScrollY;
                    if (line >= 0 && line < kpg->Doc->lc) {
                        WebLine* wl = &kpg->Doc->lines[line];
                        if (wl->style == WEB_STYLE_LINK &&
                            wl->link_id >= 0 && wl->link_id < kpg->Doc->kc) {
                            if (ctrl->OnNavigate) ctrl->OnNavigate(ctrl, kpg->Doc->links[wl->link_id].url);
                        }
                    }
                }
            }
            return true;
        }

        /* =====================================================================
         * STRINGGRID v2 (Foco, Scroll, Seleção, Edição, Ordenação, Resize)
         * ===================================================================== */
        if (ctrl->Type == TYPE_STRINGGRID) {
            if (!ctrl->Enabled) return true;
            app->ActiveFocus = ctrl;
            g_focused_control = (void*)ctrl->KernelHandle;

            int local_x = mouse_x - abs_x - 2;
            int local_y = mouse_y - abs_y - 2;
            int row_h = (ctrl->DefaultRowHeight > 0) ? ctrl->DefaultRowHeight : 20;
            int fixed_h = ctrl->FixedRows * row_h;

            int ncols = (ctrl->ColCount < 16) ? ctrl->ColCount : 16;
            int col_wdt[16], col_off[16];
            int total_w = 0;
            for (int c = 0; c < ncols; c++) {
                col_wdt[c] = (ctrl->GridColWidths[c] > 0) ? ctrl->GridColWidths[c] : ctrl->DefaultColWidth;
                col_off[c] = total_w;
                total_w += col_wdt[c];
            }
            int fixed_w = (ctrl->FixedCols <= ncols) ? col_off[ctrl->FixedCols] : total_w;
            int usable_w = ctrl->Width - 16 - 4;
            bool show_hscroll = ((total_w - fixed_w) > (usable_w - fixed_w));

            // 1) ScrollBar VERTICAL
            int limite_barra_x = abs_x + ctrl->Width - 18;
            if (mouse_x >= limite_barra_x && mouse_x <= (abs_x + ctrl->Width)) {
                if (ctrl->Editing) GUI_Grid_EndEdit(ctrl, true);
                int metade = abs_y + (ctrl->Height / 2);
                GUI_Grid_SetScroll(ctrl, ctrl->ScrollY + (mouse_y < metade ? -1 : 1));
                return true;
            }

            // 2) ScrollBar HORIZONTAL
            if (show_hscroll && mouse_y >= abs_y + ctrl->Height - 18) {
                if (ctrl->Editing) GUI_Grid_EndEdit(ctrl, true);
                int metade = abs_x + 2 + (usable_w / 2);
                GUI_Grid_SetScrollX(ctrl, ctrl->ScrollX + (mouse_x < metade ? -1 : 1));
                return true;
            }

            // 3) MODO REDIMENSIONAMENTO
            if (ctrl->GridResizing) {
                int col = ctrl->GridResizeCol;
                int off = (col < ctrl->FixedCols) ? col_off[col] : col_off[col] - ctrl->ScrollX;
                int new_w = local_x - off;
                if (new_w < 24) new_w = 24;
                GUI_Grid_SetColWidth(ctrl, col, new_w);
                ctrl->GridResizing = false;
                return true;
            }

            // 4) Mapeia a LINHA
            int clicked_row;
            if (local_y < fixed_h) clicked_row = local_y / row_h;
            else clicked_row = ((local_y - fixed_h) / row_h) + ctrl->FixedRows + ctrl->ScrollY;

            // 5) Mapeia a COLUNA
            int clicked_col = -1;
            if (local_x < fixed_w) {
                int accx = 0;
                for (int c = 0; c < ctrl->FixedCols && c < ncols; c++) {
                    if (local_x >= accx && local_x < accx + col_wdt[c]) { clicked_col = c; break; }
                    accx += col_wdt[c];
                }
            } else {
                int accx = fixed_w;
                for (int c = ctrl->FixedCols + ctrl->ScrollX; c < ncols; c++) {
                    if (local_x >= accx && local_x < accx + col_wdt[c]) { clicked_col = c; break; }
                    accx += col_wdt[c];
                }
            }

            if (clicked_row < 0 || clicked_row >= ctrl->RowCount || clicked_col < 0) return true;

            // 6) CABEÇALHO: redimensionar OU ordenar
            if (clicked_row < ctrl->FixedRows && clicked_col >= ctrl->FixedCols) {
                int off = col_off[clicked_col] - ctrl->ScrollX;
                int right = off + col_wdt[clicked_col];
                if (local_x >= right - 4) {
                    ctrl->GridResizing = true;
                    ctrl->GridResizeCol = clicked_col;
                } else {
                    if (ctrl->SortColumn == clicked_col) ctrl->SortDirection = -ctrl->SortDirection;
                    else { ctrl->SortColumn = clicked_col; ctrl->SortDirection = 1; }
                    grid_sort_rows(ctrl, ctrl->SortColumn, ctrl->SortDirection);
                    uint64_t pk = ((uint64_t)(uint32_t)ctrl->SortColumn << 32) |
                                  (uint64_t)(uint32_t)ctrl->SortDirection;
                    gui_set_prop((void*)ctrl->KernelHandle, PROP_SORT, pk);
                    gui_set_prop((void*)ctrl->KernelHandle, PROP_CAPTION, (uintptr_t)ctrl->GridCells);
                }
                return true;
            }

            // 7) Célula de dados
            if (ctrl->Editing) GUI_Grid_EndEdit(ctrl, true);
            if (!ctrl->ReadOnly && !ctrl->Editing &&
                ctrl->SelectedRow == clicked_row && ctrl->SelectedCol == clicked_col &&
                clicked_row >= ctrl->FixedRows && clicked_col >= ctrl->FixedCols) {
                GUI_Grid_BeginEdit(ctrl, clicked_row, clicked_col);
            } else {
                GUI_Grid_SelectCell(ctrl, clicked_row, clicked_col);
                if (ctrl->OnItemClick != NULL) ctrl->OnItemClick(ctrl, clicked_row);
            }
            return true;
        }

        // --- Painel ---
        if (ctrl->Type == TYPE_PANEL) return true;
    }

    // Clicou fora de tudo
    if (app->ActiveFocus && app->ActiveFocus->Type == TYPE_STRINGGRID && app->ActiveFocus->Editing) {
        GUI_Grid_EndEdit(app->ActiveFocus, true);
    }

    if (modal_ctrl) return true;

    app->ActiveFocus = NULL;
    g_focused_control = NULL;
    return false;
}

/* ============================================================================
 * MOTOR CENTRAL DE EVENTOS (TECLADO)
 * ============================================================================ */
void GUI_ProcessKeyboard(TGUIEnvironment* app, char key) {
    if (!app || !app->ActiveFocus || key == 0) return;
    TGUIControl* ctrl = app->ActiveFocus;

    // PASSO 5: o teclado também respeita o modal
    if (g_modal_form) {
        TGUIControl* modal_ctrl = NULL;
        for (int i = 0; i < app->ControlCount; i++) {
            TGUIControl* c = app->Controls[i];
            if (c && c->Type == TYPE_FORM && (void*)c->KernelHandle == (void*)g_modal_form) {
                modal_ctrl = c;
                break;
            }
        }
        if (modal_ctrl) {
            bool dentro = false;
            for (TGUIControl* p = ctrl; p; p = p->Parent)
                if (p == modal_ctrl) { dentro = true; break; }
            if (!dentro) return;
        }
    }

    unsigned char ukey = (unsigned char)key;

    // --- TEdit: motor do componente ---
    if (ctrl->Type == TYPE_EDIT) {
        GUI_Edit_HandleKey(ctrl, key);
        return;
    }
    // --- TMemo: motor do componente ---
    else if (ctrl->Type == TYPE_MEMO) {
        GUI_Memo_HandleKey(ctrl, key);
        return;
    }
    // --- TComboBoxEx ---
    else if (ctrl->Type == TYPE_COMBOBOX_EX) {
        if (ctrl->ItemCount == 0) return;
        if (key == 27) GUI_ComboBoxEx_Close(ctrl);
        else if (key == 17 || key == 'w')
            GUI_ComboBoxEx_SetIndex(ctrl, (ctrl->ItemIndex - 1 + ctrl->ItemCount) % ctrl->ItemCount);
        else if (key == 18 || key == 's')
            GUI_ComboBoxEx_SetIndex(ctrl, (ctrl->ItemIndex + 1) % ctrl->ItemCount);
    }
    // --- TStringGrid ---
    else if (ctrl->Type == TYPE_STRINGGRID) {
        if (!ctrl->Enabled) return;

        if (ctrl->Editing) {
            if (key == 13) GUI_Grid_EndEdit(ctrl, true);
            else if (key == 27) GUI_Grid_EndEdit(ctrl, false);
            else if (key == '\b') {
                int len = strlen(ctrl->EditBuffer);
                if (len > 0) ctrl->EditBuffer[len - 1] = '\0';
            }
            else if (ukey >= 32 && ukey != 127) {
                int len = strlen(ctrl->EditBuffer);
                if (len < 63) {
                    ctrl->EditBuffer[len] = key;
                    ctrl->EditBuffer[len + 1] = '\0';
                }
            }
            return;
        }

        if (key == 17 || key == 'w') GUI_Grid_SetScroll(ctrl, ctrl->ScrollY - 1);
        else if (key == 18 || key == 's') GUI_Grid_SetScroll(ctrl, ctrl->ScrollY + 1);
        else if (key == 19 || key == 'a') GUI_Grid_SetScrollX(ctrl, ctrl->ScrollX - 1);
        else if (key == 20 || key == 'd') GUI_Grid_SetScrollX(ctrl, ctrl->ScrollX + 1);
        else if (key == 13 && !ctrl->ReadOnly) {
            GUI_Grid_BeginEdit(ctrl, ctrl->SelectedRow, ctrl->SelectedCol);
        }
    }
}
