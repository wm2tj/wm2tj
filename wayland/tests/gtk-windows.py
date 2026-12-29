#!/usr/bin/python3
"""試験用: 親の窓と、その上のダイアログ (transient) を出す。GTK4 (python3-gi) が要る。

  gtk-windows.py [--headerbar]

--headerbar: 親の窓に自前のタイトルバー (ヘッダーバー) を付ける。そこをつかむと
アプリからコンポジタへ「窓を動かして」と頼む動きになる。
GDK_BACKEND=x11 で起動すれば X11 (Xwayland) の窓として同じものが出る。
"""
import sys
import gi
gi.require_version("Gtk", "4.0")
from gi.repository import Gtk, GLib

HEADERBAR = "--headerbar" in sys.argv

def activate(app):
    parent = Gtk.ApplicationWindow(application=app, title="Parent")
    parent.set_default_size(500, 300)
    if HEADERBAR:
        parent.set_titlebar(Gtk.HeaderBar())
    parent.set_child(Gtk.Label(label="parent window"))
    parent.present()

    def open_dialog():
        dialog = Gtk.Window(title="Dialog", transient_for=parent)
        dialog.set_default_size(220, 120)
        dialog.set_child(Gtk.Label(label="dialog"))
        dialog.present()
        return False
    if not HEADERBAR:
        GLib.timeout_add(800, open_dialog)

app = Gtk.Application(application_id="com.example.wm2tjtest")
app.connect("activate", activate)
app.run([sys.argv[0]])
