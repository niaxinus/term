/*
 * term.c — egyszerű terminál-emulátor
 *
 *  • GTK3 + VTE ablak
 *  • Betűk antialiasing NÉLKÜL (pixelpontos, hint=FULL)
 *  • DPI-tudatos betűméret: a monitor fizikai DPI alapján skálázódik
 *  • Jobb klikk → Copy / Paste kontextusmenü
 *  • Ctrl+N → új fül
 *
 * Fordítás:
 *   gcc -O2 -Wall -Wextra -o term term.c $(pkg-config --cflags --libs vte-2.91)
 */

#include <gtk/gtk.h>
#include <vte/vte.h>
#include <math.h>
#include <string.h>
#include <stdlib.h>

/* ──────────────────────────── konfiguráció ──────────────────────────── */

#define BASE_FONT_FAMILY  "Monospace"
#define REF_DPI           96.0
#define BASE_PT           7.0

/* Alap szín-séma (sötét) */
static const GdkRGBA COLOR_FG   = { 0.85, 0.85, 0.85, 1.0 };
static const GdkRGBA COLOR_BG   = { 0.07, 0.07, 0.07, 1.0 };
static const GdkRGBA COLOR_CURS = { 0.90, 0.70, 0.10, 1.0 };

/* 16 ANSI szín (standard xterm-palette) */
static const GdkRGBA PALETTE[16] = {
    {0.000,0.000,0.000,1},{0.698,0.000,0.000,1},{0.000,0.600,0.000,1},{0.698,0.698,0.000,1},
    {0.350,0.550,1.000,1},{0.698,0.000,0.698,1},{0.000,0.698,0.698,1},{0.749,0.749,0.749,1},
    {0.498,0.498,0.498,1},{1.000,0.333,0.333,1},{0.333,1.000,0.333,1},{1.000,1.000,0.333,1},
    {0.550,0.720,1.000,1},{1.000,0.333,1.000,1},{0.333,1.000,1.000,1},{1.000,1.000,1.000,1},
};

/* ───────────────────────────── segéd-adatok ─────────────────────────── */

typedef struct {
    GtkWidget   *window;
    GtkNotebook *notebook;
    GtkWidget   *menu;
    int          tab_count;
    gboolean     copying;           /* re-entrancy guard */
} AppData;

/* előre-deklaráció */
static void new_tab(AppData *app);

/* ──────────────────────── DPI lekérdezés ────────────────────────────── */

static double get_monitor_dpi(GtkWidget *widget) {
    GdkScreen  *screen  = gtk_widget_get_screen(widget);
    GdkMonitor *monitor = gdk_display_get_monitor_at_window(
                              gtk_widget_get_display(widget),
                              gtk_widget_get_window(widget));

    if (!monitor)
        monitor = gdk_display_get_primary_monitor(
                      gtk_widget_get_display(widget));

    if (monitor) {
        GdkRectangle geom;
        gdk_monitor_get_geometry(monitor, &geom);
        int wmm = gdk_monitor_get_width_mm(monitor);
        if (wmm > 0)
            return geom.width * 25.4 / wmm;
    }

    double dpi = gdk_screen_get_resolution(screen);
    return (dpi > 0) ? dpi : REF_DPI;
}

/* ──────────────────── betűkészlet alkalmazása ───────────────────────── */

static void apply_font_to_vte(VteTerminal *vte, GtkWidget *window) {
    double dpi = get_monitor_dpi(window);
    double pt  = BASE_PT * (dpi / REF_DPI);
    pt = round(pt);
    if (pt < 6.0) pt = 6.0;

    char desc_str[128];
    snprintf(desc_str, sizeof(desc_str), "%s %.0f", BASE_FONT_FAMILY, pt);

    PangoFontDescription *fd = pango_font_description_from_string(desc_str);
    vte_terminal_set_font(vte, fd);
    pango_font_description_free(fd);

    cairo_font_options_t *fo = cairo_font_options_create();
    cairo_font_options_set_antialias(fo, CAIRO_ANTIALIAS_NONE);
    cairo_font_options_set_hint_style(fo, CAIRO_HINT_STYLE_FULL);
    cairo_font_options_set_hint_metrics(fo, CAIRO_HINT_METRICS_ON);
    vte_terminal_set_font_options(vte, fo);
    cairo_font_options_destroy(fo);
}

/* ──────────────────────── kontextusmenü ────────────────────────────── */

/* Az éppen aktív VTE lapot adja vissza */
static VteTerminal *active_vte(AppData *app) {
    int page = gtk_notebook_get_current_page(app->notebook);
    if (page < 0) return NULL;
    GtkWidget *scroll = gtk_notebook_get_nth_page(app->notebook, page);
    GtkWidget *vte    = gtk_bin_get_child(GTK_BIN(scroll));
    return VTE_TERMINAL(vte);
}

static void on_copy(GtkMenuItem *item, gpointer data) {
    (void)item;
    AppData *app = data;
    VteTerminal *vte = active_vte(app);
    if (vte) vte_terminal_copy_clipboard_format(vte, VTE_FORMAT_TEXT);
}

static void on_paste(GtkMenuItem *item, gpointer data) {
    (void)item;
    AppData *app = data;
    VteTerminal *vte = active_vte(app);
    if (vte) vte_terminal_paste_clipboard(vte);
}

static void on_new_tab_menu(GtkMenuItem *item, gpointer data) {
    (void)item;
    new_tab(data);
}

static GtkWidget *build_menu(AppData *app) {
    GtkWidget *menu   = gtk_menu_new();
    GtkWidget *copy   = gtk_menu_item_new_with_label("Másolás  (Ctrl+Shift+C)");
    GtkWidget *paste  = gtk_menu_item_new_with_label("Beillesztés  (Ctrl+Shift+V)");
    GtkWidget *sep1   = gtk_separator_menu_item_new();
    GtkWidget *newtab = gtk_menu_item_new_with_label("Új fül  (Ctrl+N)");

    gtk_menu_shell_append(GTK_MENU_SHELL(menu), copy);
    gtk_menu_shell_append(GTK_MENU_SHELL(menu), sep1);
    gtk_menu_shell_append(GTK_MENU_SHELL(menu), paste);
    gtk_menu_shell_append(GTK_MENU_SHELL(menu), gtk_separator_menu_item_new());
    gtk_menu_shell_append(GTK_MENU_SHELL(menu), newtab);

    g_signal_connect(copy,   "activate", G_CALLBACK(on_copy),         app);
    g_signal_connect(paste,  "activate", G_CALLBACK(on_paste),        app);
    g_signal_connect(newtab, "activate", G_CALLBACK(on_new_tab_menu), app);

    gtk_widget_show_all(menu);
    return menu;
}

/* ──────────────────── globális vágólap ─────────────────────────────── */

static void on_selection_changed(VteTerminal *vte, gpointer data) {
    AppData *app = data;
    if (app->copying) return;
    if (vte_terminal_get_has_selection(vte)) {
        app->copying = TRUE;
        vte_terminal_copy_clipboard_format(vte, VTE_FORMAT_TEXT);
        app->copying = FALSE;
    }
}

/* ──────────────────── egér-klikk kezelő ────────────────────────────── */

static gboolean on_button_press(GtkWidget *widget, GdkEventButton *ev,
                                gpointer data) {
    (void)widget;
    AppData *app = data;

    if (ev->type == GDK_BUTTON_PRESS && ev->button == 3) {
        gtk_menu_popup_at_pointer(GTK_MENU(app->menu), (GdkEvent *)ev);
        return TRUE;
    }
    return FALSE;
}

/* ──────────────────────── Ctrl+N billentyű ─────────────────────────── */

static gboolean on_key_press(GtkWidget *widget, GdkEventKey *ev, gpointer data) {
    (void)widget;
    AppData *app = data;

    if ((ev->state & GDK_CONTROL_MASK) && !(ev->state & GDK_SHIFT_MASK) &&
        (ev->keyval == GDK_KEY_n || ev->keyval == GDK_KEY_N)) {
        new_tab(app);
        return TRUE;
    }
    return FALSE;
}

/* ───────────── shell kilépett → fül bezárása ───────────────────────── */

static void on_child_exit(VteTerminal *vte, gint status, gpointer data) {
    (void)status;
    AppData *app = data;

    /* a scrolled window a fül tartalma */
    GtkWidget *scroll = gtk_widget_get_parent(GTK_WIDGET(vte));
    int page = gtk_notebook_page_num(app->notebook, scroll);
    if (page >= 0)
        gtk_notebook_remove_page(app->notebook, page);

    app->tab_count--;
    if (app->tab_count <= 0)
        gtk_widget_destroy(app->window);
}

/* ──────────────────────── fül létrehozása ───────────────────────────── */

static void on_vte_realize(GtkWidget *widget, gpointer data) {
    AppData *app = data;
    apply_font_to_vte(VTE_TERMINAL(widget), app->window);
}

static void new_tab(AppData *app) {
    app->tab_count++;
    int n = app->tab_count;

    /* VTE */
    VteTerminal *vte = VTE_TERMINAL(vte_terminal_new());

    vte_terminal_set_colors(vte, &COLOR_FG, &COLOR_BG,
                            PALETTE, G_N_ELEMENTS(PALETTE));
    vte_terminal_set_color_cursor(vte, &COLOR_CURS);
    vte_terminal_set_cursor_shape(vte, VTE_CURSOR_SHAPE_BLOCK);
    vte_terminal_set_cursor_blink_mode(vte, VTE_CURSOR_BLINK_ON);
    vte_terminal_set_scrollback_lines(vte, 10000);
    vte_terminal_set_word_char_exceptions(vte, "-A-Za-z0-9,./?%&#@_~");

    gtk_widget_add_events(GTK_WIDGET(vte), GDK_BUTTON_PRESS_MASK);
    g_signal_connect(vte, "realize",            G_CALLBACK(on_vte_realize),      app);
    g_signal_connect(vte, "button-press-event", G_CALLBACK(on_button_press),     app);
    g_signal_connect(vte, "child-exited",       G_CALLBACK(on_child_exit),       app);
    g_signal_connect(vte, "selection-changed",  G_CALLBACK(on_selection_changed), app);

    /* Scrolled window */
    GtkWidget *scroll = gtk_scrolled_window_new(NULL, NULL);
    gtk_scrolled_window_set_policy(GTK_SCROLLED_WINDOW(scroll),
                                   GTK_POLICY_NEVER, GTK_POLICY_ALWAYS);
    gtk_container_add(GTK_CONTAINER(scroll), GTK_WIDGET(vte));

    /* Fül-cimke */
    char label[16];
    snprintf(label, sizeof(label), "  %d  ", n);
    gtk_notebook_append_page(app->notebook, scroll,
                             gtk_label_new(label));
    gtk_notebook_set_current_page(app->notebook, -1);  /* utolsó fül */
    gtk_widget_show_all(scroll);

    /* Shell */
    const char *shell = g_getenv("SHELL");
    if (!shell || shell[0] == '\0') shell = "/bin/bash";
    char *argv_shell[] = { (char *)shell, NULL };

    vte_terminal_spawn_async(
        vte,
        VTE_PTY_DEFAULT,
        NULL, argv_shell, NULL,
        G_SPAWN_DEFAULT,
        NULL, NULL, NULL,
        -1, NULL, NULL, NULL);
}

/* ───────────────────────────── main ────────────────────────────────── */

int main(int argc, char *argv[]) {
    gtk_init(&argc, &argv);

    AppData *app = g_new0(AppData, 1);

    /* Ablak */
    app->window = gtk_window_new(GTK_WINDOW_TOPLEVEL);
    gtk_window_set_title(GTK_WINDOW(app->window), "term");
    gtk_window_set_default_size(GTK_WINDOW(app->window), 900, 600);
    g_signal_connect(app->window, "destroy",       G_CALLBACK(gtk_main_quit), NULL);
    g_signal_connect(app->window, "key-press-event", G_CALLBACK(on_key_press), app);

    /* Notebook (fülek) */
    app->notebook = GTK_NOTEBOOK(gtk_notebook_new());
    gtk_notebook_set_tab_pos(app->notebook, GTK_POS_TOP);
    gtk_notebook_set_scrollable(app->notebook, TRUE);
    gtk_container_add(GTK_CONTAINER(app->window), GTK_WIDGET(app->notebook));

    /* Kontextusmenü */
    app->menu = build_menu(app);

    /* Első fül */
    new_tab(app);

    gtk_widget_show_all(app->window);
    gtk_main();

    g_free(app);
    return 0;
}
