labwc_sources = files(
  'action-ipc.c',
  'action.c',
  'animation.c',
  'blur.c',
  'buffer.c',
  'coupled-resize.c',
  'debug.c',
  'desktop.c',
  'dnd.c',
  'edges.c',
  'idle.c',
  'interactive.c',
  'layers.c',
  'lock-snap.c',
  'magnifier.c',
  'main.c',
  'node.c',
  'output.c',
  'output-state.c',
  'output-virtual.c',
  'overlay.c',
  'placement.c',
  'regions.c',
  'resistance.c',
  'resize-outlines.c',
  'scene-effects.c',
  'seat.c',
  'server.c',
  'session-lock.c',
  'session-management.c',
  'session-restore.c',
  'shortcuts-inhibit.c',
  'show-desktop.c',
  'snap-constraints.c',
  'snap.c',
  'tearing.c',
  'theme.c',
  'view.c',
  'view-impl-common.c',
  'waydroid.c',
  'window-rules.c',
  'workspace-transition.c',
  'workspaces.c',
  'xdg.c',
  'xdg-popup.c',
)

if have_xwayland
  labwc_sources += files(
    'xwayland-keyboard-grab.c',
    'xwayland.c',
    'xwayland-unmanaged.c',
  )
endif

if have_libsfdo
  labwc_sources += files(
    'desktop-entry.c',
  )
endif

subdir('animations')
subdir('common')
subdir('config')
subdir('cycle')
subdir('decorations')
subdir('foreign-toplevel')
subdir('img')
subdir('input')
subdir('menu')
subdir('scaled-buffer')
subdir('ssd')
