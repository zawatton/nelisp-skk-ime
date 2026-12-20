/* Private candidate probe. Included after the actual resident renderer so
 * fixtures call the same state parser, GTK widgets and native sizing path.
 * No input injection, engine connection or desktop capture is involved. */
#define CANDIDATE_PROFILE_LIMIT 64
struct CandidateProfile {
  char *reply[CANDIDATE_PROFILE_LIMIT];
  const char *name[CANDIDATE_PROFILE_LIMIT];
  guint count, next, completed, failed, semantic_failed, reuse_failed;
  guint tick_id, timeout_id;
  gulong paint_id, layout_id;
  gboolean waiting, tick_seen, duplicate, batch;
  gint64 received, apply_start, applied, laid_out;
  CandidateCounters before;
  GtkWidget *first_row;
  const char *transport;
  HANDLE fixture_map;
  SharedImeState *fixture;
};

static gboolean candidate_profile_private_identity(void) {
  wchar_t key[512]; settings_registry_path(key, G_N_ELEMENTS(key));
  const char *pipe = getenv("DDSKK_PIPE_NAME");
  const char *rules = getenv("NELISP_IME_INPUT_RULES");
  const char *keymap = getenv("NELISP_IME_KEYMAP_FILE");
  const char *nonce = getenv("SUMI_CANDIDATE_PROFILE_ID");
  char *identity = wide_to_utf8_alloc(key);
  const gboolean ok = nonce && strlen(nonce) >= 16 &&
      g_str_has_prefix(identity, "Software\\NativeIME-Tests\\SumiCandidate-") &&
      strstr(identity, nonce) && pipe && strstr(pipe, nonce) &&
      rules && strstr(rules, nonce) && keymap && strstr(keymap, nonce);
  g_free(identity);
  if (!ok) fprintf(stderr, "Candidate probe requires matching private identity, pipe and file nonce\n");
  return ok;
}

static void candidate_profile_add(App *app, const char *name, const char *reply) {
  (void)app;
  CandidateProfile *p = candidate_profile;
  g_assert(p->count < CANDIDATE_PROFILE_LIMIT);
  p->name[p->count] = name;
  p->reply[p->count++] = g_strdup(reply);
}

static GtkWidget *candidate_profile_next_visible(GtkWidget *child) {
  while (child && !gtk_widget_get_visible(child)) child = gtk_widget_get_next_sibling(child);
  return child;
}

/* TRUE unless ROW starts with the selection marker drawn by an emoji font. */
static gboolean candidate_profile_marker_plain(GtkWidget *row) {
  if (!g_str_has_prefix(gtk_label_get_text(GTK_LABEL(row)), "▶")) return TRUE;
  PangoLayoutIter *iter = pango_layout_get_iter(gtk_label_get_layout(GTK_LABEL(row)));
  PangoLayoutRun *run = pango_layout_iter_get_run_readonly(iter);
  gboolean plain = FALSE;
  if (run) {
    PangoFontDescription *font = pango_font_describe(run->item->analysis.font);
    const char *family = pango_font_description_get_family(font);
    plain = family && !strstr(family, "Emoji");
    pango_font_description_free(font);
  }
  pango_layout_iter_free(iter);
  return plain;
}

/* Independent old-layout oracle, kept outside the timed apply/paint interval.
 * It checks effective row text/order, selection CSS, margins, alignment,
 * resolved font description and GTK natural measurement. It does not prove
 * desktop pixels, font rasterization or compositor presentation. */
static gboolean candidate_profile_semantics(App *app) {
  const gboolean visible = app->registration_active ||
      (app->mode == MODE_CANDIDATE && app->candidates->len > 0);
  if (gtk_widget_get_visible(app->candidate_window) != visible) return FALSE;
  if (!visible) return TRUE;
  GtkWidget *oracle = gtk_window_new();
  GtkWidget *box = gtk_box_new(GTK_ORIENTATION_VERTICAL, 0);
  gtk_widget_add_css_class(box, "card");
  /* Same font rule as the real list; glyph coverage is checked below. */
  gtk_widget_add_css_class(box, "sumi-candidates");
  gtk_window_set_child(GTK_WINDOW(oracle), box);
  if (app->registration_active) {
    const char *text = app->registration_text;
    const char *split = g_utf8_offset_to_pointer(text,
        CLAMP(app->registration_cursor, 0, g_utf8_strlen(text, -1)));
    char *before = g_strndup(text, split - text);
    char *line = g_strdup_printf("［登録］ %s：%s%s│%s",
        app->registration_reading, before, app->registration_pending, split);
    GtkWidget *row = gtk_label_new(line);
    gtk_label_set_xalign(GTK_LABEL(row), 0.0f);
    gtk_widget_set_margin_start(row, 6); gtk_widget_set_margin_end(row, 6);
    gtk_widget_set_margin_top(row, 3); gtk_widget_set_margin_bottom(row, 3);
    gtk_box_append(GTK_BOX(box), row);
    g_free(before); g_free(line);
  }
  /* The page containing the selection, at the capacity the renderer chose for
   * this monitor (profile fixtures use a large work area, so normally 9). */
  CandidateViewport view;
  candidate_viewport_compute(&view, app->candidates->len, app->candidate_index,
                             candidate_view_last.capacity);
  for (guint i = 0; i < view.shown; ++i) {
    const gboolean selected = (int)i == view.selected_row;
    char *line = g_strdup_printf(selected ? "▶ %u. %s" : "   %u. %s",
        i + 1, (char *)g_ptr_array_index(app->candidates, view.first + i));
    GtkWidget *row = gtk_label_new(line); g_free(line);
    gtk_label_set_xalign(GTK_LABEL(row), 0.0f);
    gtk_widget_set_margin_start(row, 10); gtk_widget_set_margin_end(row, 14);
    gtk_widget_set_margin_top(row, 3); gtk_widget_set_margin_bottom(row, 3);
    if (selected) gtk_widget_add_css_class(row, "heading");
    candidate_row_marker_font(row);
    gtk_box_append(GTK_BOX(box), row);
  }
  if (view.pages > 1) {
    char indicator[96];
    candidate_viewport_indicator(&view, indicator, sizeof(indicator));
    GtkWidget *row = gtk_label_new(indicator);
    gtk_label_set_xalign(GTK_LABEL(row), 0.0f); gtk_widget_set_margin_start(row, 10);
    gtk_box_append(GTK_BOX(box), row);
  }
  gtk_widget_realize(oracle);
  gboolean ok = TRUE;
  GtkWidget *actual = candidate_profile_next_visible(gtk_widget_get_first_child(app->candidate_box));
  for (GtkWidget *expected = gtk_widget_get_first_child(box); expected;
       expected = gtk_widget_get_next_sibling(expected)) {
    if (!actual || !GTK_IS_LABEL(actual)) { ok = FALSE; break; }
    ok &= !strcmp(gtk_label_get_text(GTK_LABEL(actual)), gtk_label_get_text(GTK_LABEL(expected)));
    ok &= gtk_widget_has_css_class(actual, "heading") == gtk_widget_has_css_class(expected, "heading");
    ok &= gtk_label_get_xalign(GTK_LABEL(actual)) == gtk_label_get_xalign(GTK_LABEL(expected));
    ok &= gtk_widget_get_margin_start(actual) == gtk_widget_get_margin_start(expected);
    ok &= gtk_widget_get_margin_end(actual) == gtk_widget_get_margin_end(expected);
    ok &= gtk_widget_get_margin_top(actual) == gtk_widget_get_margin_top(expected);
    ok &= gtk_widget_get_margin_bottom(actual) == gtk_widget_get_margin_bottom(expected);
    ok &= pango_font_description_equal(
        pango_context_get_font_description(gtk_widget_get_pango_context(actual)),
        pango_context_get_font_description(gtk_widget_get_pango_context(expected)));
    /* A character without a font is drawn as a box with its hex code. */
    ok &= pango_layout_get_unknown_glyphs_count(gtk_label_get_layout(GTK_LABEL(actual))) == 0;
    ok &= candidate_profile_marker_plain(actual);
    actual = candidate_profile_next_visible(gtk_widget_get_next_sibling(actual));
  }
  ok &= actual == NULL;
  int a_min, a_nat, e_min, e_nat;
  gtk_widget_measure(app->candidate_box, GTK_ORIENTATION_HORIZONTAL, -1, &a_min, &a_nat, NULL, NULL);
  gtk_widget_measure(box, GTK_ORIENTATION_HORIZONTAL, -1, &e_min, &e_nat, NULL, NULL);
  ok &= a_min == e_min && a_nat == e_nat;
  gtk_widget_measure(app->candidate_box, GTK_ORIENTATION_VERTICAL, a_nat, &a_min, &a_nat, NULL, NULL);
  gtk_widget_measure(box, GTK_ORIENTATION_VERTICAL, e_nat, &e_min, &e_nat, NULL, NULL);
  ok &= a_min == e_min && a_nat == e_nat;
  gtk_window_destroy(GTK_WINDOW(oracle));
  return ok;
}

static gboolean candidate_profile_step(gpointer data);
static void candidate_profile_finish_sample(App *app, gboolean painted) {
  CandidateProfile *p = candidate_profile;
  if (!p->waiting) return;
  const gint64 finished = g_get_monotonic_time();
  p->waiting = FALSE;
  const gboolean semantic = candidate_profile_semantics(app);
  /* Retain a strong reference: allocator address reuse cannot fool the
   * identity assertion when the old renderer destroys its previous row. */
  GtkWidget *first = candidate_profile_next_visible(gtk_widget_get_first_child(app->candidate_box));
  gboolean reused = TRUE;
  if (p->next == 1 && first) p->first_row = g_object_ref(first);
  if (p->next > 1 && !app->registration_active && app->mode == MODE_CANDIDATE && app->candidates->len > 0)
    reused = first == p->first_row;
  reused &= candidate_counters.rows_created <= 11;
  if (!semantic) p->semantic_failed++;
  if (!reused) p->reuse_failed++;
  printf("CANDIDATE_SAMPLE {\"sample\":%u,\"case\":\"%s\",\"queue_us\":%lld,\"apply_us\":%lld,\"measure_us\":%lld,\"apply_to_layout_us\":%lld,\"layout_to_after_paint_us\":%lld,\"frame_us\":%lld,\"after_paint\":%s,\"rows_created\":%u,\"text_updates\":%u,\"style_updates\":%u,\"measures\":%u,\"positions\":%u,\"notifications\":%u,\"idle_reads\":%u,\"apply_calls\":%u,\"semantic\":%s,\"reuse\":%s}\n",
      p->next, p->name[p->next - 1], (long long)(p->apply_start - p->received),
      (long long)(p->applied - p->apply_start),
      (long long)(candidate_counters.measure_us - p->before.measure_us),
      p->laid_out ? (long long)(p->laid_out - p->applied) : -1LL,
      p->laid_out ? (long long)(finished - p->laid_out) : -1LL,
      painted ? (long long)(finished - p->received) : -1LL, painted ? "true" : "false",
      candidate_counters.rows_created - p->before.rows_created,
      candidate_counters.text_updates - p->before.text_updates,
      candidate_counters.style_updates - p->before.style_updates,
      candidate_counters.measures - p->before.measures,
      candidate_counters.positions - p->before.positions,
      candidate_counters.notifications - p->before.notifications,
      candidate_counters.idle_reads - p->before.idle_reads,
      candidate_counters.apply_calls - p->before.apply_calls,
      semantic ? "true" : "false", reused ? "true" : "false");
  fflush(stdout);
  p->completed++;
  /* Deterministically vary publish phase relative to the preceding paint;
   * a single fixed post-paint delay can flatter one frame/poll alignment. */
  static const guint phase_delays_ms[] = {0, 3, 7, 11, 17, 23};
  g_timeout_add(phase_delays_ms[p->completed % G_N_ELEMENTS(phase_delays_ms)],
                candidate_profile_step, app);
}

static gboolean candidate_profile_tick(GtkWidget *widget, GdkFrameClock *clock, gpointer data) {
  (void)widget; (void)clock; (void)data;
  candidate_profile->tick_seen = TRUE;
  candidate_profile->tick_id = 0;
  return G_SOURCE_REMOVE;
}
static void candidate_profile_after_paint(GdkFrameClock *clock, gpointer data) {
  (void)clock;
  App *app = data;
  if (candidate_profile->tick_seen) candidate_profile_finish_sample(app, TRUE);
}
static void candidate_profile_after_layout(GdkFrameClock *clock, gpointer data) {
  (void)clock; (void)data;
  CandidateProfile *p = candidate_profile;
  if (p->waiting && p->tick_seen) p->laid_out = g_get_monotonic_time();
}
static gboolean candidate_profile_unpainted(gpointer data) {
  candidate_profile_finish_sample(data, FALSE);
  return G_SOURCE_REMOVE;
}
static void candidate_profile_received(App *app) {
  (void)app;
  CandidateProfile *p = candidate_profile;
  if (!p->waiting) return;
  if (!p->apply_start) p->apply_start = g_get_monotonic_time();
  candidate_counters.apply_calls++;
}
static void candidate_profile_applied(App *app) {
  CandidateProfile *p = candidate_profile;
  if (!p->waiting || p->batch) return;
  p->applied = g_get_monotonic_time();
  if (gtk_widget_get_visible(app->candidate_window) && !p->duplicate) {
    p->tick_id = gtk_widget_add_tick_callback(app->candidate_window, candidate_profile_tick, app, NULL);
    gdk_frame_clock_request_phase(gtk_widget_get_frame_clock(app->candidate_window), GDK_FRAME_CLOCK_PHASE_LAYOUT);
    gtk_widget_queue_draw(app->candidate_window);
  } else g_idle_add(candidate_profile_unpainted, app);
}

static void candidate_profile_publish(App *app, const char *reply) {
  CandidateProfile *p = candidate_profile;
  if (!p->fixture) { app_apply_state_reply(app, reply); return; }
  InterlockedIncrement(&p->fixture->sequence);
  g_strlcpy(p->fixture->line, reply, sizeof(p->fixture->line));
  InterlockedIncrement(&p->fixture->sequence);
  if (!strcmp(p->transport, "notify")) PostMessageW(settings_endpoint, state_request, 0, 0);
}
static gboolean candidate_profile_timeout(gpointer data) {
  App *app = data;
  candidate_profile->timeout_id = 0;
  candidate_profile->failed++;
  fprintf(stderr, "Candidate profile timed out waiting for GTK after-paint\n");
  g_application_quit(G_APPLICATION(app->gtk_app));
  return G_SOURCE_REMOVE;
}
static gboolean candidate_profile_step(gpointer data) {
  App *app = data; CandidateProfile *p = candidate_profile;
  if (p->next == p->count) {
    GtkWidget *window = app->candidate_window;
    const guint allocations = candidate_counters.rows_created;
    g_application_activate(G_APPLICATION(app->gtk_app));
    if (app->candidate_window != window || candidate_counters.rows_created != allocations)
      p->semantic_failed++;
    p->failed += p->semantic_failed + p->reuse_failed;
    printf("CANDIDATE_SUMMARY {\"samples\":%u,\"semantic_failures\":%u,\"reuse_failures\":%u,\"rows_created\":%u,\"pid\":%lu}\n",
        p->completed, p->semantic_failed, p->reuse_failed,
        candidate_counters.rows_created, (unsigned long)GetCurrentProcessId());
    if (p->timeout_id) { g_source_remove(p->timeout_id); p->timeout_id = 0; }
    if (p->first_row) g_object_unref(p->first_row);
    for (guint i = 0; i < p->count; ++i) g_free(p->reply[i]);
    if (p->fixture) UnmapViewOfFile(p->fixture);
    if (p->fixture_map) CloseHandle(p->fixture_map);
    g_signal_handler_disconnect(gtk_widget_get_frame_clock(app->candidate_window), p->paint_id);
    g_signal_handler_disconnect(gtk_widget_get_frame_clock(app->candidate_window), p->layout_id);
    gtk_window_destroy(GTK_WINDOW(app->candidate_window));
    gtk_window_destroy(GTK_WINDOW(app->window));
    g_application_quit(G_APPLICATION(app->gtk_app));
    return G_SOURCE_REMOVE;
  }
  p->before = candidate_counters;
  p->waiting = TRUE; p->tick_seen = FALSE; p->apply_start = 0; p->laid_out = 0;
  const char *reply = p->reply[p->next++];
  p->duplicate = app->last_state_reply && !strcmp(app->last_state_reply, reply);
  p->received = g_get_monotonic_time();
  p->batch = !p->fixture;
  if (!strcmp(p->name[p->next - 1], "rapid_coalescing")) {
    for (guint i = 0; i < 8; ++i) candidate_profile_publish(app, p->reply[1 + i]);
  }
  candidate_profile_publish(app, reply);
  if (p->batch) { p->batch = FALSE; candidate_profile_applied(app); }
  return G_SOURCE_REMOVE;
}
static void candidate_profile_start(App *app) {
  CandidateProfile *p = candidate_profile;
  p->transport = getenv("SUMI_CANDIDATE_PROFILE_TRANSPORT");
  if (!p->transport) p->transport = "direct";
  if (strcmp(p->transport, "direct")) {
    wchar_t name[512]; state_mirror_name(name, G_N_ELEMENTS(name));
    p->fixture_map = CreateFileMappingW(INVALID_HANDLE_VALUE, NULL, PAGE_READWRITE, 0, sizeof(SharedImeState), name);
    if (!p->fixture_map || GetLastError() == ERROR_ALREADY_EXISTS) {
      p->failed++; g_application_quit(G_APPLICATION(app->gtk_app)); return;
    }
    p->fixture = MapViewOfFile(p->fixture_map, FILE_MAP_ALL_ACCESS, 0, 0, sizeof(SharedImeState));
    if (!p->fixture || !settings_endpoint || !state_request) {
      p->failed++; g_application_quit(G_APPLICATION(app->gtk_app)); return;
    }
    g_strlcpy(p->fixture->line, "STATE hiragana 0 - - - -1 - -", sizeof(p->fixture->line));
    InterlockedExchange(&p->fixture->sequence, 2);
    app_read_state_mirror(app);
    if (!strcmp(p->transport, "poll")) schedule_poll(app);
  }
  const char *list = "0065e500672c,005f8c0088dc,006f22005b57";
  char line[4096];
  g_snprintf(line, sizeof(line), "STATE candidate 0 - - - 0 %s -", list);
  candidate_profile_add(app, "cold_first_show", line);
  for (guint i = 0; i < 30; ++i) {
    g_snprintf(line, sizeof(line), "STATE candidate 0 - - - %u %s -", (i + 1) % 3, list);
    candidate_profile_add(app, "warm_index", line);
  }
  candidate_profile_add(app, "same_length_content", "STATE candidate 0 - - - 0 0065e500672c,005f8c0088dc,006587005b57 -");
  candidate_profile_add(app, "different_length_content", "STATE candidate 0 - - - 0 0065e500672c,005f8c0088dc,006587005b5700611f005ea600306e0095770030440050190088dc -");
  candidate_profile_add(app, "longest_selected", "STATE candidate 0 - - - 2 0065e500672c,005f8c0088dc,006587005b5700611f005ea600306e0095770030440050190088dc -");
  candidate_profile_add(app, "nine_plus_cap", "STATE candidate 0 - - - 8 000061,000062,000063,000064,000065,000066,000067,000068,000069,00006a,00006b -");
  /* U+1F3F7 U+FE0F, U+1F600 and U+1F4DD beside a Japanese word. */
  candidate_profile_add(app, "emoji_content", "STATE candidate 0 - - - 0 01f3f700fe0f,01f600,01f4dd,0065e500672c -");
  candidate_profile_add(app, "empty_candidate_hide", "STATE candidate 0 - - - -1 - -");
  candidate_profile_add(app, "cancel_hide", "STATE hiragana 0 - - - -1 - -");
  g_snprintf(line, sizeof(line), "STATE candidate 0 - - - 1 %s -", list);
  candidate_profile_add(app, "candidate_after_hide", line);
  candidate_profile_add(app, "registration", "STATE registration 1 - 000061000062 000063 -1 - 000072");
  candidate_profile_add(app, "registration_nested", "STATE registration 1 - 000061000062 000063 0 0065e500672c,006f22005b57 000072");
  candidate_profile_add(app, "registration_cancel", "STATE hiragana 0 - - - -1 - -");
  candidate_profile_add(app, "candidate_after_registration", line);
  candidate_profile_add(app, "exact_noop", line);
  g_snprintf(line, sizeof(line), "STATE candidate 0 - - - 2 %s -", list);
  candidate_profile_add(app, "rapid_coalescing", line);
  GdkFrameClock *clock = gtk_widget_get_frame_clock(app->candidate_window);
  p->paint_id = g_signal_connect_after(clock, "after-paint", G_CALLBACK(candidate_profile_after_paint), app);
  p->layout_id = g_signal_connect_after(clock, "layout", G_CALLBACK(candidate_profile_after_layout), app);
  candidate_profile->timeout_id = g_timeout_add_seconds(20, candidate_profile_timeout, app);
  printf("CANDIDATE_PROFILE version=2 samples=%u pid=%lu clock=gtk-after-paint phase_ms=0,3,7,11,17,23\n",
      candidate_profile->count, (unsigned long)GetCurrentProcessId());
  g_idle_add(candidate_profile_step, app);
}
