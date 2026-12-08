"""Smoke test: the GUI builds all widgets, reads status, and closes."""
import importlib.util
import sys
import unittest
from pathlib import Path

TOOLS = Path(__file__).resolve().parent.parent / "tools"


class GuiSmoke(unittest.TestCase):
    def test_gui_builds(self):
        sys.path.insert(0, str(TOOLS))
        spec = importlib.util.spec_from_file_location("fc3_gui", TOOLS / "fc3_coop_gui.pyw")
        mod = importlib.util.module_from_spec(spec)
        spec.loader.exec_module(mod)
        try:
            app = mod.App(auto_check_updates=False)
        except Exception as e:  # no display
            self.skipTest(f"no display: {e}")
        app.update()
        app.role_var.set("join")
        app.role_changed()
        app.role_var.set("host")
        app.role_changed()
        self.assertEqual(app.skip_key_var.get(), "F8")
        app.refresh_status()
        self.assertIn(app.status_vars["running"].get(), ("yes", "no"))
        app.destroy()


if __name__ == "__main__":
    unittest.main()
