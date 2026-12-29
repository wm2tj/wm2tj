"""日本語入力の試験用の窓: 入力欄が 1 つ。Enter で中身を書き出して終わる。
    ime-entry.py gtk3|gtk4|qt6 OUTFILE TITLE"""
import sys
kit, out, title = sys.argv[1:4]


def done(text):
    open(out, "w").write(text + "\n")


if kit == "qt6":
    from PyQt6.QtWidgets import QApplication, QLineEdit
    app = QApplication(sys.argv[:1])
    e = QLineEdit()
    e.setWindowTitle(title)
    e.resize(400, 60)
    e.returnPressed.connect(lambda: (done(e.text()), app.quit()))
    e.show()
    app.exec()
else:
    import gi
    gi.require_version("Gtk", "3.0" if kit == "gtk3" else "4.0")
    from gi.repository import Gtk, GLib
    loop = GLib.MainLoop()
    if kit == "gtk3":
        Gtk.init([])
        w, e = Gtk.Window(title=title), Gtk.Entry()
        w.add(e)
        w.set_default_size(400, 60)
        w.show_all()
    else:
        w, e = Gtk.Window(title=title), Gtk.Entry()
        w.set_child(e)
        w.set_default_size(400, 60)
        w.present()
    e.grab_focus()
    e.connect("activate", lambda _e: (done(e.get_text()), loop.quit()))
    loop.run()
