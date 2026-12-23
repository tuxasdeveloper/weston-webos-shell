#!/usr/bin/env python3
# SPDX-License-Identifier: Apache-2.0
"""Runs the shell in a headless Weston and checks it from the app side.

Usage: run.py <weston> <webos-shell.so> <webos-test-client> [test name ...]
"""
import glob
import os
import socket
import subprocess
import sys
import tempfile
import time

from PIL import Image, ImageChops

WIDTH, HEIGHT = 1280, 720
CARD, OVERLAY, POPUP, SYSTEM_UI, RESTRICTED = (
    "_WEBOS_WINDOW_TYPE_" + t
    for t in ("CARD", "OVERLAY", "POPUP", "SYSTEM_UI", "RESTRICTED"))
MINIMIZED, FULLSCREEN = 1, 3
NORTH, WEST, SOUTH, EAST, CENTER = 1, 2, 4, 8, 16
KEYBOARD = "_WEBOS_WINDOW_TYPE_KEYBOARD"
HOME = "com.webos.app.home"
KEY_A, KEY_F1, KEY_SUPER = 30, 59, 125
RED, GREEN, BLUE, WHITE, BLACK = 0xff0000, 0x00ff00, 0x0000ff, 0xffffff, 0
CLEAR = 0x1000000  # an app window that lets the video below it through
FIT, CROP = 64, 32


class Session:
    """One Weston with one client that opens windows on command."""

    def __init__(self, weston, shell, client):
        self.dir = tempfile.TemporaryDirectory(prefix="webos-shell-")
        self.env = dict(os.environ, XDG_RUNTIME_DIR=self.dir.name,
                        WAYLAND_DISPLAY="webos-test")
        self.screenshooter = os.path.join(os.path.dirname(weston),
                                          "weston-screenshooter")
        self.log_path = os.path.join(self.dir.name, "log")
        self.input, theirs = socket.socketpair(socket.AF_UNIX,
                                               socket.SOCK_SEQPACKET)
        self.input.settimeout(5)
        self.weston = subprocess.Popen(
            [weston, "--backend=headless", "--renderer=pixman", "--debug",
             "--fake-seat", "--no-config", "--idle-time=0",
             f"--width={WIDTH}", f"--height={HEIGHT}", f"--shell={shell}",
             "--modules=" + os.path.abspath(os.path.join(
                 os.path.dirname(client), "webos-test-input.so")),
             "--socket=webos-test", f"--log={self.log_path}"],
            pass_fds=[theirs.fileno()],
            env=dict(self.env, WEBOS_TEST_INPUT=str(theirs.fileno()),
                     LD_PRELOAD=os.environ.get("WESTON_PRELOAD", "")),
            stderr=None if "WESTON_PRELOAD" in os.environ else
            subprocess.DEVNULL)
        theirs.close()
        self.clients = []
        self.stopped = False
        display = os.path.join(self.dir.name, "webos-test")
        for _ in range(100):
            if os.path.exists(display):
                break
            time.sleep(0.05)
        self.client = client
        self.app = self.connect()

    def connect(self):
        process = subprocess.Popen([self.client], env=self.env, text=True,
                                   stdin=subprocess.PIPE,
                                   stdout=subprocess.PIPE)
        self.clients.append(process)
        return process

    def do(self, *lines, app=None):
        """Sends commands and returns the events that came back."""
        app = app or self.app
        app.stdin.write("".join(l + "\n" for l in lines) + "sync\n")
        app.stdin.flush()
        events = []
        for line in app.stdout:
            line = line.strip()
            if line == "synced":
                return events
            events.append(line)
        raise AssertionError(f"client ended: {events}\n{self.log()}")

    def feed(self, *lines):
        """Input events, as from a real keyboard, mouse or touch screen."""
        time.sleep(0.05)  # only what was drawn once can be pointed at
        for line in lines:
            self.input.send(line.encode())
            assert self.input.recv(9) == b"ok"

    def press(self, *keys):
        for key in keys:
            self.feed(f"key {key} 1", f"key {key} 0")

    def launched(self):
        """The apps that the shell has asked for so far."""
        return [line.split("launch ")[1].split()[0]
                for line in self.log().splitlines()
                if "webos-shell: launch " in line]

    def window(self, name, kind, color, size=(WIDTH, HEIGHT), app_id=None,
               role="wl_shell", app=None, extra=()):
        return self.do(
            f"new {name} {role} {size[0]} {size[1]} {color:06x}",
            f"prop {name} appId {app_id or 'app.' + name}",
            f"prop {name} _WEBOS_WINDOW_TYPE {kind}", *extra, f"map {name}",
            app=app)

    def screenshot(self):
        for old in glob.glob(self.dir.name + "/*.png"):
            os.unlink(old)
        subprocess.run([self.screenshooter], env=self.env, cwd=self.dir.name,
                       check=True, timeout=20)
        with Image.open(glob.glob(self.dir.name + "/*.png")[0]) as image:
            return image.convert("RGB")

    def pixel(self, x, y):
        r, g, b = self.screenshot().getpixel((x, y))
        return r << 16 | g << 8 | b

    def others(self, color):
        """The box around everything that does not have this color."""
        image = self.screenshot()
        return ImageChops.difference(
            image, Image.new("RGB", image.size, f"#{color:06x}")).getbbox()

    def log(self):
        with open(self.log_path) as f:
            return f.read()

    def close(self):
        for client in self.clients:
            client.stdin.close()
            client.wait(5)
            client.stdout.close()
        if not self.stopped:
            assert self.weston.poll() is None, "Weston died"
            self.weston.terminate()
        assert self.weston.wait(10) == 0, "Weston did not stop cleanly"
        self.input.close()
        self.dir.cleanup()


def equal(got, want):
    if isinstance(want, int) and isinstance(got, int):
        assert got == want, f"got {got:#x}, want {want:#x}"
    assert got == want, f"got {got!r}, want {want!r}"


def test_globals(s):
    events = s.do()
    for name in ("wl_shell 1", "wl_webos_shell 2", "wl_webos_foreign 1",
                 "wl_webos_surface_group_compositor 1",
                 "wl_webos_input_manager 1", "wl_webos_tablet 1",
                 "xdg_wm_base"):
        assert any(e.startswith("global " + name) for e in events), name


def test_apps_find_the_number_of_the_display(s):
    s.do()
    equal(s.do("output"), ["output display_id=0&name=headless"])


def test_app_is_fullscreen_and_focused(s):
    s.do()
    equal(s.window("a", CARD, RED), ["a state 3", "a enter"])
    equal(s.pixel(5, 5), RED)


def test_new_app_minimizes_the_old_one(s):
    s.window("a", CARD, RED)
    equal(s.window("b", CARD, GREEN), ["a state 1", "b state 3", "b enter"])
    equal(s.pixel(5, 5), GREEN)


def test_app_comes_back_on_request(s):
    s.window("a", CARD, RED)
    s.window("b", CARD, GREEN)
    equal(s.do("state a 3"), ["b state 1", "a state 3", "a enter"])
    equal(s.pixel(5, 5), RED)


def test_state_before_mapping_is_ignored(s):
    s.window("a", CARD, RED)
    equal(s.do("new b wl_shell 10 10 00ff00", "state b 3"), [])
    equal(s.pixel(5, 5), RED)


def test_closed_app_does_not_uncover_the_old_one(s):
    s.window("a", CARD, RED)
    s.window("b", CARD, GREEN)
    s.do("destroy b")
    equal(s.pixel(5, 5), BLACK)
    assert "launch com.webos.app.home on display 0" in s.log()


def test_small_app_is_scaled_and_centered(s):
    # 4:3 on 16:9: full height, black at the sides.
    s.window("a", CARD, RED, size=(320, 240))
    equal(s.pixel(WIDTH // 2, 2), RED)
    equal(s.pixel(WIDTH // 2, HEIGHT - 3), RED)
    equal(s.pixel(100, HEIGHT // 2), BLACK)
    equal(s.pixel(WIDTH - 100, HEIGHT // 2), BLACK)


def test_overlay_covers_the_app_and_keeps_its_state(s):
    s.window("a", CARD, RED)
    equal(s.window("o", OVERLAY, BLUE), ["o enter"])
    equal(s.pixel(5, 5), BLUE)
    equal(s.do("destroy o"), ["a enter"])
    equal(s.pixel(5, 5), RED)


def test_new_app_closes_overlay_and_popup(s):
    s.window("a", CARD, RED)
    s.window("o", OVERLAY, BLUE)
    s.window("p", POPUP, WHITE, size=(100, 100))
    events = s.window("b", CARD, GREEN)
    for want in ("a state 1", "b state 3", "o close", "p close", "b enter"):
        assert want in events, (want, events)
    equal(s.pixel(5, 5), GREEN)
    equal(s.pixel(WIDTH // 2, HEIGHT // 2), GREEN)


def test_popup_goes_where_it_asks(s):
    s.window("a", CARD, RED)
    s.window("p", POPUP, WHITE, size=(100, 100))
    equal(s.pixel(WIDTH // 2, HEIGHT // 2), WHITE)
    s.do(f"hint p {SOUTH | EAST}")
    equal(s.pixel(WIDTH // 2, HEIGHT // 2), RED)
    equal(s.pixel(WIDTH - 50, HEIGHT - 50), WHITE)
    s.do(f"hint p {NORTH}")
    equal(s.pixel(WIDTH // 2, 50), WHITE)


def test_popups_stack_and_give_the_focus_back(s):
    s.window("a", CARD, RED)
    s.window("p", POPUP, WHITE, size=(200, 200))
    equal(s.window("q", POPUP, BLUE, size=(100, 100)), ["q enter"])
    equal(s.pixel(WIDTH // 2, HEIGHT // 2), BLUE)
    equal(s.pixel(WIDTH // 2 - 80, HEIGHT // 2), WHITE)
    equal(s.do("destroy q"), ["p enter"])


def test_home_is_above_apps_and_told_to_go(s):
    s.window("a", CARD, RED)
    equal(s.window("h", SYSTEM_UI, BLUE, app_id="com.webos.app.home"),
          ["h enter"])
    equal(s.pixel(5, 5), BLUE)
    events = s.window("b", CARD, GREEN)
    assert "h close" in events, events
    # Home stays up until it closes itself.
    equal(s.pixel(5, 5), BLUE)
    equal(s.do("unmap h"), ["h close", "b enter"])
    equal(s.pixel(5, 5), GREEN)
    # It keeps its window and shows it again later.
    equal(s.do("map h"), ["h enter"])
    equal(s.pixel(5, 5), BLUE)


def test_unknown_system_window_is_not_shown(s):
    s.window("a", CARD, RED)
    equal(s.window("x", SYSTEM_UI, BLUE), [])
    equal(s.pixel(5, 5), RED)


def test_restricted_app_refuses_everything_else(s):
    s.window("r", RESTRICTED, RED)
    equal(s.window("p", POPUP, WHITE, size=(100, 100)), ["p close"])
    equal(s.pixel(WIDTH // 2, HEIGHT // 2), RED)
    events = s.window("a", CARD, GREEN)
    assert "a state 3" in events, events


def test_type_set_after_mapping(s):
    s.window("a", CARD, RED)
    s.do("new p wl_shell 100 100 ffffff", "map p")
    s.do("state a 3", f"prop p _WEBOS_WINDOW_TYPE {POPUP}")
    equal(s.pixel(5, 5), RED)
    equal(s.pixel(WIDTH // 2, HEIGHT // 2), WHITE)


def test_xdg_app_gets_the_display_size(s):
    s.do()
    events = s.window("x", CARD, RED, role="xdg")
    assert f"x size {WIDTH}x{HEIGHT}" in events, events
    assert "x state 3" in events and "x enter" in events, events
    equal(s.pixel(5, 5), RED)
    s.do("destroy x")


def test_app_with_the_webos_role_only(s):
    s.do()
    equal(s.window("a", CARD, RED, role="none"), ["a state 3", "a enter"])
    equal(s.pixel(5, 5), RED)


def test_other_display_is_not_shown_here(s):
    s.window("a", CARD, RED)
    equal(s.window("b", CARD, GREEN, extra=("prop b displayAffinity 1",)), [])
    equal(s.pixel(5, 5), RED)
    equal(s.do("prop b displayAffinity 0"),
          ["a state 1", "b state 3", "b enter"])


def test_addon_is_refused(s):
    s.do()
    s.window("a", CARD, RED)
    equal(s.do("addon a file:///x.qml"), ["a addon 2"])


def play(s, video=(320, 180), color=GREEN):
    """An app with a video window, played by another process."""
    s.do()
    s.window("a", CARD, CLEAR)
    window_id = s.do("export e a")[0].split()[-1]
    player = s.connect()
    s.do(app=player)
    s.do(f"new v plain {video[0]} {video[1]} {color:06x}", "map v",
         f"import i {window_id}", app=player)
    return player, window_id


def test_video_shows_through_the_app(s):
    s.feed("motion 1200 20")  # not on what is looked at
    player, _ = play(s)
    equal(s.do("attach i v", app=player), ["i attached"])
    equal(s.pixel(110, 110), BLACK)  # no place for it yet
    s.do("region e 0 0 320 180 100 100 640 360")
    equal(s.do(app=player), ["i region 640x360"])
    for x, y, color in ((99, 99, BLACK), (101, 101, GREEN),
                        (738, 458, GREEN), (741, 461, BLACK)):
        equal(s.pixel(x, y), color)


def test_video_is_below_its_app_only(s):
    player, _ = play(s)
    s.do("region e 0 0 320 180 0 0 1280 720")
    s.do("attach i v", app=player)
    equal(s.pixel(640, 360), GREEN)
    # A popup is above the app and so above its video.
    s.window("p", POPUP, WHITE, size=(100, 100))
    equal(s.pixel(640, 360), WHITE)
    s.do("destroy p")
    # Another app hides the video together with its app.
    s.window("b", CARD, RED)
    equal(s.pixel(640, 360), RED)
    s.do("map v", app=player)  # the next frame must not bring it back
    equal(s.pixel(640, 360), RED)
    s.do("state a 3")
    equal(s.pixel(640, 360), GREEN)


def test_video_scales_with_a_small_app(s):
    s.do()
    s.window("a", CARD, CLEAR, size=(640, 360))  # shown at twice the size
    window_id = s.do("export e a")[0].split()[-1]
    s.do("new v plain 320 180 00ff00", "map v", f"import i {window_id}",
         "attach i v", "region e 0 0 320 180 100 100 320 180")
    equal(s.pixel(197, 197), BLACK)
    equal(s.pixel(203, 203), GREEN)
    equal(s.pixel(836, 556), GREEN)
    equal(s.pixel(843, 563), BLACK)


def test_video_that_fits_keeps_its_shape(s):
    player, _ = play(s, video=(400, 300))
    s.do(f"align i {FIT}", "attach i v", app=player)
    s.do("region e 0 0 400 300 0 0 1280 720")
    equal(s.pixel(640, 2), GREEN)
    equal(s.pixel(150, 360), BLACK)
    equal(s.pixel(170, 360), GREEN)


def test_cropped_video_stays_in_its_window(s):
    player, _ = play(s, video=(400, 200))
    s.do(f"align i {CROP}", "attach i v", app=player)
    # The middle half of the video in a window of 400x200.
    s.do("crop e 0 0 400 200 100 50 200 100 200 200 400 200")
    for x, y, color in ((198, 300, BLACK), (202, 300, GREEN),
                        (598, 300, GREEN), (602, 300, BLACK),
                        (400, 198, BLACK), (400, 402, BLACK)):
        equal(s.pixel(x, y), color)


def test_video_goes_with_the_player(s):
    player, _ = play(s)
    s.do("region e 0 0 320 180 0 0 1280 720")
    s.do("attach i v", app=player)
    equal(s.pixel(640, 360), GREEN)
    equal(s.do("detach i v", app=player), ["i detached"])
    equal(s.pixel(640, 360), BLACK)
    s.do("attach i v", app=player)
    equal(s.pixel(640, 360), GREEN)
    player.kill()
    player.wait()
    time.sleep(0.3)
    equal(s.pixel(640, 360), BLACK)


def test_video_goes_with_the_app(s):
    player, _ = play(s)
    s.do("region e 0 0 320 180 0 0 1280 720")
    s.do("attach i v", app=player)
    s.do("unexport e", "destroy a")
    equal(s.pixel(640, 360), BLACK)
    # The player hears of it, and what it still sends does no harm.
    equal(s.do(app=player)[-1], "i detached")
    s.do("detach i v", "align i 0", "punch i", "unimport i", app=player)


def test_app_closes_its_window_before_the_video(s):
    player, _ = play(s)
    s.do("region e 0 0 320 180 0 0 1280 720")
    s.do("attach i v", app=player)
    s.do("destroy a", "region e 0 0 320 180 0 0 100 100", "unexport e")
    equal(s.pixel(50, 50), BLACK)
    s.do("map v", "unimport i", "destroy v", app=player)


def test_unknown_video_window_is_an_error(s):
    other = s.connect()
    s.do(app=other)
    try:
        s.do("import i _Window_Id_99", app=other)
    except AssertionError:
        return
    raise AssertionError("import of an unknown window was accepted")


def test_punch_through_is_answered(s):
    player, _ = play(s)
    equal(s.do("punch i", app=player), ["i punch MAIN"])
    s.do("unexport e")
    assert "i unpunch MAIN" in s.do(app=player)


def test_input_manager_answers(s):
    assert "cursor 0" in s.do()
    equal(s.do("seat"), ["seat 0 '' 0 0"])


def test_group_member_is_not_shown_on_its_own(s):
    s.do()
    s.window("a", CARD, RED)
    s.do("group g a app.a", "layer l g top 1")
    other = s.connect()
    s.do(app=other)
    equal(s.do("new m webos 200 200 00ff00", "join j app.a", "enter j m top",
               "map m", app=other), [])
    equal(s.do(), ["l attached"])
    equal(s.pixel(640, 360), RED)
    # Once it leaves, it is an app like any other.
    events = s.do("leave j m", app=other)
    assert any("state" in e for e in events), events
    assert "l detached" in s.do()
    equal(s.pixel(640, 360), GREEN)


def test_group_owner_goes_first(s):
    s.do()
    owner = s.connect()
    s.do(app=owner)
    s.do("new a webos 1280 720 ff0000", "map a", "group g a app.a",
         "layer l g top 1", app=owner)
    s.do("new m webos 200 200 00ff00", "join j app.a", "enter j m top",
         "map m")
    owner.kill()
    owner.wait()
    time.sleep(0.3)
    assert "j owner destroyed" in s.do()
    s.do("drop j", "destroy m")
    # The name is free for a new group.
    s.window("b", CARD, BLUE)
    s.do("group h b app.a")


def test_group_layer_goes_first(s):
    s.do()
    s.window("a", CARD, RED)
    s.do("group g a app.a", "layer l g top 1")
    s.do("new m webos 200 200 00ff00", "join j app.a", "enter j m top",
         "drop l", "drop g", "destroy a", "leave j m", "drop j", "destroy m")
    s.window("b", CARD, BLUE)
    equal(s.pixel(640, 360), BLUE)


def test_group_that_does_not_exist(s):
    s.do()
    s.window("a", CARD, RED)
    events = s.do("join j nothing", "enter j a top", "any j a")
    assert any("close" in e for e in events), events


def test_group_errors(s):
    for bad in (("group h b app.a",), ("group h a other",),
                ("layer k g top 2",), ("layer k g low 1",),
                ("enter g b top", "enter g c top"),
                ("join j app.a", "allow j 1")):
        other = s.connect()
        s.do(app=other)
        s.do("new a plain 9 9 000000", "new b plain 9 9 000000",
             "new c plain 9 9 000000", "group g a app.a", "layer l g top 1",
             app=other)
        try:
            s.do(*bad, app=other)
        except AssertionError:
            other.wait(5)
            continue
        raise AssertionError(f"{bad} was accepted")


def test_keys_go_to_the_app(s):
    s.window("a", CARD, RED)
    s.window("b", CARD, GREEN)
    s.press(KEY_A)
    equal(s.do(), ["b key 30 1", "b key 30 0"])


def test_home_key(s):
    s.window("a", CARD, RED)
    s.press(KEY_SUPER)
    equal(s.launched(), [HOME])
    s.window("h", SYSTEM_UI, BLUE, app_id=HOME)
    s.press(KEY_SUPER)
    assert "h close" in s.do()
    equal(s.launched(), [HOME])


def test_home_key_keeps_home_without_an_app(s):
    s.window("h", SYSTEM_UI, BLUE, app_id=HOME)
    s.press(KEY_SUPER)
    assert "h close" not in s.do()


def test_settings_key(s):
    s.window("a", CARD, RED)
    s.press(KEY_F1)
    equal(s.launched(), ["com.palm.app.settings"])
    s.window("x", OVERLAY, GREEN, app_id="com.palm.app.settings")
    equal(s.pixel(5, 5), GREEN)
    s.press(KEY_F1)
    assert "x close" in s.do()
    equal(s.pixel(5, 5), RED)


STATUSBAR = "com.webos.app.statusbar"


def is_arrow_at(s, color, x, y):
    left, top, right, bottom = s.others(color)
    assert 0 <= x - left < 8 and 0 <= y - top < 8, (left, top)
    assert 8 < right - left < 40 and 8 < bottom - top < 40, (right, bottom)


def test_enter_comes_with_a_motion(s):
    s.do("show-motion")
    s.window("a", CARD, RED)
    s.feed("motion 300 200")
    s.do()
    s.window("k", OVERLAY, BLUE, size=(WIDTH, HEIGHT))
    time.sleep(0.1)
    equal(s.do(), ["motion 300 200"])  # though the mouse did not move


def test_system_cursor(s):
    s.feed("motion 300 200")
    is_arrow_at(s, BLACK, 300, 200)  # nothing below it
    s.window("a", CARD, RED)
    is_arrow_at(s, RED, 300, 200)
    s.feed("motion 700 400")
    is_arrow_at(s, RED, 700, 400)


def test_cursor_of_the_app(s):
    s.window("a", CARD, RED)
    s.feed("motion 300 200")
    s.do("surface c 10 10 00ff00", "cursor c 5 5", "map c")
    equal(s.others(RED), (295, 195, 305, 205))
    s.feed("motion 400 300")
    equal(s.others(RED), (395, 295, 405, 305))


def test_reserved_hotspots(s):
    s.window("a", CARD, RED)
    s.feed("motion 300 200")
    s.do("surface c 10 10 00ff00", "map c", "cursor c 254 254")
    equal(s.others(RED), None)
    s.feed("motion 400 300")
    equal(s.others(RED), None)
    s.do("map c")  # a new picture does not make it visible
    equal(s.others(RED), None)
    s.do("cursor c 255 255")
    is_arrow_at(s, RED, 400, 300)
    s.do("cursor c 5 5")
    equal(s.others(RED), (395, 295, 405, 305))
    s.do("surface d 10 10 00ff00", "cursor d 254 254", "map d")
    equal(s.others(RED), None)


def test_null_cursor_is_the_arrow(s):
    s.window("a", CARD, RED)
    s.feed("motion 300 200")
    s.do("nocursor 1")
    is_arrow_at(s, RED, 300, 200)


def test_hidden_cursor_is_only_for_its_app(s):
    s.window("a", CARD, RED)
    s.feed("motion 300 200")
    s.do("surface c 10 10 00ff00", "map c", "cursor c 254 254")
    equal(s.others(RED), None)
    s.window("b", CARD, GREEN, app=s.connect())
    time.sleep(0.1)  # the app is pointed at once it was drawn
    is_arrow_at(s, GREEN, 300, 200)


def test_swipe_up_from_the_bottom_opens_home(s):
    s.window("a", CARD, RED)
    s.feed("touch 0 5 5", "touch 2 5 5")  # so that there is a touch screen
    s.do()
    s.feed("touch 0 600 715", "touch 1 600 650", "touch 1 600 611")
    equal(s.launched(), [])
    s.feed("touch 1 600 608", "touch 1 600 400", "touch 2 0 0")
    equal(s.launched(), [HOME])
    equal(s.do(), [])  # the app noticed nothing


def test_swipe_down_from_the_top_opens_the_status_bar(s):
    s.window("a", CARD, RED)
    s.feed("touch 0 600 9", "touch 1 600 101", "touch 2 0 0")
    equal(s.launched(), [STATUSBAR])


def test_touch_reaches_the_app(s):
    s.window("a", CARD, RED, size=(640, 360))  # shown at twice the size
    s.feed("touch 0 600 300", "touch 2 0 0")
    s.do()
    s.feed("touch 0 600 300", "touch 1 600 10", "touch 1 600 700",
           "touch 2 0 0")
    equal(s.do(), ["a touch 300 150", "touch to 300 5", "touch to 300 350",
                   "touch up"])
    equal(s.launched(), [])


def test_edges_work_with_the_mouse(s):
    s.window("a", CARD, RED)
    s.feed("motion 600 715", "button 1", "motion 600 500", "button 0")
    equal(s.launched(), [HOME])
    equal(s.do(), [])
    s.feed("motion 600 500", "button 1", "button 0")
    equal(s.do(), ["button 1", "button 0"])


def test_hidden_apps_keep_drawing(s):
    s.window("a", CARD, RED)
    s.window("b", CARD, GREEN)
    s.window("x", OVERLAY, BLUE)
    s.do("new p plain 9 9 000000", "map p")
    for name in "abxp":  # behind another app, below an overlay, on top, nowhere
        s.do(f"frame {name}")
        time.sleep(0.1)
        equal(s.do(), [f"{name} frame"])
    # Not again and again without a new frame.
    time.sleep(0.1)
    equal(s.do(), [])


def ime(s, size=(1280, 200), color=WHITE):
    """An on-screen keyboard, a client of its own."""
    keyboard = s.connect()
    s.do("ime 0", f"new k plain {size[0]} {size[1]} {color:06x}", "panel k",
         app=keyboard)
    return keyboard


def test_typing_with_the_on_screen_keyboard(s):
    keyboard = ime(s)
    s.window("a", CARD, RED)
    equal(s.do("text t", "text-on t a", "text-type t 7 5",
               "text-around t abc", "text-show t"), ["t enter"])
    equal(s.do(app=keyboard),
          ["ime activate", "ctx type 7 5", "ctx around abc", "ime show"])
    s.do("map k", app=keyboard)
    equal(s.pixel(640, 519), RED)
    equal(s.pixel(640, 521), WHITE)
    # The app hears where the keyboard is, and keeps the focus.
    equal(s.do(), ["t panel 1", "t rect 0 520 1280 200"])
    s.do("ime-commit hello", app=keyboard)
    equal(s.do(), ["t text hello"])
    s.press(KEY_A)
    equal(s.do(), ["a key 30 1", "a key 30 0"])
    equal(s.do("text-hide t", "text-off t"), ["t panel 0", "t leave"])
    equal(s.do(app=keyboard), ["ime hide", "ime deactivate"])
    s.do("unmap k", "ime-drop", app=keyboard)
    equal(s.pixel(640, 521), RED)


def test_on_screen_keyboard_takes_the_keys(s):
    keyboard = ime(s)
    s.window("a", CARD, RED)
    s.do("text t", "text-on t a")
    equal(s.do(app=keyboard), ["ime activate"])
    equal(s.do("ime-grab", app=keyboard), ["grab mods 0"])
    s.press(KEY_A)
    equal(s.do(), [])
    equal(s.do(app=keyboard), ["grab key 30 1", "grab key 30 0"])
    s.press(KEY_SUPER)  # still belongs to the system
    equal(s.launched(), [HOME])
    s.do(app=keyboard)
    s.do("text-off t")
    s.press(KEY_A)
    equal(s.do(), ["a key 30 1", "a key 30 0"])


def test_text_input_ends_with_the_focus(s):
    keyboard = ime(s)
    s.window("a", CARD, RED)
    s.do("text t", "text-on t a")
    s.do("map k", app=keyboard)
    events = s.window("b", CARD, GREEN)
    assert "t leave" in events and "t panel 0" in events, events
    equal(s.pixel(640, 600), GREEN)
    events = s.do(app=keyboard)
    assert "ime deactivate" in events and "k close" not in events, events
    # An app without the focus gets no keyboard.
    equal(s.do("text u", "text-on u a"), ["u leave"])
    equal(s.do(app=keyboard), [])


def test_keyboard_where_the_app_wants_it(s):
    keyboard = ime(s, size=(400, 100))
    s.window("a", CARD, RED, size=(640, 360))  # shown at twice the size
    s.do("text t", "text-rect t 100 50 200 50", "text-on t a")
    s.do("map k", app=keyboard)
    assert "t rect 200 100 400 100" in s.do()
    for x, y, color in ((198, 150, RED), (203, 150, WHITE),
                        (597, 150, WHITE), (603, 150, RED),
                        (400, 97, RED), (400, 197, WHITE), (400, 203, RED)):
        equal(s.pixel(x, y), color)
    equal(s.do("text-norect t"), ["t rect 0 620 1280 100"])
    equal(s.pixel(640, 700), WHITE)


def test_on_screen_keyboard_that_dies(s):
    keyboard = ime(s)
    s.window("a", CARD, RED)
    s.do("text t", "text-on t a")
    s.do("map k", app=keyboard)
    s.do("ime-grab", app=keyboard)
    s.do()
    keyboard.kill()
    keyboard.wait()
    time.sleep(0.3)
    events = s.do("text-around t abc", "text-show t")
    assert "t leave" in events, events
    s.press(KEY_A)
    equal(s.do("text-off t"), ["a key 30 1", "a key 30 0"])
    # The next one works again.
    keyboard = ime(s)
    equal(s.do("text u", "text-on u a"), ["u enter"])
    equal(s.do(app=keyboard), ["ime activate"])


def test_app_that_dies_while_typing(s):
    keyboard = ime(s)
    other = s.connect()
    s.do(app=other)
    s.window("a", CARD, RED, app=other)
    s.do("text t", "text-on t a", app=other)
    s.do(app=keyboard)
    s.do("ime-grab", app=keyboard)
    other.kill()
    other.wait()
    time.sleep(0.3)
    equal(s.do(app=keyboard), ["ime deactivate"])
    equal(s.do("ime-commit late", "ime-drop", app=keyboard), [])
    s.window("b", CARD, GREEN)
    s.press(KEY_A)
    equal(s.do(), ["b key 30 1", "b key 30 0"])


def test_restricted_app_gets_no_keyboard(s):
    keyboard = ime(s)
    s.window("r", RESTRICTED, RED)
    s.do("text t", "text-on t r")
    equal(s.do("map k", app=keyboard), [])
    equal(s.pixel(640, 600), RED)


def test_no_keyboard_at_all(s):
    s.window("a", CARD, RED)
    equal(s.do("text t", "text-on t a", "text-show t", "text-off t"), [])


def test_weston_stops_with_apps_open(s):
    player, _ = play(s)
    s.do("region e 0 0 320 180 0 0 1280 720")
    s.do("attach i v", app=player)
    s.window("x", OVERLAY, RED, role="xdg")
    s.weston.terminate()
    equal(s.weston.wait(10), 0)
    s.stopped = True


def test_app_that_dies(s):
    s.window("a", CARD, RED)
    other = s.connect()
    s.do(app=other)
    s.window("b", CARD, GREEN, app=other)
    s.window("q", POPUP, WHITE, size=(9, 9), app=other)
    other.kill()
    other.wait()
    time.sleep(0.3)
    equal(s.do("state a 3"), ["a state 1", "a state 3", "a enter"])
    equal(s.pixel(5, 5), RED)


def main():
    weston, shell, client, *names = sys.argv[1:]
    tests = {n[5:]: f for n, f in globals().items() if n.startswith("test_")}
    failed = 0
    for name in names or tests:
        session = Session(weston, os.path.abspath(shell), client)
        try:
            tests[name](session)
            session.close()
            print("ok  ", name)
        except Exception as error:  # report it and go on with the next
            failed += 1
            print("FAIL", name, "-", type(error).__name__, error)
            print("    " + session.log()[-900:].replace("\n", "\n    "))
            for process in session.clients + [session.weston]:
                process.kill()
    print(f"{len(names or tests) - failed} passed, {failed} failed")
    return failed != 0


sys.exit(main())
