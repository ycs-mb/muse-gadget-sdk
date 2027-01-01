"""The dictaphone's home overlay and its mode screen (CGOTCHI-22): what they say, and where they're built."""
import re
import unittest
from pathlib import Path

MUSE = Path(__file__).resolve().parents[1] / "components" / "muse"
NOTES_UI = (MUSE / "muse_notes_ui.c").read_text()
MODES_UI = (MUSE / "muse_modes_ui.c").read_text()
UI = (MUSE / "muse_ui.c").read_text()
NOTES_H = (MUSE / "muse_notes.h").read_text()
CHAR_W = 8   # unscii_8


def function(source, name):
    return re.search(rf"^\w[^\n;]*\b{name}\([^;{{]*\)\n{{\n(.*?)^}}", source, re.M | re.S).group(1)


class Overlay(unittest.TestCase):
    def test_every_send_state_has_words(self):
        states = set(re.findall(r"^\s+(MUSE_NOTES_\w+),", NOTES_H, re.M))
        self.assertEqual(len(states), 8)
        status = function(NOTES_UI, "describe_status")
        # Idle with notes waiting is the default: saved.
        self.assertEqual(set(re.findall(r"case (MUSE_NOTES_\w+):", status)), states - {"MUSE_NOTES_IDLE"})

    def test_status_line_fits_between_the_corner_and_the_dots(self):
        texts = re.findall(r'"([A-Z][^"]*)"', function(NOTES_UI, "describe_status"))
        self.assertIn("MAC UNREACHABLE", texts)
        for text in texts:
            # Landscape: centred on 296 px with 6 px of padding, the dots from x 233.
            right = 296 // 2 + len(text) * CHAR_W // 2 + 6
            self.assertLess(right, 233, text)
            # Upright: one line of the 160 px card.
            self.assertLessEqual(len(text) * CHAR_W, 160 - 2 * 6, text)

    def test_warnings_fit_their_buffer_and_the_screen(self):
        size = int(re.search(r"char warning\[(\d+)\]", NOTES_UI).group(1))
        texts = re.findall(r'"([A-Z][A-Z :]*)"', "".join(re.findall(r"strlcpy\(v->warning,.*", NOTES_UI)))
        self.assertIn("FULL: OLDEST WILL BE REPLACED", texts)
        self.assertEqual(len(texts), 4)
        for text in texts:
            self.assertLess(len(text), size)
            self.assertLessEqual(len(text) * CHAR_W + 12, 296 - 16)

    def test_only_the_mode_stays_while_recording(self):
        describe = function(NOTES_UI, "describe")
        for mode in ("LISTENING", "THINKING", "SPEAKING"):
            self.assertIn(f"mode == MUSE_MODE_{mode}", describe)

    def test_ask_muse_shows_only_what_needs_a_look(self):
        """One line there, for a note that arrived or notes that can't be delivered, and not for one going out."""
        describe = function(NOTES_UI, "describe")
        self.assertIn("v->line = v->details || v->tick || (n.waiting && v->status_color != COLOR_TEXT);", describe)
        status = function(NOTES_UI, "describe_status")
        for state in ("NOT_SET", "NO_WIFI", "UNREACHABLE", "DENIED", "REFUSED", "STUCK"):
            self.assertRegex(status, rf"case MUSE_NOTES_{state}:\n\s+text = .*;\n\s+v->status_color = COLOR_(WARN|DANGER);")

    def test_touches_go_through_to_the_face(self):
        # Split talk reads the finger itself, but petting is the picture's own click.
        self.assertNotIn("lv_button_create", NOTES_UI)
        self.assertNotIn("add_event_cb", NOTES_UI)
        created = NOTES_UI.count("lv_obj_create(")
        self.assertEqual(NOTES_UI.count("LV_OBJ_FLAG_CLICKABLE | LV_OBJ_FLAG_SCROLLABLE"), created)

    def test_the_token_is_never_read_for_the_screen(self):
        for source in (NOTES_UI, MODES_UI):
            self.assertNotIn("muse_settings_note_receiver", source)
            self.assertNotIn("muse_settings_note_url", source)


class Pages(unittest.TestCase):
    def test_other_boards_keep_two_pages(self):
        guards, outside = 0, []
        for line in UI.splitlines():
            if line.startswith("#if"):
                outside.append("CONFIG_MUSE_DICTAPHONE" in line)
            elif line.startswith("#else") and outside[-1]:
                outside[-1] = False
            elif line.startswith("#endif"):
                outside.pop()
            elif re.search(r"muse_(notes|modes)_ui|\bs_modes\b", line):
                guards += 1
                self.assertTrue(any(outside), line)
        self.assertGreater(guards, 5)
        self.assertRegex(UI, r"#else\n#define PAGES 2\b")

    def test_settings_is_the_last_page_and_ticks_only_when_showing(self):
        self.assertIn("lv_tileview_add_tile(s_tv, PAGES - 1, 0, LV_DIR_LEFT)", UI)
        self.assertIn("muse_settings_ui_tick(scrolled > (PAGES - 2) * s_w)", UI)

    def test_a_turn_keeps_the_page(self):
        rebuild = function(UI, "rebuild_ui")
        self.assertLess(rebuild.index("int page = active_page();"), rebuild.index("lv_obj_clean("))
        self.assertLess(rebuild.index("build_ui();"), rebuild.index("show_page(page);"))

    def test_overlay_is_under_the_caption(self):
        build = function(UI, "build_screen")
        self.assertLess(build.index("muse_notes_ui_build("), build.index("s_caption_lbl = make_label("))


if __name__ == "__main__":
    unittest.main()
