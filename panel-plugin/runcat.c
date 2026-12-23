#include <libxfce4panel/libxfce4panel.h>
#include <libxfce4panel/xfce-panel-plugin.h>
#include <gtk/gtk.h>
#include <xfconf/xfconf.h>
#include <gdk-pixbuf/gdk-pixbuf.h>
#include <sys/stat.h>
#include <sys/sysmacros.h>
#include <inttypes.h>

#define TOTAL_FRAMES 5

typedef struct {
    XfcePanelPlugin *plugin;
    GtkWidget *ebox;
    GtkWidget *box;
    GtkWidget *image;
    GtkWidget *label;
    GdkPixbuf *frames_dark[TOTAL_FRAMES];
    GdkPixbuf *frames_light[TOTAL_FRAMES];
    GdkPixbuf *cache_dark[TOTAL_FRAMES];
    GdkPixbuf *cache_light[TOTAL_FRAMES];
    gint cached_size;
    gint last_delay;
    gboolean is_dark;
    gint current_frame;
    gint cpu_usage;
    gint gpu_usage;
    guint64 gpu_mem_used;
    guint64 gpu_mem_total;
    gdouble mem_total_mb;
    gdouble mem_avail_mb;
    gint disk_io_pct;
    gboolean disk_io_initialized;
    guint64 prev_disk_io_ms;
    gint64 prev_disk_time_us;
    guint anim_timeout_id;
    guint cpu_timeout_id;
    guint stats_timeout_id;
    guint64 prev_idle;
    guint64 prev_total;
    gint ref_count;
    gboolean freed;
    GtkSettings *settings;
    gulong settings_handler_id;
    XfconfChannel *channel;
    gboolean xfconf_ready;
    gboolean gpu_query_pending;
    GCancellable *gpu_cancel;
} RunCatPlugin;

static void runcat_free(XfcePanelPlugin *plugin, gpointer data);
static gboolean runcat_update_animation(gpointer data);
static gboolean runcat_update_cpu(gpointer data);
static gboolean runcat_update_stats(gpointer data);
static void runcat_update_tooltip(RunCatPlugin *rc);
static void runcat_load_frames(RunCatPlugin *rc);
static void runcat_update_theme(RunCatPlugin *rc);
static gint runcat_get_cpu_delay(RunCatPlugin *rc);

static RunCatPlugin *runcat_ref(RunCatPlugin *rc) {
    g_atomic_int_inc(&rc->ref_count);
    return rc;
}

static void runcat_unref(RunCatPlugin *rc) {
    if (!g_atomic_int_dec_and_test(&rc->ref_count))
        return;
    for (int i = 0; i < TOTAL_FRAMES; i++) {
        if (rc->frames_dark[i]) g_object_unref(rc->frames_dark[i]);
        if (rc->frames_light[i]) g_object_unref(rc->frames_light[i]);
        if (rc->cache_dark[i]) g_object_unref(rc->cache_dark[i]);
        if (rc->cache_light[i]) g_object_unref(rc->cache_light[i]);
    }
    g_free(rc);
}

static gint runcat_get_cpu_delay(RunCatPlugin *rc) {
    if (rc->cpu_usage < 20) return 100;   // 10 FPS
    if (rc->cpu_usage < 40) return 90;
    if (rc->cpu_usage < 60) return 80;
    if (rc->cpu_usage < 80) return 70;
    if (rc->cpu_usage < 90) return 60;
    return 50;                             // 20 FPS
}

static gint runcat_target_size(RunCatPlugin *rc, gint size) {
    gint icon_size = xfce_panel_plugin_get_icon_size(rc->plugin);
    gint base = size > icon_size ? size : icon_size;
    if (base <= 0) base = 24;
    gint target = (gint)(base * 0.75);
    if (target < 16) target = 16;
    if (target > 48) target = 48;
    return target;
}

static void runcat_ensure_cache(RunCatPlugin *rc, gint target) {
    if (rc->cached_size == target) return;
    for (int i = 0; i < TOTAL_FRAMES; i++) {
        if (rc->cache_dark[i]) { g_object_unref(rc->cache_dark[i]); rc->cache_dark[i] = NULL; }
        if (rc->cache_light[i]) { g_object_unref(rc->cache_light[i]); rc->cache_light[i] = NULL; }
        if (rc->frames_dark[i])
            rc->cache_dark[i] = gdk_pixbuf_scale_simple(rc->frames_dark[i], target, target, GDK_INTERP_BILINEAR);
        if (rc->frames_light[i])
            rc->cache_light[i] = gdk_pixbuf_scale_simple(rc->frames_light[i], target, target, GDK_INTERP_BILINEAR);
    }
    rc->cached_size = target;
}

static void runcat_refresh_image(RunCatPlugin *rc) {
    if (!rc->image || rc->cached_size <= 0) return;
    GdkPixbuf *pix = rc->is_dark ? rc->cache_dark[rc->current_frame] : rc->cache_light[rc->current_frame];
    if (!pix) pix = rc->is_dark ? rc->cache_dark[0] : rc->cache_light[0];
    if (!pix) pix = rc->cache_dark[0] ? rc->cache_dark[0] : rc->cache_light[0];
    if (pix) gtk_image_set_from_pixbuf(GTK_IMAGE(rc->image), pix);
}

static void runcat_load_frames(RunCatPlugin *rc) {
    gchar *datadirs[] = {
        g_build_filename(g_get_user_data_dir(), "arch-run-cat", "cat", NULL),
        g_build_filename(DATADIR, "arch-run-cat", "cat", NULL),
        NULL
    };

    gchar *base = NULL;
    for (int i = 0; datadirs[i]; i++) {
        gchar *test = g_build_filename(datadirs[i], "dark_cat_0.png", NULL);
        if (g_file_test(test, G_FILE_TEST_EXISTS)) {
            base = g_strdup(datadirs[i]);
            g_free(test);
            break;
        }
        g_free(test);
    }

    if (base) {
        for (int i = 0; i < TOTAL_FRAMES; i++) {
            gchar *fname_dark = g_strdup_printf("dark_cat_%d.png", i);
            gchar *fname_light = g_strdup_printf("light_cat_%d.png", i);
            gchar *path_dark = g_build_filename(base, fname_dark, NULL);
            gchar *path_light = g_build_filename(base, fname_light, NULL);
            if (rc->frames_dark[i]) g_object_unref(rc->frames_dark[i]);
            if (rc->frames_light[i]) g_object_unref(rc->frames_light[i]);
            GError *err = NULL;
            rc->frames_dark[i] = gdk_pixbuf_new_from_file(path_dark, &err);
            if (err) { g_clear_error(&err); rc->frames_dark[i] = NULL; }
            rc->frames_light[i] = gdk_pixbuf_new_from_file(path_light, &err);
            if (err) { g_clear_error(&err); rc->frames_light[i] = NULL; }
            g_free(fname_dark); g_free(fname_light);
            g_free(path_dark); g_free(path_light);
        }
    }

    // fallback to relative resources/cat for dev build (when running from build dir)
    if (!rc->frames_dark[0]) {
        gchar *rel = g_build_filename("resources", "cat", NULL);
        if (g_file_test(rel, G_FILE_TEST_IS_DIR)) {
            for (int i = 0; i < TOTAL_FRAMES; i++) {
                gchar *fname = g_strdup_printf("dark_cat_%d.png", i);
                gchar *p = g_build_filename(rel, fname, NULL);
                g_free(fname);
                if (!rc->frames_dark[i]) rc->frames_dark[i] = gdk_pixbuf_new_from_file(p, NULL);
                g_free(p);
                fname = g_strdup_printf("light_cat_%d.png", i);
                p = g_build_filename(rel, fname, NULL);
                g_free(fname);
                if (!rc->frames_light[i]) rc->frames_light[i] = gdk_pixbuf_new_from_file(p, NULL);
                g_free(p);
            }
        }
        g_free(rel);
    }

    for (int i = 0; datadirs[i]; i++) g_free(datadirs[i]);
    g_free(base);
}

static void runcat_update_theme(RunCatPlugin *rc) {
    gboolean dark = rc->is_dark;
    const gchar *env = g_getenv("RUN_CAT_THEME");
    if (env && *env) {
        dark = (g_ascii_strcasecmp(env, "dark") == 0);
    } else if (rc->channel) {
        gchar *theme = xfconf_channel_get_string(rc->channel, "/Net/ThemeName", "Adwaita");
        dark = theme && (strstr(theme, "dark") != NULL || strstr(theme, "Dark") != NULL);
        g_free(theme);
    } else if (rc->settings) {
        gchar *name = NULL;
        g_object_get(rc->settings, "gtk-theme-name", &name, NULL);
        dark = name && (strstr(name, "dark") != NULL || strstr(name, "Dark") != NULL);
        g_free(name);
    }
    if (dark != rc->is_dark) {
        rc->is_dark = dark;
        runcat_refresh_image(rc);
    }
}

static void runcat_settings_theme_changed(GObject *settings, GParamSpec *pspec, gpointer data) {
    (void)settings;
    (void)pspec;
    runcat_update_theme(data);
}

static void runcat_init_theme(RunCatPlugin *rc) {
    rc->xfconf_ready = xfconf_init(NULL);
    if (rc->xfconf_ready)
        rc->channel = xfconf_channel_get("xsettings");
    GtkSettings *settings = gtk_settings_get_default();
    if (settings) {
        rc->settings = settings;
        rc->settings_handler_id = g_signal_connect(settings, "notify::gtk-theme-name",
                                                   G_CALLBACK(runcat_settings_theme_changed), rc);
    }
    runcat_update_theme(rc);
}

static gboolean runcat_update_cpu(gpointer data) {
    RunCatPlugin *rc = data;
    FILE *f = fopen("/proc/stat", "r");
    if (!f) return G_SOURCE_CONTINUE;
    unsigned long long user, nice, system, idle, iowait, irq, softirq, steal, guest, guest_nice;
    char line[512];
    if (!fgets(line, sizeof(line), f)) { fclose(f); return G_SOURCE_CONTINUE; }
    fclose(f);
    int n = sscanf(line, "cpu  %llu %llu %llu %llu %llu %llu %llu %llu %llu %llu",
                   &user, &nice, &system, &idle, &iowait, &irq, &softirq, &steal, &guest, &guest_nice);
    if (n < 8) return G_SOURCE_CONTINUE;
    unsigned long long Idle = idle + iowait;
    unsigned long long NonIdle = user + nice + system + irq + softirq + steal;
    unsigned long long Total = Idle + NonIdle;
    if (rc->prev_total != 0) {
        unsigned long long totald = Total - rc->prev_total;
        unsigned long long idled = Idle - rc->prev_idle;
        if (totald > 0) {
            gint cpu = (gint)((totald - idled) * 100 / totald);
            if (cpu < 0) cpu = 0;
            if (cpu > 100) cpu = 100;
            rc->cpu_usage = cpu;
            if (rc->label) {
                gchar *txt = g_strdup_printf(" %d%%", cpu);
                gtk_label_set_text(GTK_LABEL(rc->label), txt);
                g_free(txt);
            }
            // reschedule only if delay changed to avoid jitter
            gint delay = runcat_get_cpu_delay(rc);
            if (delay != rc->last_delay) {
                if (rc->anim_timeout_id) g_source_remove(rc->anim_timeout_id);
                rc->anim_timeout_id = g_timeout_add(delay, runcat_update_animation, rc);
                rc->last_delay = delay;
            }
        }
    }
    rc->prev_idle = Idle;
    rc->prev_total = Total;
    runcat_update_tooltip(rc);
    return G_SOURCE_CONTINUE;
}

static void runcat_update_gpu_amd(RunCatPlugin *rc) {
    // AMD fallback: /sys/class/drm/card*/device/gpu_busy_percent (0-100)
    const gchar *base = "/sys/class/drm";
    GDir *dir = g_dir_open(base, 0, NULL);
    if (dir) {
        const gchar *entry;
        while ((entry = g_dir_read_name(dir)) != NULL) {
            if (!g_str_has_prefix(entry, "card") || strchr(entry, '-') != NULL)
                continue;
            gchar *path = g_build_filename(base, entry, "device", "gpu_busy_percent", NULL);
            FILE *f = fopen(path, "r");
            g_free(path);
            if (!f)
                continue;
            int pct = -1;
            gint parsed = fscanf(f, "%d", &pct);
            fclose(f);
            if (parsed == 1 && pct >= 0 && pct <= 100) {
                rc->gpu_usage = pct;
                rc->gpu_mem_used = 0;
                rc->gpu_mem_total = 0;
                g_dir_close(dir);
                return;
            }
        }
        g_dir_close(dir);
    }

    // no GPU found: N/A
    rc->gpu_usage = -1;
    rc->gpu_mem_used = 0;
    rc->gpu_mem_total = 0;
}

static gboolean runcat_parse_nvidia(const gchar *out, gint *usage, guint64 *used, guint64 *total) {
    if (!out) return FALSE;
    gchar **lines = g_strsplit(out, "\n", -1);
    gint count = 0;
    gint64 usage_sum = 0;
    guint64 used_sum = 0;
    guint64 total_sum = 0;
    for (gchar **line = lines; line && *line; line++) {
        gchar *trimmed = g_strstrip(*line);
        if (*trimmed == '\0') continue;
        gint u = 0;
        uint64_t m_used = 0;
        uint64_t m_total = 0;
        if (sscanf(trimmed, "%d , %" SCNu64 " , %" SCNu64, &u, &m_used, &m_total) != 3)
            continue;
        if (u < 0 || u > 100)
            continue;
        usage_sum += u;
        used_sum += m_used;
        total_sum += m_total;
        count++;
    }
    g_strfreev(lines);
    if (count == 0) return FALSE;
    *usage = (gint)(usage_sum / count);
    *used = used_sum;
    *total = total_sum;
    return TRUE;
}

static void runcat_gpu_query_done(GObject *source, GAsyncResult *res, gpointer data) {
    RunCatPlugin *rc = data;
    GError *err = NULL;
    gchar *out = NULL;
    gchar *errout = NULL;
    gboolean ok = g_subprocess_communicate_utf8_finish(G_SUBPROCESS(source), res, &out, &errout, &err);
    if (!ok) g_clear_error(&err);
    g_free(errout);

    rc->gpu_query_pending = FALSE;
    if (rc->gpu_cancel) {
        g_object_unref(rc->gpu_cancel);
        rc->gpu_cancel = NULL;
    }

    if (!rc->freed) {
        gint usage = 0;
        guint64 used = 0, total = 0;
        if (ok && runcat_parse_nvidia(out, &usage, &used, &total)) {
            rc->gpu_usage = usage;
            rc->gpu_mem_used = used;
            rc->gpu_mem_total = total;
        } else {
            runcat_update_gpu_amd(rc);
        }
        runcat_update_tooltip(rc);
    }

    g_free(out);
    runcat_unref(rc);
}

static void runcat_update_gpu(RunCatPlugin *rc) {
    if (rc->gpu_query_pending) return;

    GError *err = NULL;
    GSubprocess *proc = g_subprocess_new(G_SUBPROCESS_FLAGS_STDOUT_PIPE | G_SUBPROCESS_FLAGS_STDERR_SILENCE,
                                         &err,
                                         "nvidia-smi",
                                         "--query-gpu=utilization.gpu,memory.used,memory.total",
                                         "--format=csv,noheader,nounits",
                                         NULL);
    if (!proc) {
        g_clear_error(&err);
        runcat_update_gpu_amd(rc);
        return;
    }

    rc->gpu_query_pending = TRUE;
    rc->gpu_cancel = g_cancellable_new();
    g_subprocess_communicate_utf8_async(proc, NULL, rc->gpu_cancel,
                                        runcat_gpu_query_done, runcat_ref(rc));
    g_object_unref(proc);
}

static void runcat_update_memory(RunCatPlugin *rc) {
    FILE *f = fopen("/proc/meminfo", "r");
    if (!f) { rc->mem_total_mb = 0; rc->mem_avail_mb = 0; return; }
    char line[256];
    gdouble total_kb = 0, avail_kb = 0;
    while (fgets(line, sizeof(line), f)) {
        if (g_str_has_prefix(line, "MemTotal:"))
            sscanf(line, "MemTotal: %lf", &total_kb);
        else if (g_str_has_prefix(line, "MemAvailable:"))
            sscanf(line, "MemAvailable: %lf", &avail_kb);
    }
    fclose(f);
    rc->mem_total_mb = total_kb / 1024.0;
    rc->mem_avail_mb = avail_kb / 1024.0;
}

static gchar *runcat_root_device_name(void) {
    FILE *f = fopen("/proc/self/mountinfo", "r");
    if (!f) return NULL;
    char line[2048];
    gchar *name = NULL;
    while (fgets(line, sizeof(line), f)) {
        gchar *saveptr = NULL;
        gint idx = 0;
        gchar *mount_point = NULL;
        gchar *source = NULL;
        gboolean after_sep = FALSE;
        gchar *tok = strtok_r(line, " ", &saveptr);
        while (tok) {
            idx++;
            if (idx <= 5) {
                if (idx == 5) mount_point = tok;
            } else if (!after_sep) {
                if (strcmp(tok, "-") == 0)
                    after_sep = TRUE;
            } else if (!source) {
                // first token after "-" is fstype, second is source
                tok = strtok_r(NULL, " ", &saveptr);
                if (tok) source = tok;
                break;
            }
            tok = strtok_r(NULL, " ", &saveptr);
        }
        if (!mount_point || strcmp(mount_point, "/") != 0 || !source)
            continue;
        if (g_str_has_prefix(source, "/dev/"))
            name = g_path_get_basename(source);
        break;
    }
    fclose(f);
    return name;
}

static gboolean runcat_read_disk_io_ms(RunCatPlugin *rc, guint64 *io_ms) {
    (void)rc;
    struct stat st;
    gboolean have_dev = FALSE;
    guint dev_major = 0, dev_minor = 0;
    if (stat("/", &st) == 0) {
        dev_major = major(st.st_dev);
        dev_minor = minor(st.st_dev);
        have_dev = TRUE;
    }
    gchar *root_name = runcat_root_device_name();

    FILE *f = fopen("/proc/diskstats", "r");
    if (!f) {
        g_free(root_name);
        return FALSE;
    }
    char line[512];
    gboolean found = FALSE;
    while (fgets(line, sizeof(line), f)) {
        guint dmaj, dmin;
        gchar name[64];
        unsigned long long reads, rmerge, rsect, rms, writes, wmerge, wsect, wms, inprogress, ioms;
        int n = sscanf(line, "%u %u %63s %llu %llu %llu %llu %llu %llu %llu %llu %llu %llu",
                       &dmaj, &dmin, name, &reads, &rmerge, &rsect, &rms,
                       &writes, &wmerge, &wsect, &wms, &inprogress, &ioms);
        if (n < 13) continue;
        if ((have_dev && dmaj == dev_major && dmin == dev_minor) ||
            (root_name && strcmp(name, root_name) == 0)) {
            *io_ms = ioms;
            found = TRUE;
            break;
        }
    }
    fclose(f);
    g_free(root_name);
    return found;
}

static void runcat_update_disk(RunCatPlugin *rc) {
    guint64 io_ms = 0;
    gint64 now = g_get_monotonic_time();
    if (!runcat_read_disk_io_ms(rc, &io_ms)) {
        rc->disk_io_pct = 0;
        rc->disk_io_initialized = FALSE;
        return;
    }
    if (rc->disk_io_initialized && now > rc->prev_disk_time_us) {
        guint64 elapsed_ms = (guint64)((now - rc->prev_disk_time_us) / 1000);
        guint64 delta = io_ms >= rc->prev_disk_io_ms ? io_ms - rc->prev_disk_io_ms : 0;
        gint pct = elapsed_ms > 0 ? (gint)(delta * 100 / elapsed_ms) : 0;
        if (pct < 0) pct = 0;
        if (pct > 100) pct = 100;
        rc->disk_io_pct = pct;
    }
    rc->prev_disk_io_ms = io_ms;
    rc->prev_disk_time_us = now;
    rc->disk_io_initialized = TRUE;
}

static void runcat_update_tooltip(RunCatPlugin *rc) {
    if (!rc->ebox) return;
    gchar *tip;
    if (rc->gpu_usage >= 0 && rc->gpu_mem_total > 0)
        tip = g_strdup_printf("CPU Usage: %d%%\nGPU Usage: %d%% (%" G_GUINT64_FORMAT "/%" G_GUINT64_FORMAT " MB)\nMemory: %.1f/%.1f GB\nDisk I/O: %d%%",
                              rc->cpu_usage, rc->gpu_usage, rc->gpu_mem_used, rc->gpu_mem_total,
                              (rc->mem_total_mb - rc->mem_avail_mb) / 1024.0, rc->mem_total_mb / 1024.0, rc->disk_io_pct);
    else if (rc->gpu_usage >= 0)
        tip = g_strdup_printf("CPU Usage: %d%%\nGPU Usage: %d%%\nMemory: %.1f/%.1f GB\nDisk I/O: %d%%",
                              rc->cpu_usage, rc->gpu_usage,
                              (rc->mem_total_mb - rc->mem_avail_mb) / 1024.0, rc->mem_total_mb / 1024.0, rc->disk_io_pct);
    else
        tip = g_strdup_printf("CPU Usage: %d%%\nGPU Usage: N/A\nMemory: %.1f/%.1f GB\nDisk I/O: %d%%",
                              rc->cpu_usage, (rc->mem_total_mb - rc->mem_avail_mb) / 1024.0,
                              rc->mem_total_mb / 1024.0, rc->disk_io_pct);
    gtk_widget_set_tooltip_text(rc->ebox, tip);
    g_free(tip);
}

static gboolean runcat_update_stats(gpointer data) {
    RunCatPlugin *rc = data;
    runcat_update_gpu(rc);
    runcat_update_memory(rc);
    runcat_update_disk(rc);
    runcat_update_theme(rc);
    runcat_update_tooltip(rc);
    return G_SOURCE_CONTINUE;
}

static gboolean runcat_update_animation(gpointer data) {
    RunCatPlugin *rc = data;
    rc->current_frame = (rc->current_frame + 1) % TOTAL_FRAMES;
    gint size = xfce_panel_plugin_get_size(rc->plugin);
    runcat_ensure_cache(rc, runcat_target_size(rc, size));
    runcat_refresh_image(rc);
    return G_SOURCE_CONTINUE;
}

static gboolean runcat_size_changed(XfcePanelPlugin *plugin, gint size, gpointer data) {
    (void)plugin;
    RunCatPlugin *rc = data;
    runcat_ensure_cache(rc, runcat_target_size(rc, size));
    runcat_refresh_image(rc);
    return TRUE;
}

static void runcat_orientation_changed(XfcePanelPlugin *plugin, GtkOrientation orientation, gpointer data) {
    (void)plugin;
    RunCatPlugin *rc = data;
    gtk_orientable_set_orientation(GTK_ORIENTABLE(rc->box), orientation);
}

static void runcat_about(XfcePanelPlugin *plugin, gpointer data) {
    (void)data;
    GtkWidget *dialog = gtk_about_dialog_new();
    GtkWidget *toplevel = gtk_widget_get_toplevel(GTK_WIDGET(plugin));
    if (toplevel && GTK_IS_WINDOW(toplevel))
        gtk_window_set_transient_for(GTK_WINDOW(dialog), GTK_WINDOW(toplevel));
    gtk_window_set_modal(GTK_WINDOW(dialog), TRUE);
    gtk_about_dialog_set_program_name(GTK_ABOUT_DIALOG(dialog), "Run Cat");
    gtk_about_dialog_set_version(GTK_ABOUT_DIALOG(dialog), PACKAGE_VERSION);
    gtk_about_dialog_set_comments(GTK_ABOUT_DIALOG(dialog), "Animated cat following CPU usage");
    gtk_about_dialog_set_license_type(GTK_ABOUT_DIALOG(dialog), GTK_LICENSE_MIT_X11);
    gtk_about_dialog_set_website(GTK_ABOUT_DIALOG(dialog), "https://github.com/nellowint/arch-run-cat");
    g_signal_connect_swapped(dialog, "response", G_CALLBACK(gtk_widget_destroy), dialog);
    gtk_widget_show(dialog);
}

static void runcat_free(XfcePanelPlugin *plugin, gpointer data) {
    (void)plugin;
    RunCatPlugin *rc = data;
    rc->freed = TRUE;
    if (rc->anim_timeout_id) { g_source_remove(rc->anim_timeout_id); rc->anim_timeout_id = 0; }
    if (rc->cpu_timeout_id) { g_source_remove(rc->cpu_timeout_id); rc->cpu_timeout_id = 0; }
    if (rc->stats_timeout_id) { g_source_remove(rc->stats_timeout_id); rc->stats_timeout_id = 0; }
    if (rc->settings && rc->settings_handler_id) {
        g_signal_handler_disconnect(rc->settings, rc->settings_handler_id);
        rc->settings_handler_id = 0;
    }
    if (rc->gpu_cancel)
        g_cancellable_cancel(rc->gpu_cancel);
    if (rc->xfconf_ready) {
        xfconf_shutdown();
        rc->xfconf_ready = FALSE;
        rc->channel = NULL;
    }
    runcat_unref(rc);
}

static void runcat_construct(XfcePanelPlugin *plugin) {
    RunCatPlugin *rc = g_new0(RunCatPlugin, 1);
    rc->plugin = plugin;
    rc->ref_count = 1;
    rc->current_frame = 0;
    rc->cpu_usage = 0;
    rc->gpu_usage = -1;
    rc->gpu_mem_used = 0;
    rc->gpu_mem_total = 0;
    rc->mem_total_mb = 0;
    rc->mem_avail_mb = 0;
    rc->disk_io_pct = 0;
    rc->disk_io_initialized = FALSE;
    rc->is_dark = FALSE;
    rc->cached_size = -1;
    rc->last_delay = -1;

    runcat_init_theme(rc);
    runcat_load_frames(rc);

    rc->ebox = gtk_event_box_new();
    gtk_widget_show(rc->ebox);
    gtk_container_add(GTK_CONTAINER(plugin), rc->ebox);

    GtkOrientation orient = xfce_panel_plugin_get_orientation(plugin);
    rc->box = gtk_box_new(orient, 2);
    gtk_widget_show(rc->box);
    gtk_container_add(GTK_CONTAINER(rc->ebox), rc->box);

    rc->image = gtk_image_new();
    gtk_widget_show(rc->image);
    gtk_box_pack_start(GTK_BOX(rc->box), rc->image, FALSE, FALSE, 0);

    rc->label = gtk_label_new(" 0%");
    gtk_widget_show(rc->label);
    gtk_box_pack_start(GTK_BOX(rc->box), rc->label, FALSE, FALSE, 0);

    gtk_widget_set_tooltip_text(rc->ebox, "Loading...");

    // initial frame: show 0 without extra increment
    rc->current_frame = 0;
    gint size = xfce_panel_plugin_get_size(plugin);
    runcat_ensure_cache(rc, runcat_target_size(rc, size));
    runcat_refresh_image(rc);

    g_signal_connect(plugin, "size-changed", G_CALLBACK(runcat_size_changed), rc);
    g_signal_connect(plugin, "orientation-changed", G_CALLBACK(runcat_orientation_changed), rc);
    g_signal_connect(plugin, "free-data", G_CALLBACK(runcat_free), rc);
    g_signal_connect(plugin, "about", G_CALLBACK(runcat_about), rc);

    // timers: animation 50-100ms, cpu poll 1s, stats poll 2s
    gint delay = runcat_get_cpu_delay(rc);
    rc->last_delay = delay;
    rc->anim_timeout_id = g_timeout_add(delay, runcat_update_animation, rc);
    rc->cpu_timeout_id = g_timeout_add(1000, runcat_update_cpu, rc);
    rc->stats_timeout_id = g_timeout_add(2000, runcat_update_stats, rc);
    // poll immediately for initial cpu and stats
    runcat_update_cpu(rc);
    runcat_update_stats(rc);

    xfce_panel_plugin_menu_show_about(plugin);
}

XFCE_PANEL_PLUGIN_REGISTER(runcat_construct)
