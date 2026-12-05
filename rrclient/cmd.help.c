//
// rrclient/cmd.help.c: help stuff
//    This is part of rustyrig-fw.
// https://github.com/pripyatautomations/rustyrig-fw
//
// SPDX-License-Identifier: GPL-2.0-only
//
#include <stddef.h>
#include <stdarg.h>
#include <stdlib.h>
#include <stdint.h>
#include <stdbool.h>
#include <unistd.h>
#include <string.h>
#include <time.h>
#include <librustyaxe/core.h>
#include <librustyui/tui.h>
#include <librrprotocol/rrprotocol.h>
#include <rrclient/cmd.h>
#include <rrclient/cmd.help.h>
#include <rrclient/ui.h>
#include <rrscript/host.h>
#ifdef RR_HAVE_RUSTYSCRIPT
extern rrscript_host_t *rrclient_script_host;
#endif

#define HELP_DESC_COL 18

extern client_cmd_t client_cmds[];

struct help_line {
   enum GuiMode mode;
   const char *line;
};
typedef struct help_line help_line_t;

static bool safe_name(const char *name) {
   // reject empty names or those containing path separators or parent refs
   if (!name || !*name) {
      return false;
   }

   if (strstr(name, "..") || strchr(name, '/') || strchr(name, '\\')) {
      return false;
   }

   return true;
}

// This needs removed asap, its dead code
/*
 *  void gui_show_help(const char *topic) {
 *  if (!topic) {
 *     int i = 0;
 *     while (help_main[i]) {
 *        ui_print(ui_active_window_name(), help_main[i]);
 *        i++;
 *     }
 *  } else {
 *     char path[256];
 *     char line[1024];
 *
 *     // Sanitize the user input if ( !safe_name(topic) ) {
 *        ui_print(ui_active_window_name(), "Invalid help topic");
 *
 *        return;
 *     }
 *     // Find the help file const char *help_dir = cfg_get_exp("path.help-dir");
 *
 *     // did we get a key from the cfgstore?
 *     if (help_dir) {
 *        snprintf(path, sizeof(path), "%s/%s", help_dir, topic);
 *        free( (void *)help_dir );
 *     } else {
 *        snprintf(path, sizeof(path), "./help/%s", topic);
 *     }
 *     FILE *fp = fopen(path, "r");
 *
 *     if (!fp) {
 *        ui_print(ui_active_window_name(), "Help file '%s' not found", path);
 *
 *        return;
 *     }
 *     ui_print(ui_active_window_name(), "********************************");
 *     ui_print(ui_active_window_name(), "* HELP for %s", topic);
 *
 *     while ( fgets(line, sizeof(line), fp) ) {
 *        size_t len = strlen(line);
 *
 *        // remove trailing newlines and carriage returns while ( len && (line[len - 1]
 * == '\n' || line[len - 1] == '\r') ) {
 *           line[--len] = '\0';
 *        }
 *        // Present it to the user with ui_print ui_print(ui_active_window_name(), line);
 *     }
 *     fclose(fp);
 *  }
 *  }
 */


////////////////
// Help stuff //
////////////////
static help_line_t help_msg_before[] = {
   {
      UI_MODE_NONE, "\00304******************************************"
   },
   {
      UI_MODE_NONE, "\00304*          rustyrig client help          *"
   },
   {
      UI_MODE_NONE, "\00304******************************************\017"
   },
   {
      UI_MODE_NONE, NULL
   }
};

static help_line_t help_msg_after[] = {
   {
      UI_MODE_NONE, "\t\00309/rxcodec /txcodec \00308Shared codec changes require account RX/TX privilege for that VFO"
   },
   {
      UI_MODE_NONE, "\t\00309/room remove #room [token] \00308Admin/owner: hide room, preserving its data; confirm with server token"
   },
   {
      UI_MODE_NONE, "\t\00309/room remove #room -f [-h] [token] \00308Delete room record/bindings; -h also deletes chat history"
   },
   {
      UI_MODE_NONE, "\t\00309/room add #room \00308Anyone: create undashed room; admin/owner: dashed rooms or restoration; rig logs stay"
   },
   {
      UI_MODE_NONE, ""
   },
   {
      UI_MODE_NONE, "\t\00304*** \037Server rigctl commands\037 ***"
   },
   {
      UI_MODE_NONE, "\t\00309!help        \00308Show the server side rigctl help"
   },
   {
      UI_MODE_NONE, "\t\00309!freq <freq> \00308Set frequency - 7200, 7.2m or 7200000 form"
   },
   {
      UI_MODE_NONE, "\t\00309!mode <mode> \00308Set mode to CW|AM|LSB|USB|FM|D-L|D-U"
   },
   {
      UI_MODE_NONE, "\t\00309!mode lsb freq 7200 \00308Chain rig commands on one line"
   },
   {
      UI_MODE_NONE, "\t\00309!power <watts>\00308 Set power in watts (e.g. !power 25)"
   },
   {
      UI_MODE_NONE, "\t\00309!width <w>   \00308Set passband width (narrow|normal|wide)"
   },
   {
      UI_MODE_NONE, "\t\00309!vfo <vfo>   \00308Switch VFOs (A|B|C)"
   },
   {
      UI_MODE_NONE, ""
   },
   {
      UI_MODE_NONE, "\t\00304*** \037Keyboard Shortcuts\037 ***"
   },
   {
      UI_MODE_NONE, "\t\00309Ctrl-Tab     \00308Select next server: GTK Status/Admin; TUI Status/Client Log/Host Log (shared selection)"
   },
   {
      UI_MODE_TUI, "\t\00309Alt-S        \00308Next server in TUI Status/Logs/SDR Directory (works when Ctrl-Tab is unavailable)"
   },
   {
      UI_MODE_GTK, "\t\00309Ctrl +/-     \00308Zoom fonts and resize window; Alt +/- changes fonts only; Ctrl/Alt 0 resets zoom"
   },
   {
      UI_MODE_GTK, "\t\00309Touch         \00308Pinch zooms fonts only; two-finger tap opens a userlist menu"
   },
   {
      UI_MODE_NONE, "\t\00309alt-x         \00308Toggle server chooser"
   },
   {
      UI_MODE_NONE, "\t\00309alt-z         \00308Open Receiver Directory"
   },
   {
      UI_MODE_TUI, "\t\00309Tab/Shift-Tab \00308Focus SDR Directory actions; Space/Enter activates the focused button"
   },
   {
      UI_MODE_TUI, "\t\00309p             \00308Toggle SDR Directory proxy rrbridge (local is the default)"
   },
   {
      UI_MODE_GTK, "\t\00309alt-o         \00308Toggle Resource Explorer (objects, rigs, GPS, serial and media)"
   },
   {
      UI_MODE_GTK, "\t\00309alt-c         \00308Focus chat input"
   },
   {
      UI_MODE_NONE, "\t\00309alt-# (1-0)   \00308Switch to window 1-10"
   },
   {
      UI_MODE_NONE, "\t\00309esc-# (1-0)   \00308Switch to window 1-10"
   },
   {
      UI_MODE_NONE, "\t\00309alt-enter     \00308Toggle PTT"
   },
   {
      UI_MODE_NONE, "\t\00309ctrl-space    \00308Toggle PTT"
   },
   {
      UI_MODE_NONE, "\t\00309alt-left      \00308Switch to previous win"
   },
   {
      UI_MODE_NONE, "\t\00309alt-right     \00308Switch to next win"
   },
   {
      UI_MODE_GTK, "\t\00309Mode first letter \00308Cycle matching modes in the mode selector"
   },
   {
      UI_MODE_GTK, "\t\00309Width A/N/W   \00308Select narrow/normal/wide in the width selector"
   },
   {
      UI_MODE_GTK, "\t\00309F1            \00308Open help window"
   },
   {
      UI_MODE_GTK, "\t\00309F11           \00308Fullscreen toggle\017"
   },
   {
      UI_MODE_NONE, NULL
   }
};

static void help_emit(rrclient_help_line_cb emit, void *data, const char *format, ...) {
   va_list ap;
   va_start(ap, format);
   va_list copy;
   va_copy(copy, ap);
   int length = vsnprintf(NULL, 0, format, copy);
   va_end(copy);
   char *text = length >= 0 ? malloc((size_t)length + 1) : NULL;

   if (text) {
      vsnprintf(text, (size_t)length + 1, format, ap);
      emit(text, data);
      free(text);
   }
   va_end(ap);
}

#ifdef RR_HAVE_RUSTYSCRIPT
typedef struct {
   rrclient_help_line_cb emit;
   void *data;
   unsigned count;
} help_script_context_t;
static void help_script_command(const char *command,const char *description,
                                const char *script,void *userdata) {
   help_script_context_t *ctx=userdata;
   /* Built-ins win at command dispatch, so don't advertise a script
    * binding that the user cannot actually invoke. */
   if(command[0]=='/') {
      for(int i=0;client_cmds[i].cmd;i++) {
         if(client_cmds[i].cb && !g_ascii_strcasecmp(client_cmds[i].cmd,command+1))
            return;
      }
   }
   /* Use the regular help emitter so GTK and TUI see the same content.
    * Each command gets the owning relative script path, not an opaque VM. */
   help_emit(ctx->emit,ctx->data,"\t\00309%-16s\00308%s \00314[%s]\017",
      command,description,script);
   ctx->count++;
}
#endif
void rrclient_help_render(rrclient_help_line_cb emit, void *data) {
   if (!emit) {
      return;
   }

   // Pre-message
   for (int i = 0 ; help_msg_before[i].line ; i++) {
      if (help_msg_before[i].mode == UI_MODE_NONE || ui_mode == help_msg_before[i].mode) {
         help_emit(emit, data, "%s", help_msg_before[i].line);
      }
   }

   int longest = 0;

   for (int i = 0 ; client_cmds[i].cmd ; i++) {
      int len = strlen(client_cmds[i].cmd);

      if (len > longest) {
         longest = len;
      }
   }

   int desc_col = 3 + longest + 2;

   const char *section = NULL;

   /* PARITY: rustyrig-www/js/webui.chat.js:webui_command_help */
   for (int i = 0 ; client_cmds[i].cmd ; i++) {
      /* Help describes available commands, not current media grants.\n       * Server authorization remains enforced when commands are executed. */
      const char *next_section = client_cmds[i].help_section ? client_cmds[i].help_section : "Other";

      if (!section || strcmp(section, next_section)) {
         help_emit(emit, data, "\00304%s\017", next_section);
         section = next_section;
      }
      int len = strlen(client_cmds[i].cmd);
      int spaces = desc_col - 3 - len;

      if (spaces < 1) {
         spaces = 1;
      }

      help_emit(emit, data, "\t\00309/%s%*s\00308%s%s\017", client_cmds[i].cmd, spaces, "", client_cmds[i].desc, client_cmds[i].admin ? " (admin/owner)" : "");
   }

   help_emit(emit,data,"\00304*** SCRIPT COMMANDS ***\017");
#ifdef RR_HAVE_RUSTYSCRIPT
   if(rrclient_script_host) {
      help_script_context_t scripts={.emit=emit,.data=data};
      rrscript_host_commands(rrclient_script_host,help_script_command,&scripts);
      if(!scripts.count)
         help_emit(emit,data,"\t\00308(No script commands currently loaded)\017");
   } else
      help_emit(emit,data,"\t\00308(Script host unavailable)\017");
#else
   help_emit(emit,data,"\t\00308(RustyScript not built)\017");
#endif

   // After-message
   for (int i = 0 ; help_msg_after[i].line ; i++) {
      if (help_msg_after[i].mode == UI_MODE_NONE || ui_mode == help_msg_after[i].mode) {
         help_emit(emit, data, "%s", help_msg_after[i].line);
      }
   }

}

static void help_chat_line(const char *line, void *data) {
   (void)data;
   ui_print(ui_active_window_name(), "%s", line);
}

bool cmd_help(int argc, char **args) {
   (void)argc;
   (void)args;
   bool deferred = ui_mode == UI_MODE_TUI;

   if (deferred) {
      tui_redraw_defer();
   }
   rrclient_help_render(help_chat_line, NULL);

   if (deferred) {
      tui_redraw_flush();
   }

   return false;
}
