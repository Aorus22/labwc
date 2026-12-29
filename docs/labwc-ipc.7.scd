labwc-ipc(7)

# NAME

labwc - socket for desktop shells and scripts

# DESCRIPTION

Labwc listens on *$XDG_RUNTIME_DIR/labwc-action.sock*. A client connects, writes
one request of up to 8191 bytes ending in a newline, and reads the reply. Labwc
then closes the connection, except after *?subscribe*.

The reply is one line: *ok*, *error: <reason>*, or the data that was asked for.

# WINDOW ACTIONS

*<Action> [name=value ...]*
	Any action from labwc-actions(5), applied to the active window. For
	example *ToggleAlwaysOnTop* or *GoToDesktop to=2*.

*ForceClose*
	Kill the process of the active window, or close the window if there is
	no process to kill.

*ToggleLockSnapLeft*, *ToggleLockSnapRight*
	Lock the active window to one half of the screen, or release it.

*?activate <id>*, *?close <id>*, *?kill <id>*
	The same for any window, by the *id* from *?state*.

*?move <id> <index>*
	Move a window to a workspace without switching to it. The first
	workspace has index 1.

# QUERIES

*?state*
	JSON with the workspaces and their windows:

```
{"focusedOutput":"eDP-1","workspaces":[
  {"index":1,"name":"1","active":true,"windows":[
    {"id":"94017","identifier":"…","title":"…","appId":"foot",
     "output":"eDP-1","pid":4242,"x":0,"y":0,"width":800,"height":600,
     "focused":true,"minimized":false,"omnipresent":false}]}]}
```

	The reply is a single line; it is wrapped here for reading. A window
	that is shown on all workspaces is *omnipresent* and listed in each.
	*identifier* is the one from ext-foreign-toplevel-list-v1.

*?subscribe*
	Reply with the same JSON as *?state* now, and again whenever it
	changes, until the client disconnects. Changes in quick succession are
	reported once, title changes at most twice per second. Moving or
	resizing a window does not cause a line by itself.

*?active-window*
	JSON with *id*, *alwaysOnTop* and *lockSnap* (none, left or right).

*?cursor*
	Position of the cursor in the output layout, as "x y".

*?shortcuts-inhibited*
	"1" while keybinds are left to the focused window, otherwise "0".

# SETTINGS

These change the running session only; keep them in rc.xml as well.

*?blur name=value&name=value*, *?anim style=<style>&duration=<ms>*
	Elements of *<blur>* and *<animations>*.

*SetPaper*, *SetRain*, *SetSnow [name=value ...]*
	Elements of *<paper>*, *<rain>* and *<snow>*.

*?dock-icons <output>|<app-id>|<x>|<y>;...*
	Where minimized windows fly to.

*?launch-busy [ms|clear]*
	Show the busy cursor until the next window opens.

# SEE ALSO

labwc(1), labwc-actions(5), labwc-config(5)
