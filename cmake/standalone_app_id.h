// Included before clap-wrapper's Linux standalone (CMakeLists.txt). It gives every app the ID "org.gtk.example", so GTK
// takes a second app for another start of the first one and opens it in there. Each app gets its own ID and process.
#if __has_include(<gtk/gtk.h>) // without gtkmm-3.0 clap-wrapper builds an app without a window
#include <gtk/gtk.h>
#define gtk_application_new(id, flags) gtk_application_new(STANDALONE_APP_ID, GApplicationFlags(int(flags) | int(G_APPLICATION_NON_UNIQUE)))
#endif
