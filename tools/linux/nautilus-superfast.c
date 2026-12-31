// SPDX-License-Identifier: GPL-3.0-only
// Extension for GNOME Files (Nautilus 43 and later): a folder that shows the Mac's shared files is read again when
// something in it changes on the Mac. Linux reports only changes made in Linux, so sfagent, which the Mac tells, sends a
// D-Bus signal with the folder's URI, and this activates the "Reload" command (F5) of the tabs that show it.
// Built by install.sh without GTK's headers: hence the declarations.
typedef int gboolean;
typedef unsigned long GType;
typedef struct GList { void *data; struct GList *next, *prev; } GList;
extern void *g_bus_get_sync(int type, void *cancellable, void **error);
extern unsigned g_dbus_connection_signal_subscribe(void *bus, const char *sender, const char *interface, const char *member, const char *path,
    const char *arg0, int flags, void (*call)(void *, const char *, const char *, const char *, const char *, void *, void *), void *data, void *free_data);
extern void g_dbus_connection_signal_unsubscribe(void *bus, unsigned id);
extern gboolean g_variant_is_of_type(void *variant, const char *type);
extern void g_variant_get(void *variant, const char *format, ...);
extern void *g_application_get_default(void), *gtk_application_get_windows(void *app);
extern void *g_file_new_for_uri(const char *uri);
extern gboolean g_file_equal(void *a, void *b);
extern GType g_type_from_name(const char *name);
extern gboolean g_type_check_instance_is_a(void *instance, GType type);
extern void *g_object_class_find_property(void *class, const char *name);
extern void g_object_get(void *object, const char *name, ...), g_object_unref(void *object);
extern void *gtk_widget_get_first_child(void *widget), *gtk_widget_get_next_sibling(void *widget);
extern gboolean gtk_widget_activate_action(void *widget, const char *name, const char *format, ...);

static void *bus;
static unsigned subscription;

static void reload(void *widget, GType slot, void *folder) {
    if (g_type_check_instance_is_a(widget, slot)) {
        void *shown = 0; // the instance's first word is its class
        if (g_object_class_find_property(*(void **)widget, "location"))
            g_object_get(widget, "location", &shown, (void *)0);
        if (shown) {
            if (g_file_equal(shown, folder))
                gtk_widget_activate_action(widget, "slot.reload", (void *)0);
            g_object_unref(shown);
        }
        return;
    }
    for (void *w = gtk_widget_get_first_child(widget); w; w = gtk_widget_get_next_sibling(w))
        reload(w, slot, folder);
}
static void changed(void *b, const char *sender, const char *path, const char *interface, const char *member, void *args, void *data) {
    (void)b, (void)sender, (void)path, (void)interface, (void)member, (void)data;
    const char *uri;
    void *app = g_application_get_default();
    GType slot = g_type_from_name("NautilusWindowSlot"); // 0 until a window was open
    if (!app || !slot || !g_variant_is_of_type(args, "(s)"))
        return;
    g_variant_get(args, "(&s)", &uri);
    void *folder = g_file_new_for_uri(uri);
    for (GList *w = gtk_application_get_windows(app); w; w = w->next)
        reload(w->data, slot, folder);
    g_object_unref(folder);
}

void nautilus_module_initialize(void *module) {
    (void)module;
    if ((bus = g_bus_get_sync(2 /* session */, 0, 0)))
        subscription = g_dbus_connection_signal_subscribe(bus, 0, "org.superfast.Files", "Changed", "/org/superfast/Files", 0, 0, changed, 0, 0);
}
void nautilus_module_shutdown(void) {
    if (!bus)
        return;
    g_dbus_connection_signal_unsubscribe(bus, subscription);
    g_object_unref(bus);
    bus = 0;
}
void nautilus_module_list_types(const GType **types, int *count) { // none: no menus, no columns
    static const GType none[1];
    *types = none, *count = 0;
}
