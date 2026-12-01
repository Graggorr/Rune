#include <gtk/gtk.h>
#include <gtksourceview/gtksource.h>

#define APP_ID "dev.rune.Editor"

typedef struct {
  GtkWidget *page;
  GtkSourceView *view;
  GtkSourceBuffer *buf;
  GtkSourceFile *file;
  GtkSourceSearchContext *search;
  GtkLabel *label;
  char *untitled;
} Tab;

typedef struct {
  GtkWidget *page;
  gboolean close;
} SaveCtx;

static GtkApplication *app;
static GtkWindow *win;
static GtkNotebook *nb;
static GtkRevealer *findbar;
static GtkWidget *find_entry, *replace_entry, *replace_box, *count_label, *status_label;
static GtkSourceSearchSettings *search_settings;
static GtkCssProvider *font_css;
static int font_size = 11, default_font_size = 11;
static gboolean wrap;
static gboolean quitting;
static int untitled_seq;
static const char *scheme_id = "Adwaita";
static char *mono_family;

static void continue_quit(void);
static Tab *new_tab(void);
static void request_close(GtkWidget *page);

static Tab *tab_of(GtkWidget *page) {
  return page ? g_object_get_data(G_OBJECT(page), "tab") : NULL;
}

static Tab *current_tab(void) {
  if (!nb) return NULL;
  int n = gtk_notebook_get_current_page(nb);
  return n < 0 ? NULL : tab_of(gtk_notebook_get_nth_page(nb, n));
}

static void tab_free(gpointer data) {
  Tab *t = data;
  g_clear_object(&t->search);
  g_clear_object(&t->file);
  g_free(t->untitled);
  g_free(t);
}

static GtkTextBuffer *tbuf(Tab *t) { return GTK_TEXT_BUFFER(t->buf); }

static gboolean tab_modified(Tab *t) { return gtk_text_buffer_get_modified(tbuf(t)); }

static char *tab_name(Tab *t) {
  GFile *loc = gtk_source_file_get_location(t->file);
  return loc ? g_file_get_basename(loc) : g_strdup(t->untitled);
}

static void error_dialog(const char *msg, const char *detail) {
  GtkAlertDialog *d = gtk_alert_dialog_new("%s", msg);
  gtk_alert_dialog_set_detail(d, detail);
  gtk_alert_dialog_show(d, win);
  g_object_unref(d);
}

static void update_title(Tab *t) {
  char *name = tab_name(t);
  char *title = g_strdup_printf("%s%s — Rune", tab_modified(t) ? "● " : "", name);
  gtk_window_set_title(win, title);
  g_free(title);
  g_free(name);
}

static void update_label(Tab *t) {
  if (!t) return;
  char *name = tab_name(t);
  char *text = g_strdup_printf("%s%s", tab_modified(t) ? "● " : "", name);
  gtk_label_set_text(t->label, text);
  GFile *loc = gtk_source_file_get_location(t->file);
  char *path = loc ? g_file_get_parse_name(loc) : NULL;
  gtk_widget_set_tooltip_text(GTK_WIDGET(t->label), path);
  if (t == current_tab()) update_title(t);
  g_free(path);
  g_free(text);
  g_free(name);
}

static void update_status(Tab *t) {
  if (!t || t != current_tab()) return;
  GtkTextIter it;
  gtk_text_buffer_get_iter_at_mark(tbuf(t), &it, gtk_text_buffer_get_insert(tbuf(t)));
  GtkSourceLanguage *lang = gtk_source_buffer_get_language(t->buf);
  const GtkSourceEncoding *enc = gtk_source_file_get_encoding(t->file);
  const char *nl;
  switch (gtk_source_file_get_newline_type(t->file)) {
    case GTK_SOURCE_NEWLINE_TYPE_CR_LF: nl = "CRLF"; break;
    case GTK_SOURCE_NEWLINE_TYPE_CR: nl = "CR"; break;
    default: nl = "LF";
  }
  char *s = g_strdup_printf("Ln %d, Col %u    %s    %s    %s%s",
                            gtk_text_iter_get_line(&it) + 1,
                            gtk_source_view_get_visual_column(t->view, &it) + 1,
                            lang ? gtk_source_language_get_name(lang) : "Plain Text",
                            enc ? gtk_source_encoding_get_charset(enc) : "UTF-8", nl,
                            wrap ? "    Wrap" : "");
  gtk_label_set_text(GTK_LABEL(status_label), s);
  g_free(s);
}

static void update_count(void) {
  Tab *t = current_tab();
  if (!t) return;
  const char *txt = gtk_source_search_settings_get_search_text(search_settings);
  int count = gtk_source_search_context_get_occurrences_count(t->search);
  if (!txt || count < 0) {
    gtk_label_set_text(GTK_LABEL(count_label), "");
    return;
  }
  if (count == 0) {
    gtk_label_set_text(GTK_LABEL(count_label), "No results");
    return;
  }
  GtkTextIter s, e;
  gtk_text_buffer_get_selection_bounds(tbuf(t), &s, &e);
  int pos = gtk_source_search_context_get_occurrence_position(t->search, &s, &e);
  char *str = pos > 0 ? g_strdup_printf("%d of %d", pos, count) : g_strdup_printf("%d found", count);
  gtk_label_set_text(GTK_LABEL(count_label), str);
  g_free(str);
}

static void set_language(Tab *t) {
  GFile *loc = gtk_source_file_get_location(t->file);
  if (!loc) return;
  char *base = g_file_get_basename(loc);
  char *ct = g_content_type_guess(base, NULL, 0, NULL);
  GtkSourceLanguage *l = gtk_source_language_manager_guess_language(
      gtk_source_language_manager_get_default(), base, ct);
  gtk_source_buffer_set_language(t->buf, l);
  g_free(ct);
  g_free(base);
}

static void set_font_size(int size) {
  font_size = CLAMP(size, 6, 48);
  char *css = g_strdup_printf(".rune-view { font-family: \"%s\", monospace; font-size: %dpt; }",
                              mono_family ? mono_family : "monospace", font_size);
  gtk_css_provider_load_from_string(font_css, css);
  g_free(css);
}

static void remove_page(GtkWidget *page) {
  int n = gtk_notebook_page_num(nb, page);
  if (n >= 0) gtk_notebook_remove_page(nb, n);
  if (quitting) {
    continue_quit();
    return;
  }
  if (gtk_notebook_get_n_pages(nb) == 0) new_tab();
}

static void load_done(GObject *src, GAsyncResult *res, gpointer data) {
  GtkWidget *page = data;
  Tab *t = tab_of(page);
  GError *err = NULL;
  if (!gtk_source_file_loader_load_finish(GTK_SOURCE_FILE_LOADER(src), res, &err)) {
    if (!g_error_matches(err, G_IO_ERROR, G_IO_ERROR_NOT_FOUND)) {
      error_dialog("Could not open file", err->message);
      gtk_source_file_set_location(t->file, NULL);
    }
    g_error_free(err);
  }
  GtkTextIter start;
  gtk_text_buffer_get_start_iter(tbuf(t), &start);
  gtk_text_buffer_place_cursor(tbuf(t), &start);
  gtk_text_buffer_set_modified(tbuf(t), FALSE);
  set_language(t);
  update_label(t);
  update_status(t);
  g_object_unref(src);
  g_object_unref(page);
}

static void load_into(Tab *t, GFile *file) {
  gtk_source_file_set_location(t->file, file);
  update_label(t);
  GtkSourceFileLoader *l = gtk_source_file_loader_new(t->buf, t->file);
  gtk_source_file_loader_load_async(l, G_PRIORITY_DEFAULT, NULL, NULL, NULL, NULL, load_done,
                                    g_object_ref(t->page));
}

static void open_file(GFile *file) {
  int n = gtk_notebook_get_n_pages(nb);
  for (int i = 0; i < n; i++) {
    GFile *loc = gtk_source_file_get_location(tab_of(gtk_notebook_get_nth_page(nb, i))->file);
    if (loc && g_file_equal(loc, file)) {
      gtk_notebook_set_current_page(nb, i);
      return;
    }
  }
  Tab *t = current_tab();
  gboolean reusable = t && !gtk_source_file_get_location(t->file) && !tab_modified(t) &&
                      gtk_text_buffer_get_char_count(tbuf(t)) == 0;
  if (!reusable) t = new_tab();
  load_into(t, file);
}

static void save_done(GObject *src, GAsyncResult *res, gpointer data) {
  SaveCtx *c = data;
  Tab *t = tab_of(c->page);
  GError *err = NULL;
  if (!gtk_source_file_saver_save_finish(GTK_SOURCE_FILE_SAVER(src), res, &err)) {
    error_dialog("Could not save file", err->message);
    g_error_free(err);
    quitting = FALSE;
  } else if (t) {
    gtk_text_buffer_set_modified(tbuf(t), FALSE);
    set_language(t);
    update_label(t);
    update_status(t);
    if (c->close) remove_page(c->page);
  }
  g_object_unref(src);
  g_object_unref(c->page);
  g_free(c);
}

static void do_save(SaveCtx *c, GFile *target) {
  Tab *t = tab_of(c->page);
  GtkSourceFileSaver *s = target ? gtk_source_file_saver_new_with_target(t->buf, t->file, target)
                                 : gtk_source_file_saver_new(t->buf, t->file);
  gtk_source_file_saver_set_flags(s, GTK_SOURCE_FILE_SAVER_FLAGS_IGNORE_MODIFICATION_TIME);
  gtk_source_file_saver_save_async(s, G_PRIORITY_DEFAULT, NULL, NULL, NULL, NULL, save_done, c);
}

static void save_as_done(GObject *src, GAsyncResult *res, gpointer data) {
  SaveCtx *c = data;
  GFile *f = gtk_file_dialog_save_finish(GTK_FILE_DIALOG(src), res, NULL);
  if (!f) {
    if (c->close) quitting = FALSE;
    g_object_unref(c->page);
    g_free(c);
    return;
  }
  do_save(c, f);
  g_object_unref(f);
}

static void save_tab(Tab *t, gboolean as, gboolean close) {
  SaveCtx *c = g_new0(SaveCtx, 1);
  c->page = g_object_ref(t->page);
  c->close = close;
  GFile *loc = gtk_source_file_get_location(t->file);
  if (loc && !as) {
    do_save(c, NULL);
    return;
  }
  GtkFileDialog *d = gtk_file_dialog_new();
  if (loc) {
    gtk_file_dialog_set_initial_file(d, loc);
  } else {
    char *name = g_strdup_printf("%s.txt", t->untitled);
    gtk_file_dialog_set_initial_name(d, name);
    g_free(name);
  }
  gtk_file_dialog_save(d, win, NULL, save_as_done, c);
  g_object_unref(d);
}

static void close_choice(GObject *src, GAsyncResult *res, gpointer data) {
  GtkWidget *page = data;
  int r = gtk_alert_dialog_choose_finish(GTK_ALERT_DIALOG(src), res, NULL);
  if (r == 1) {
    remove_page(page);
  } else if (r == 2) {
    save_tab(tab_of(page), FALSE, TRUE);
  } else {
    quitting = FALSE;
  }
  g_object_unref(page);
}

static void request_close(GtkWidget *page) {
  Tab *t = tab_of(page);
  if (!tab_modified(t)) {
    remove_page(page);
    return;
  }
  gtk_notebook_set_current_page(nb, gtk_notebook_page_num(nb, page));
  char *name = tab_name(t);
  GtkAlertDialog *d = gtk_alert_dialog_new("Save changes to “%s”?", name);
  gtk_alert_dialog_set_detail(d, "Your changes will be lost if you don't save them.");
  const char *buttons[] = {"Cancel", "Discard", "Save", NULL};
  gtk_alert_dialog_set_buttons(d, buttons);
  gtk_alert_dialog_set_cancel_button(d, 0);
  gtk_alert_dialog_set_default_button(d, 2);
  gtk_alert_dialog_choose(d, win, NULL, close_choice, g_object_ref(page));
  g_object_unref(d);
  g_free(name);
}

static void continue_quit(void) {
  int n = gtk_notebook_get_n_pages(nb);
  for (int i = 0; i < n; i++) {
    GtkWidget *p = gtk_notebook_get_nth_page(nb, i);
    if (tab_modified(tab_of(p))) {
      request_close(p);
      return;
    }
  }
  gtk_window_destroy(win);
}

static void on_modified(GtkTextBuffer *b, gpointer page) { update_label(tab_of(page)); }

static void on_cursor(GObject *o, GParamSpec *p, gpointer page) {
  update_status(tab_of(page));
  if (gtk_revealer_get_reveal_child(findbar) && tab_of(page) == current_tab()) update_count();
}

static void on_count(GObject *o, GParamSpec *p, gpointer page) {
  if (tab_of(page) == current_tab()) update_count();
}

static gboolean on_scroll(GtkEventControllerScroll *c, double dx, double dy, gpointer d) {
  GdkModifierType st = gtk_event_controller_get_current_event_state(GTK_EVENT_CONTROLLER(c));
  if (!(st & GDK_CONTROL_MASK) || dy == 0) return FALSE;
  set_font_size(font_size + (dy < 0 ? 1 : -1));
  return TRUE;
}

static void on_tab_middle(GtkGestureClick *g, int n, double x, double y, gpointer page) {
  request_close(page);
}

static Tab *new_tab(void) {
  Tab *t = g_new0(Tab, 1);
  t->untitled = g_strdup_printf("Untitled %d", ++untitled_seq);
  t->buf = gtk_source_buffer_new(NULL);
  gtk_source_buffer_set_style_scheme(
      t->buf, gtk_source_style_scheme_manager_get_scheme(
                  gtk_source_style_scheme_manager_get_default(), scheme_id));
  gtk_source_buffer_set_highlight_matching_brackets(t->buf, TRUE);
  t->view = GTK_SOURCE_VIEW(gtk_source_view_new_with_buffer(t->buf));
  g_object_unref(t->buf);
  gtk_source_view_set_show_line_numbers(t->view, TRUE);
  gtk_source_view_set_highlight_current_line(t->view, TRUE);
  gtk_source_view_set_auto_indent(t->view, TRUE);
  gtk_source_view_set_indent_on_tab(t->view, TRUE);
  gtk_source_view_set_tab_width(t->view, 4);
  gtk_source_view_set_smart_home_end(t->view, GTK_SOURCE_SMART_HOME_END_BEFORE);
  gtk_text_view_set_monospace(GTK_TEXT_VIEW(t->view), TRUE);
  gtk_text_view_set_left_margin(GTK_TEXT_VIEW(t->view), 6);
  gtk_text_view_set_wrap_mode(GTK_TEXT_VIEW(t->view), wrap ? GTK_WRAP_WORD_CHAR : GTK_WRAP_NONE);
  gtk_widget_add_css_class(GTK_WIDGET(t->view), "rune-view");
  t->file = gtk_source_file_new();
  t->search = gtk_source_search_context_new(t->buf, search_settings);

  GtkWidget *sw = gtk_scrolled_window_new();
  gtk_scrolled_window_set_child(GTK_SCROLLED_WINDOW(sw), GTK_WIDGET(t->view));
  gtk_widget_set_hexpand(sw, TRUE);
  gtk_widget_set_vexpand(sw, TRUE);
  t->page = sw;
  g_object_set_data_full(G_OBJECT(sw), "tab", t, tab_free);

  GtkEventController *scroll = gtk_event_controller_scroll_new(GTK_EVENT_CONTROLLER_SCROLL_VERTICAL);
  gtk_event_controller_set_propagation_phase(scroll, GTK_PHASE_CAPTURE);
  g_signal_connect(scroll, "scroll", G_CALLBACK(on_scroll), NULL);
  gtk_widget_add_controller(sw, scroll);

  GtkWidget *box = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 4);
  GtkWidget *label = gtk_label_new(NULL);
  t->label = GTK_LABEL(label);
  GtkWidget *close = gtk_button_new_from_icon_name("window-close-symbolic");
  gtk_widget_add_css_class(close, "flat");
  gtk_widget_set_focus_on_click(close, FALSE);
  g_signal_connect_swapped(close, "clicked", G_CALLBACK(request_close), sw);
  GtkGesture *mid = gtk_gesture_click_new();
  gtk_gesture_single_set_button(GTK_GESTURE_SINGLE(mid), GDK_BUTTON_MIDDLE);
  g_signal_connect(mid, "pressed", G_CALLBACK(on_tab_middle), sw);
  gtk_widget_add_controller(box, GTK_EVENT_CONTROLLER(mid));
  gtk_box_append(GTK_BOX(box), label);
  gtk_box_append(GTK_BOX(box), close);

  g_signal_connect(t->buf, "modified-changed", G_CALLBACK(on_modified), sw);
  g_signal_connect(t->buf, "notify::cursor-position", G_CALLBACK(on_cursor), sw);
  g_signal_connect(t->search, "notify::occurrences-count", G_CALLBACK(on_count), sw);

  int i = gtk_notebook_append_page(nb, sw, box);
  gtk_notebook_set_tab_reorderable(nb, sw, TRUE);
  gtk_notebook_set_current_page(nb, i);
  update_label(t);
  update_status(t);
  gtk_widget_grab_focus(GTK_WIDGET(t->view));
  return t;
}

static void find(gboolean fwd) {
  Tab *t = current_tab();
  if (!t || !gtk_source_search_settings_get_search_text(search_settings)) return;
  GtkTextIter s, e, ms, me;
  gtk_text_buffer_get_selection_bounds(tbuf(t), &s, &e);
  gboolean ok = fwd ? gtk_source_search_context_forward(t->search, &e, &ms, &me, NULL)
                    : gtk_source_search_context_backward(t->search, &s, &ms, &me, NULL);
  if (ok) {
    gtk_text_buffer_select_range(tbuf(t), &ms, &me);
    gtk_text_view_scroll_to_mark(GTK_TEXT_VIEW(t->view), gtk_text_buffer_get_insert(tbuf(t)), 0.1,
                                 FALSE, 0, 0);
  }
  update_count();
}

static void on_search_changed(GtkSearchEntry *e, gpointer d) {
  const char *txt = gtk_editable_get_text(GTK_EDITABLE(find_entry));
  gtk_source_search_settings_set_search_text(search_settings, *txt ? txt : NULL);
  Tab *t = current_tab();
  if (t && *txt) {
    GtkTextIter s, ms, me;
    gtk_text_buffer_get_selection_bounds(tbuf(t), &s, NULL);
    if (gtk_source_search_context_forward(t->search, &s, &ms, &me, NULL)) {
      gtk_text_buffer_select_range(tbuf(t), &ms, &me);
      gtk_text_view_scroll_to_mark(GTK_TEXT_VIEW(t->view), gtk_text_buffer_get_insert(tbuf(t)),
                                   0.1, FALSE, 0, 0);
    }
  }
  update_count();
}

static void show_find(gboolean replace) {
  Tab *t = current_tab();
  if (t) {
    GtkTextIter s, e;
    if (gtk_text_buffer_get_selection_bounds(tbuf(t), &s, &e) &&
        gtk_text_iter_get_line(&s) == gtk_text_iter_get_line(&e)) {
      char *txt = gtk_text_iter_get_text(&s, &e);
      gtk_editable_set_text(GTK_EDITABLE(find_entry), txt);
      g_free(txt);
    }
  }
  const char *txt = gtk_editable_get_text(GTK_EDITABLE(find_entry));
  gtk_source_search_settings_set_search_text(search_settings, *txt ? txt : NULL);
  gtk_widget_set_visible(replace_box, replace);
  gtk_revealer_set_reveal_child(findbar, TRUE);
  gtk_widget_grab_focus(find_entry);
  gtk_editable_select_region(GTK_EDITABLE(find_entry), 0, -1);
  update_count();
}

static void hide_find(void) {
  gtk_revealer_set_reveal_child(findbar, FALSE);
  gtk_source_search_settings_set_search_text(search_settings, NULL);
  Tab *t = current_tab();
  if (t) gtk_widget_grab_focus(GTK_WIDGET(t->view));
}

static void replace_one(void) {
  Tab *t = current_tab();
  if (!t || !gtk_source_search_settings_get_search_text(search_settings)) return;
  GtkTextIter s, e;
  gtk_text_buffer_get_selection_bounds(tbuf(t), &s, &e);
  gtk_source_search_context_replace(t->search, &s, &e,
                                    gtk_editable_get_text(GTK_EDITABLE(replace_entry)), -1, NULL);
  find(TRUE);
}

static void replace_all(void) {
  Tab *t = current_tab();
  if (!t || !gtk_source_search_settings_get_search_text(search_settings)) return;
  guint n = gtk_source_search_context_replace_all(
      t->search, gtk_editable_get_text(GTK_EDITABLE(replace_entry)), -1, NULL);
  char *s = g_strdup_printf("Replaced %u", n);
  gtk_label_set_text(GTK_LABEL(count_label), s);
  g_free(s);
}

static gboolean on_find_key(GtkEventControllerKey *k, guint keyval, guint code,
                            GdkModifierType st, gpointer d) {
  if (keyval == GDK_KEY_Escape) {
    hide_find();
    return TRUE;
  }
  if ((keyval == GDK_KEY_Return || keyval == GDK_KEY_KP_Enter) && (st & GDK_SHIFT_MASK) &&
      GPOINTER_TO_INT(d)) {
    find(FALSE);
    return TRUE;
  }
  return FALSE;
}

static void on_case_toggled(GtkToggleButton *b, gpointer d) {
  gtk_source_search_settings_set_case_sensitive(search_settings, gtk_toggle_button_get_active(b));
}

static void on_switch_page(GtkNotebook *n, GtkWidget *page, guint num, gpointer d) {
  Tab *t = tab_of(page);
  if (!t) return;
  update_title(t);
  update_status(t);
  update_count();
}

static void on_pages_changed(GtkNotebook *n, GtkWidget *child, guint num, gpointer d) {
  gtk_notebook_set_show_tabs(nb, gtk_notebook_get_n_pages(nb) > 1);
}

static gboolean on_close_request(GtkWindow *w, gpointer d) {
  quitting = TRUE;
  continue_quit();
  return TRUE;
}

static void on_destroy(GtkWidget *w, gpointer d) {
  win = NULL;
  nb = NULL;
}

static gboolean on_drop(GtkDropTarget *dt, const GValue *v, double x, double y, gpointer d) {
  GSList *files = gdk_file_list_get_files(g_value_get_boxed(v));
  for (GSList *l = files; l; l = l->next) open_file(l->data);
  g_slist_free(files);
  return TRUE;
}

static void open_done(GObject *src, GAsyncResult *res, gpointer d) {
  GListModel *files = gtk_file_dialog_open_multiple_finish(GTK_FILE_DIALOG(src), res, NULL);
  if (!files) return;
  guint n = g_list_model_get_n_items(files);
  for (guint i = 0; i < n; i++) {
    GFile *f = g_list_model_get_item(files, i);
    open_file(f);
    g_object_unref(f);
  }
  g_object_unref(files);
}

static void act_new(GSimpleAction *a, GVariant *p, gpointer d) { new_tab(); }

static void act_open(GSimpleAction *a, GVariant *p, gpointer d) {
  GtkFileDialog *dlg = gtk_file_dialog_new();
  Tab *t = current_tab();
  GFile *loc = t ? gtk_source_file_get_location(t->file) : NULL;
  if (loc) {
    GFile *dir = g_file_get_parent(loc);
    gtk_file_dialog_set_initial_folder(dlg, dir);
    g_object_unref(dir);
  }
  gtk_file_dialog_open_multiple(dlg, win, NULL, open_done, NULL);
  g_object_unref(dlg);
}

static void act_save(GSimpleAction *a, GVariant *p, gpointer d) {
  Tab *t = current_tab();
  if (t) save_tab(t, FALSE, FALSE);
}

static void act_save_as(GSimpleAction *a, GVariant *p, gpointer d) {
  Tab *t = current_tab();
  if (t) save_tab(t, TRUE, FALSE);
}

static void act_close_tab(GSimpleAction *a, GVariant *p, gpointer d) {
  Tab *t = current_tab();
  if (t) request_close(t->page);
}

static void act_find(GSimpleAction *a, GVariant *p, gpointer d) { show_find(FALSE); }
static void act_replace(GSimpleAction *a, GVariant *p, gpointer d) { show_find(TRUE); }
static void act_find_next(GSimpleAction *a, GVariant *p, gpointer d) { find(TRUE); }
static void act_find_prev(GSimpleAction *a, GVariant *p, gpointer d) { find(FALSE); }
static void act_quit(GSimpleAction *a, GVariant *p, gpointer d) {
  if (win) gtk_window_close(win);
}
static void act_zoom_in(GSimpleAction *a, GVariant *p, gpointer d) { set_font_size(font_size + 1); }
static void act_zoom_out(GSimpleAction *a, GVariant *p, gpointer d) { set_font_size(font_size - 1); }
static void act_zoom_reset(GSimpleAction *a, GVariant *p, gpointer d) { set_font_size(default_font_size); }

static void act_next_tab(GSimpleAction *a, GVariant *p, gpointer d) {
  int n = gtk_notebook_get_n_pages(nb);
  gtk_notebook_set_current_page(nb, (gtk_notebook_get_current_page(nb) + 1) % n);
}

static void act_prev_tab(GSimpleAction *a, GVariant *p, gpointer d) {
  int n = gtk_notebook_get_n_pages(nb);
  gtk_notebook_set_current_page(nb, (gtk_notebook_get_current_page(nb) + n - 1) % n);
}

static void act_wrap(GSimpleAction *a, GVariant *p, gpointer d) {
  GVariant *st = g_action_get_state(G_ACTION(a));
  wrap = !g_variant_get_boolean(st);
  g_variant_unref(st);
  g_simple_action_set_state(a, g_variant_new_boolean(wrap));
  int n = gtk_notebook_get_n_pages(nb);
  for (int i = 0; i < n; i++)
    gtk_text_view_set_wrap_mode(GTK_TEXT_VIEW(tab_of(gtk_notebook_get_nth_page(nb, i))->view),
                                wrap ? GTK_WRAP_WORD_CHAR : GTK_WRAP_NONE);
  update_status(current_tab());
}

static char *iface_setting(const char *key) {
  char *v = NULL;
  GSettingsSchemaSource *src = g_settings_schema_source_get_default();
  GSettingsSchema *sc = src ? g_settings_schema_source_lookup(src, "org.gnome.desktop.interface", TRUE) : NULL;
  if (sc) {
    if (g_settings_schema_has_key(sc, key)) {
      GSettings *s = g_settings_new("org.gnome.desktop.interface");
      v = g_settings_get_string(s, key);
      g_object_unref(s);
    }
    g_settings_schema_unref(sc);
  }
  return v;
}


static gboolean prefers_dark(void) {
  char *v = iface_setting("color-scheme");
  gboolean dark = g_strcmp0(v, "prefer-dark") == 0;
  g_free(v);
  if (!dark) {
    char *theme = NULL;
    g_object_get(gtk_settings_get_default(), "gtk-theme-name", &theme, NULL);
    if (theme) {
      char *low = g_ascii_strdown(theme, -1);
      dark = strstr(low, "dark") != NULL;
      g_free(low);
      g_free(theme);
    }
  }
  return dark;
}

static GtkWidget *icon_button(const char *icon, const char *tip, const char *action) {
  GtkWidget *b = gtk_button_new_from_icon_name(icon);
  gtk_widget_set_tooltip_text(b, tip);
  if (action) gtk_actionable_set_action_name(GTK_ACTIONABLE(b), action);
  return b;
}

static GMenuModel *build_menu(void) {
  GMenu *m = g_menu_new();
  GMenu *s1 = g_menu_new();
  g_menu_append(s1, "New Tab", "app.new");
  g_menu_append(s1, "Open…", "app.open");
  g_menu_append(s1, "Save", "app.save");
  g_menu_append(s1, "Save As…", "app.save-as");
  GMenu *s2 = g_menu_new();
  g_menu_append(s2, "Find…", "app.find");
  g_menu_append(s2, "Replace…", "app.replace");
  g_menu_append(s2, "Word Wrap", "app.wrap");
  GMenu *s3 = g_menu_new();
  g_menu_append(s3, "Zoom In", "app.zoom-in");
  g_menu_append(s3, "Zoom Out", "app.zoom-out");
  g_menu_append(s3, "Reset Zoom", "app.zoom-reset");
  GMenu *s4 = g_menu_new();
  g_menu_append(s4, "Close Tab", "app.close-tab");
  g_menu_append(s4, "Quit", "app.quit");
  g_menu_append_section(m, NULL, G_MENU_MODEL(s1));
  g_menu_append_section(m, NULL, G_MENU_MODEL(s2));
  g_menu_append_section(m, NULL, G_MENU_MODEL(s3));
  g_menu_append_section(m, NULL, G_MENU_MODEL(s4));
  g_object_unref(s1);
  g_object_unref(s2);
  g_object_unref(s3);
  g_object_unref(s4);
  return G_MENU_MODEL(m);
}

static GtkWidget *build_findbar(void) {
  GtkWidget *row = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 6);
  gtk_widget_set_margin_start(row, 6);
  gtk_widget_set_margin_end(row, 6);
  gtk_widget_set_margin_top(row, 4);
  gtk_widget_set_margin_bottom(row, 4);

  find_entry = gtk_search_entry_new();
  gtk_search_entry_set_placeholder_text(GTK_SEARCH_ENTRY(find_entry), "Find");
  gtk_search_entry_set_search_delay(GTK_SEARCH_ENTRY(find_entry), 60);
  gtk_widget_set_size_request(find_entry, 240, -1);
  g_signal_connect(find_entry, "search-changed", G_CALLBACK(on_search_changed), NULL);
  g_signal_connect_swapped(find_entry, "activate", G_CALLBACK(find), GINT_TO_POINTER(TRUE));
  g_signal_connect_swapped(find_entry, "next-match", G_CALLBACK(find), GINT_TO_POINTER(TRUE));
  g_signal_connect_swapped(find_entry, "previous-match", G_CALLBACK(find), GINT_TO_POINTER(FALSE));
  g_signal_connect_swapped(find_entry, "stop-search", G_CALLBACK(hide_find), NULL);
  GtkEventController *k = gtk_event_controller_key_new();
  gtk_event_controller_set_propagation_phase(k, GTK_PHASE_CAPTURE);
  g_signal_connect(k, "key-pressed", G_CALLBACK(on_find_key), GINT_TO_POINTER(TRUE));
  gtk_widget_add_controller(find_entry, k);

  GtkWidget *prev = icon_button("go-up-symbolic", "Previous (Shift+Enter)", "app.find-prev");
  GtkWidget *next = icon_button("go-down-symbolic", "Next (Enter)", "app.find-next");
  GtkWidget *mcase = gtk_toggle_button_new_with_label("Aa");
  gtk_widget_set_tooltip_text(mcase, "Match case");
  g_signal_connect(mcase, "toggled", G_CALLBACK(on_case_toggled), NULL);
  count_label = gtk_label_new("");
  gtk_widget_add_css_class(count_label, "dim-label");
  gtk_widget_set_size_request(count_label, 80, -1);

  replace_box = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 6);
  replace_entry = gtk_entry_new();
  gtk_entry_set_placeholder_text(GTK_ENTRY(replace_entry), "Replace with");
  gtk_widget_set_size_request(replace_entry, 200, -1);
  g_signal_connect_swapped(replace_entry, "activate", G_CALLBACK(replace_one), NULL);
  GtkEventController *k2 = gtk_event_controller_key_new();
  g_signal_connect(k2, "key-pressed", G_CALLBACK(on_find_key), GINT_TO_POINTER(FALSE));
  gtk_widget_add_controller(row, k2);
  GtkWidget *rep = gtk_button_new_with_label("Replace");
  g_signal_connect_swapped(rep, "clicked", G_CALLBACK(replace_one), NULL);
  GtkWidget *all = gtk_button_new_with_label("All");
  gtk_widget_set_tooltip_text(all, "Replace all");
  g_signal_connect_swapped(all, "clicked", G_CALLBACK(replace_all), NULL);
  gtk_box_append(GTK_BOX(replace_box), replace_entry);
  gtk_box_append(GTK_BOX(replace_box), rep);
  gtk_box_append(GTK_BOX(replace_box), all);

  GtkWidget *spacer = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 0);
  gtk_widget_set_hexpand(spacer, TRUE);
  GtkWidget *close = gtk_button_new_from_icon_name("window-close-symbolic");
  gtk_widget_add_css_class(close, "flat");
  g_signal_connect_swapped(close, "clicked", G_CALLBACK(hide_find), NULL);

  gtk_box_append(GTK_BOX(row), find_entry);
  gtk_box_append(GTK_BOX(row), prev);
  gtk_box_append(GTK_BOX(row), next);
  gtk_box_append(GTK_BOX(row), mcase);
  gtk_box_append(GTK_BOX(row), count_label);
  gtk_box_append(GTK_BOX(row), replace_box);
  gtk_box_append(GTK_BOX(row), spacer);
  gtk_box_append(GTK_BOX(row), close);

  findbar = GTK_REVEALER(gtk_revealer_new());
  gtk_revealer_set_transition_type(findbar, GTK_REVEALER_TRANSITION_TYPE_SLIDE_UP);
  gtk_revealer_set_transition_duration(findbar, 120);
  gtk_revealer_set_child(findbar, row);
  return GTK_WIDGET(findbar);
}

static void build_window(void) {
  if (win) return;
  win = GTK_WINDOW(gtk_application_window_new(app));
  gtk_window_set_default_size(win, 960, 680);
  gtk_window_set_title(win, "Rune");

  GtkWidget *header = gtk_header_bar_new();
  gtk_header_bar_set_show_title_buttons(GTK_HEADER_BAR(header), FALSE);
  gtk_header_bar_pack_end(GTK_HEADER_BAR(header),
                          icon_button("window-close-symbolic", "Close window", "window.close"));
  gtk_header_bar_pack_start(GTK_HEADER_BAR(header),
                            icon_button("folder-open-symbolic", "Open (Ctrl+O)", "app.open"));
  gtk_header_bar_pack_start(GTK_HEADER_BAR(header),
                            icon_button("tab-new-symbolic", "New tab (Ctrl+N)", "app.new"));
  GtkWidget *menu = gtk_menu_button_new();
  gtk_menu_button_set_icon_name(GTK_MENU_BUTTON(menu), "open-menu-symbolic");
  GMenuModel *model = build_menu();
  gtk_menu_button_set_menu_model(GTK_MENU_BUTTON(menu), model);
  g_object_unref(model);
  gtk_menu_button_set_primary(GTK_MENU_BUTTON(menu), TRUE);
  gtk_header_bar_pack_end(GTK_HEADER_BAR(header), menu);
  gtk_header_bar_pack_end(GTK_HEADER_BAR(header),
                          icon_button("document-save-symbolic", "Save (Ctrl+S)", "app.save"));
  gtk_window_set_titlebar(win, header);

  GtkWidget *vbox = gtk_box_new(GTK_ORIENTATION_VERTICAL, 0);
  nb = GTK_NOTEBOOK(gtk_notebook_new());
  gtk_notebook_set_scrollable(nb, TRUE);
  gtk_notebook_set_show_border(nb, FALSE);
  gtk_notebook_set_show_tabs(nb, FALSE);
  gtk_widget_set_vexpand(GTK_WIDGET(nb), TRUE);
  g_signal_connect_after(nb, "switch-page", G_CALLBACK(on_switch_page), NULL);
  g_signal_connect(nb, "page-added", G_CALLBACK(on_pages_changed), NULL);
  g_signal_connect(nb, "page-removed", G_CALLBACK(on_pages_changed), NULL);

  GtkWidget *statusbar = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 0);
  status_label = gtk_label_new("");
  gtk_widget_set_hexpand(status_label, TRUE);
  gtk_label_set_xalign(GTK_LABEL(status_label), 1.0);
  gtk_widget_add_css_class(status_label, "dim-label");
  gtk_widget_add_css_class(status_label, "caption");
  gtk_widget_set_margin_start(status_label, 8);
  gtk_widget_set_margin_end(status_label, 10);
  gtk_widget_set_margin_top(status_label, 3);
  gtk_widget_set_margin_bottom(status_label, 3);
  gtk_box_append(GTK_BOX(statusbar), status_label);

  gtk_box_append(GTK_BOX(vbox), GTK_WIDGET(nb));
  gtk_box_append(GTK_BOX(vbox), build_findbar());
  gtk_box_append(GTK_BOX(vbox), gtk_separator_new(GTK_ORIENTATION_HORIZONTAL));
  gtk_box_append(GTK_BOX(vbox), statusbar);
  gtk_window_set_child(win, vbox);

  GtkDropTarget *drop = gtk_drop_target_new(GDK_TYPE_FILE_LIST, GDK_ACTION_COPY);
  g_signal_connect(drop, "drop", G_CALLBACK(on_drop), NULL);
  gtk_widget_add_controller(GTK_WIDGET(win), GTK_EVENT_CONTROLLER(drop));

  g_signal_connect(win, "close-request", G_CALLBACK(on_close_request), NULL);
  g_signal_connect(win, "destroy", G_CALLBACK(on_destroy), NULL);
}

static void on_startup(GApplication *a, gpointer d) {
  gtk_source_init();
  scheme_id = prefers_dark() ? "Adwaita-dark" : "Adwaita";
  char *mono = iface_setting("monospace-font-name");
  if (mono && *mono) {
    PangoFontDescription *fd = pango_font_description_from_string(mono);
    mono_family = g_strdup(pango_font_description_get_family(fd));
    if (pango_font_description_get_size(fd) > 0)
      font_size = pango_font_description_get_size(fd) / PANGO_SCALE + 1;
    pango_font_description_free(fd);
  }
  g_free(mono);
  default_font_size = font_size;
  search_settings = gtk_source_search_settings_new();
  gtk_source_search_settings_set_wrap_around(search_settings, TRUE);
  GtkCssProvider *ui_css = gtk_css_provider_new();
  gtk_css_provider_load_from_string(ui_css,
      "window.dialog.message .dialog-action-area {"
      "  margin: 4px 16px 16px; border-spacing: 8px; border: none; }"
      "window.dialog.message .dialog-action-area > button {"
      "  margin: 0; padding: 8px 16px; border: none; border-radius: 12px; box-shadow: none; }"
      "window.dialog.message .dialog-action-area > button:last-child:not(:first-child) {"
      "  background-color: @accent_bg_color; color: @accent_fg_color; }"
      "window.dialog.message .dialog-action-area > button:last-child:not(:first-child):hover {"
      "  background-color: mix(@accent_bg_color, @accent_fg_color, 0.12); }");
  gtk_style_context_add_provider_for_display(gdk_display_get_default(), GTK_STYLE_PROVIDER(ui_css),
                                             GTK_STYLE_PROVIDER_PRIORITY_USER + 1);
  g_object_unref(ui_css);
  font_css = gtk_css_provider_new();
  gtk_style_context_add_provider_for_display(gdk_display_get_default(), GTK_STYLE_PROVIDER(font_css),
                                             GTK_STYLE_PROVIDER_PRIORITY_APPLICATION);
  set_font_size(font_size);

  static const GActionEntry actions[] = {
      {"new", act_new},           {"open", act_open},           {"save", act_save},
      {"save-as", act_save_as},   {"close-tab", act_close_tab}, {"find", act_find},
      {"replace", act_replace},   {"find-next", act_find_next}, {"find-prev", act_find_prev},
      {"quit", act_quit},         {"zoom-in", act_zoom_in},     {"zoom-out", act_zoom_out},
      {"zoom-reset", act_zoom_reset}, {"next-tab", act_next_tab}, {"prev-tab", act_prev_tab},
      {"wrap", act_wrap, NULL, "false", NULL},
  };
  g_action_map_add_action_entries(G_ACTION_MAP(a), actions, G_N_ELEMENTS(actions), NULL);

  struct { const char *action; const char *accels[3]; } keys[] = {
      {"app.new", {"<Control>n", "<Control>t", NULL}},
      {"app.open", {"<Control>o", NULL}},
      {"app.save", {"<Control>s", NULL}},
      {"app.save-as", {"<Control><Shift>s", NULL}},
      {"app.close-tab", {"<Control>w", NULL}},
      {"app.find", {"<Control>f", NULL}},
      {"app.replace", {"<Control>h", NULL}},
      {"app.find-next", {"F3", NULL}},
      {"app.find-prev", {"<Shift>F3", NULL}},
      {"app.quit", {"<Control>q", NULL}},
      {"app.zoom-in", {"<Control>plus", "<Control>equal", NULL}},
      {"app.zoom-out", {"<Control>minus", NULL}},
      {"app.zoom-reset", {"<Control>0", NULL}},
      {"app.next-tab", {"<Control>Tab", NULL}},
      {"app.prev-tab", {"<Control><Shift>Tab", "<Control>ISO_Left_Tab", NULL}},
      {"app.wrap", {"<Alt>w", NULL}},
  };
  for (gsize i = 0; i < G_N_ELEMENTS(keys); i++)
    gtk_application_set_accels_for_action(GTK_APPLICATION(a), keys[i].action, keys[i].accels);
}

static void on_activate(GApplication *a, gpointer d) {
  build_window();
  if (gtk_notebook_get_n_pages(nb) == 0) new_tab();
  gtk_window_present(win);
}

static void on_open(GApplication *a, GFile **files, int n, const char *hint, gpointer d) {
  build_window();
  for (int i = 0; i < n; i++) open_file(files[i]);
  gtk_window_present(win);
}

int main(int argc, char **argv) {
  app = gtk_application_new(APP_ID, G_APPLICATION_HANDLES_OPEN);
  g_signal_connect(app, "startup", G_CALLBACK(on_startup), NULL);
  g_signal_connect(app, "activate", G_CALLBACK(on_activate), NULL);
  g_signal_connect(app, "open", G_CALLBACK(on_open), NULL);
  int r = g_application_run(G_APPLICATION(app), argc, argv);
  g_object_unref(app);
  return r;
}
