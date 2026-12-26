#!/usr/bin/env python3
"""tests/vm/dnd.py's drag source on X11 (XDND, which 12to11 turns into Wayland drag and drop): one undecorated window (dnd.py places it), three 200x100
boxes to drag from: text, a file (text/uri-list), a PNG (image/png). Arguments: the file, the PNG. No sound: event sounds off."""
import sys
from pathlib import Path

import gi
gi.require_version('Gtk', '3.0')
gi.require_version('Gdk', '3.0')
from gi.repository import Gdk, GLib, Gtk  # noqa: E402

FILE, PNG = Path(sys.argv[1]), Path(sys.argv[2])
settings = Gtk.Settings.get_default()
settings.set_property('gtk-enable-event-sounds', False)
settings.set_property('gtk-enable-input-feedback-sounds', False)
window = Gtk.Window(decorated=False)
boxes = Gtk.Box(orientation=Gtk.Orientation.VERTICAL)
window.add(boxes)


def data(widget, context, selection, info, time, kind):
    if kind == 'text': selection.set_text('dragged text', -1)
    elif kind == 'file': selection.set_uris([FILE.as_uri()])
    else: selection.set(Gdk.Atom.intern('image/png', False), 8, PNG.read_bytes())


for kind in ('text', 'file', 'png'):
    box = Gtk.EventBox()
    box.add(Gtk.Label(label=kind))
    box.set_size_request(200, 100)
    box.set_vexpand(True)  # a tiled window (dnd-wayland.py) splits its height in three: the boxes sit at known fractions of the screen
    box.drag_source_set(Gdk.ModifierType.BUTTON1_MASK, [], Gdk.DragAction.COPY)
    if kind == 'text': box.drag_source_add_text_targets()
    elif kind == 'file': box.drag_source_add_uri_targets()
    else: box.drag_source_set_target_list(Gtk.TargetList.new([Gtk.TargetEntry.new('image/png', 0, 0)]))
    box.connect('drag-data-get', data, kind)
    if kind == 'text':  # and takes what is dragged out of the app (dnd-wayland.py)
        box.drag_dest_set(Gtk.DestDefaults.ALL, [], Gdk.DragAction.COPY)
        box.drag_dest_add_text_targets()
        box.connect('drag-data-received', lambda w, c, x, y, sel, *a: print('source got %s' % sel.get_text(), flush=True))
    boxes.add(box)
window.connect('map-event', lambda *a: print('source ready', flush=True))
window.show_all()
GLib.timeout_add_seconds(150, Gtk.main_quit)  # never left behind
Gtk.main()
