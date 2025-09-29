#include "wm.hpp"
extern "C" {
#include <X11/Xutil.h>
}
#include <cstring>
#include <algorithm>
#include <ctime>
#include <sys/select.h>
#include <unistd.h>
#include <glog/logging.h>
#include "configuration.hpp"

using ::std::max;
using ::std::mutex;
using ::std::string;
using ::std::unique_ptr;

bool WindowManager::wm_detected_;
mutex WindowManager::wm_detected_mutex_;

unique_ptr<WindowManager> WindowManager::Create(const string& display_str) {
  // 1. Open X display.
  const char* display_c_str =
        display_str.empty() ? nullptr : display_str.c_str();
  Display* display = XOpenDisplay(display_c_str);
  if (display == nullptr) {
    LOG(ERROR) << "Failed to open X display " << XDisplayName(display_c_str);
    return nullptr;
  }
  // 2. Construct WindowManager instance.
  return unique_ptr<WindowManager>(new WindowManager(display));
}

WindowManager::WindowManager(Display* display)
    : display_(CHECK_NOTNULL(display)),
      root_(DefaultRootWindow(display_)),
      WM_PROTOCOLS(XInternAtom(display_, "WM_PROTOCOLS", false)),
      WM_DELETE_WINDOW(XInternAtom(display_, "WM_DELETE_WINDOW", false)),
      bar_(0),
      bar_gc_(0),
      font_(nullptr),
      bar_height_(20) {
}

WindowManager::~WindowManager() {
  if (font_) {
    XFreeFont(display_, font_);
  }
  if (bar_gc_) {
    XFreeGC(display_, bar_gc_);
  }
  if (bar_) {
    XDestroyWindow(display_, bar_);
  }
  XCloseDisplay(display_);
}

// Draw the bar: list open application titles and current time.
void WindowManager::DrawBar() {
  if (!bar_ || !bar_gc_ || !font_) return;

  // Clear the bar’s background
  XClearWindow(display_, bar_);

  int sw = XDisplayWidth(display_, DefaultScreen(display_));
  int offset_x = 5;
  int text_y = bar_height_ - 5;  // baseline near bottom of bar

  // Draw each client window’s title (truncate if it runs into clock area)
  for (std::map<Window, Window>::iterator it = clients_.begin();
       it != clients_.end(); ++it) {
    Window client = it->first;
    // Fetch window name
    char* name = nullptr;
    if (XFetchName(display_, client, &name) && name) {
      int len = std::strlen(name);
      int text_width = XTextWidth(font_, name, len);
      // If too long (leaves less than ~100px for clock), truncate
      if (offset_x + text_width + 100 > sw) {
        int max_chars = (sw - offset_x - 100) / 8;  // approximation: 8px per char
        if (max_chars > 0 && len > max_chars) {
          name[max_chars - 3] = '.';
          name[max_chars - 2] = '.';
          name[max_chars - 1] = '.';
          len = max_chars;
        }
      }
      XDrawString(display_, bar_, bar_gc_, offset_x, text_y, name, len);
      offset_x += XTextWidth(font_, name, len) + 15;
      XFree(name);
    }
  }

  // Draw current time on right
  std::time_t t = std::time(nullptr);
  char timestr[64];
  std::strftime(timestr, sizeof(timestr), "%H:%M:%S", std::localtime(&t));
  int twidth = XTextWidth(font_, timestr, std::strlen(timestr));
  int tx = sw - twidth - 5;
  XDrawString(display_, bar_, bar_gc_, tx, text_y, timestr, std::strlen(timestr));
}

void WindowManager::Run() {
  // 1. Initialization.
  //   a. Select events on root window. Use a special error handler so we can
  //   exit gracefully if another window manager is already running.
  {
    ::std::lock_guard<mutex> lock(wm_detected_mutex_);

    wm_detected_ = false;
    XSetErrorHandler(&WindowManager::OnWMDetected);
    XSelectInput(
        display_,
        root_,
        SubstructureRedirectMask | SubstructureNotifyMask);
    XSync(display_, false);
    if (wm_detected_) {
      LOG(ERROR) << "Detected another window manager on display "
                 << XDisplayString(display_);
      return;
    }
  }
  //   b. Set error handler.
  XSetErrorHandler(&WindowManager::OnXError);

  // ─── Create and map the top bar window ───
  {
    int sw = XDisplayWidth(display_, DefaultScreen(display_));
    // Create override-redirect window at top of screen
    bar_ = XCreateSimpleWindow(
        display_,
        root_,
        0, 0,
        sw, bar_height_,
        0,               // no border
        0x333333,        // border color unused
        0x333333);       // dark gray background

    // Listen for Expose so we know when to redraw
    XSelectInput(display_, bar_, ExposureMask);

    // Create a GC for white text on dark gray
    XGCValues gv;
    gv.foreground = WhitePixel(display_, DefaultScreen(display_));
    gv.background = 0x333333;
    bar_gc_ = XCreateGC(display_, bar_, GCForeground | GCBackground, &gv);

    // Load a fixed-width font for simplicity
    font_ = XLoadQueryFont(display_, "fixed");
    if (font_) {
      XSetFont(display_, bar_gc_, font_->fid);
    }

    XMapWindow(display_, bar_);
    XSync(display_, False);
  }

  // ─── Grab Alt+Return and Alt+D on the root window ───
  XGrabKey(
      display_,
      XKeysymToKeycode(display_, XK_Return),
      Mod1Mask,
      root_,
      False,
      GrabModeAsync,
      GrabModeAsync);
  XGrabKey(
      display_,
      XKeysymToKeycode(display_, XK_d),
      Mod1Mask,
      root_,
      False,
      GrabModeAsync,
      GrabModeAsync);
  XSync(display_, False);

  //   c. Grab X server to prevent windows from changing under us.
  XGrabServer(display_);
  //   d. Reparent existing top-level windows.
  //     i. Query existing top-level windows.
  Window returned_root, returned_parent;
  Window* top_level_windows;
  unsigned int num_top_level_windows;
  CHECK(XQueryTree(
      display_,
      root_,
      &returned_root,
      &returned_parent,
      &top_level_windows,
      &num_top_level_windows));
  CHECK_EQ(returned_root, root_);
  //     ii. Frame each top-level window.
  for (unsigned int i = 0; i < num_top_level_windows; ++i) {
    Frame(top_level_windows[i], true);
  }
  //     iii. Free top-level window array.
  XFree(top_level_windows);
  //   e. Ungrab X server.
  XUngrabServer(display_);

  // 2. Main event loop with timed redraw for the clock
  int xfd = ConnectionNumber(display_);
  while (true) {
    fd_set fds;
    FD_ZERO(&fds);
    FD_SET(xfd, &fds);
    timeval tv = { 1, 0 };  // 1-second timeout
    int ret = select(xfd + 1, &fds, nullptr, nullptr, &tv);
    if (ret < 0) {
      perror("select");
      break;
    }
    if (ret == 0) {
      // Timeout: no X event arrived for 1 second → redraw bar (updates clock)
      DrawBar();
      continue;
    }
    // There is data on the X connection; handle all pending events
    while (XPending(display_)) {
      XEvent e;
      XNextEvent(display_, &e);
      LOG(INFO) << "Received event: " << ToString(e);

      switch (e.type) {
        case CreateNotify:
          OnCreateNotify(e.xcreatewindow);
          break;
        case DestroyNotify:
          OnDestroyNotify(e.xdestroywindow);
          break;
        case ReparentNotify:
          OnReparentNotify(e.xreparent);
          break;
        case MapNotify:
          OnMapNotify(e.xmap);
          break;
        case UnmapNotify:
          OnUnmapNotify(e.xunmap);
          break;
        case ConfigureNotify:
          OnConfigureNotify(e.xconfigure);
          break;
        case MapRequest:
          OnMapRequest(e.xmaprequest);
          break;
        case ConfigureRequest:
          OnConfigureRequest(e.xconfigurerequest);
          break;
        case ButtonPress:
          OnButtonPress(e.xbutton);
          break;
        case ButtonRelease:
          OnButtonRelease(e.xbutton);
          break;
        case MotionNotify:
          // Skip already-pending MotionNotify events
          while (XCheckTypedWindowEvent(
              display_, e.xmotion.window, MotionNotify, &e)) {}
          OnMotionNotify(e.xmotion);
          break;
        case KeyPress:
          OnKeyPress(e.xkey);
          break;
        case KeyRelease:
          OnKeyRelease(e.xkey);
          break;
        case EnterNotify:
          {
            // Focus-follows-mouse: raise & focus any client we enter
            Window entered = e.xcrossing.window;
            auto it = clients_.find(entered);
            if (it != clients_.end()) {
              Window client = it->first;
              Window frame  = it->second;
              XRaiseWindow(display_, frame);
              XSetInputFocus(display_, client, RevertToPointerRoot, CurrentTime);
            }
          }
          break;
        case Expose:
          if (e.xexpose.window == bar_) {
            DrawBar();
          }
          break;
        default:
          LOG(WARNING) << "Ignored event";
      }
      // After handling this event, redraw bar
      DrawBar();
    }
  }
}

void WindowManager::Frame(Window w, bool was_created_before_window_manager) {
  const unsigned int BORDER_WIDTH = 3;
  const unsigned long BORDER_COLOR = 0xff0000;
  const unsigned long BG_COLOR = 0x0000ff;

  CHECK(!clients_.count(w));

  XWindowAttributes x_window_attrs;
  CHECK(XGetWindowAttributes(display_, w, &x_window_attrs));

  if (was_created_before_window_manager) {
    if (x_window_attrs.override_redirect ||
        x_window_attrs.map_state != IsViewable) {
      return;
    }
  }

  // Shift the window down by bar_height_ so it’s never behind the bar
  const Window frame = XCreateSimpleWindow(
      display_,
      root_,
      x_window_attrs.x,
      x_window_attrs.y + bar_height_,
      x_window_attrs.width,
      x_window_attrs.height - bar_height_,
      BORDER_WIDTH,
      BORDER_COLOR,
      BG_COLOR);

  // Also listen for EnterNotify so focus-follows-mouse works on frames
  XSelectInput(
      display_,
      frame,
      SubstructureRedirectMask | SubstructureNotifyMask | EnterWindowMask);

  XAddToSaveSet(display_, w);
  XReparentWindow(display_, w, frame, 0, 0);
  XMapWindow(display_, frame);
  clients_[w] = frame;

  // Move (Alt+Left) and resize (Alt+Right) grabs
  XGrabButton(
      display_,
      Button1,
      Mod1Mask,
      w,
      false,
      ButtonPressMask | ButtonReleaseMask | ButtonMotionMask,
      GrabModeAsync,
      GrabModeAsync,
      None,
      None);
  XGrabButton(
      display_,
      Button3,
      Mod1Mask,
      w,
      false,
      ButtonPressMask | ButtonReleaseMask | ButtonMotionMask,
      GrabModeAsync,
      GrabModeAsync,
      None,
      None);

  // Alt+F4 to close, Alt+Tab to switch
  XGrabKey(
      display_,
      XKeysymToKeycode(display_, XK_F4),
      Mod1Mask,
      w,
      false,
      GrabModeAsync,
      GrabModeAsync);
  XGrabKey(
      display_,
      XKeysymToKeycode(display_, XK_Tab),
      Mod1Mask,
      w,
      false,
      GrabModeAsync,
      GrabModeAsync);

  // Alt+Return to spawn xterm, Alt+D to run rofi
  XGrabKey(
      display_,
      XKeysymToKeycode(display_, XK_Return),
      Mod1Mask,
      w,
      false,
      GrabModeAsync,
      GrabModeAsync);
  XGrabKey(
      display_,
      XKeysymToKeycode(display_, XK_d),
      Mod1Mask,
      w,
      false,
      GrabModeAsync,
      GrabModeAsync);

  // Alt+F11 to toggle fullscreen (basic)
  XGrabKey(
      display_,
      XKeysymToKeycode(display_, XK_F11),
      Mod1Mask,
      w,
      false,
      GrabModeAsync,
      GrabModeAsync);

  LOG(INFO) << "Framed window " << w << " ["
            << x_window_attrs.width << "x" << (x_window_attrs.height - bar_height_)
            << "]";
}

void WindowManager::Unframe(Window w) {
  CHECK(clients_.count(w));
  const Window frame = clients_[w];
  XUnmapWindow(display_, frame);
  XReparentWindow(display_, w, root_, 0, 0);
  XRemoveFromSaveSet(display_, w);
  XDestroyWindow(display_, frame);
  clients_.erase(w);
  LOG(INFO) << "Unframed window " << w << " [frame destroyed]";
}

void WindowManager::OnCreateNotify(const XCreateWindowEvent& e) {}

void WindowManager::OnDestroyNotify(const XDestroyWindowEvent& e) {
  // Remove from map so bar stops listing it
  if (clients_.count(e.window)) {
    clients_.erase(e.window);
  }
}

void WindowManager::OnReparentNotify(const XReparentEvent& e) {}

void WindowManager::OnMapNotify(const XMapEvent& e) {}

void WindowManager::OnUnmapNotify(const XUnmapEvent& e) {
  if (!clients_.count(e.window)) {
    LOG(INFO) << "Ignore UnmapNotify for non-client window " << e.window;
    return;
  }
  if (e.event == root_) {
    LOG(INFO) << "Ignore UnmapNotify for reparented pre-existing window "
              << e.window;
    return;
  }
  Unframe(e.window);
}

void WindowManager::OnConfigureNotify(const XConfigureEvent& e) {}

void WindowManager::OnMapRequest(const XMapRequestEvent& e) {
  Frame(e.window, false);
  XMapWindow(display_, e.window);
}

void WindowManager::OnConfigureRequest(const XConfigureRequestEvent& e) {
  XWindowChanges changes;
  changes.x = e.x;
  changes.y = e.y + bar_height_;
  changes.width = e.width;
  changes.height = e.height - bar_height_;
  changes.border_width = e.border_width;
  changes.sibling = e.above;
  changes.stack_mode = e.detail;
  if (clients_.count(e.window)) {
    const Window frame = clients_[e.window];
    XConfigureWindow(display_, frame, e.value_mask, &changes);
    LOG(INFO) << "Resize [" << frame << "] to "
              << e.width << "x" << (e.height - bar_height_);
  }
  XConfigureWindow(display_, e.window, e.value_mask, &changes);
  LOG(INFO) << "Resize " << e.window << " to "
            << e.width << "x" << (e.height - bar_height_);
}

void WindowManager::OnButtonPress(const XButtonEvent& e) {
  CHECK(clients_.count(e.window));
  const Window frame = clients_[e.window];

  XWindowAttributes geo;
  XGetWindowAttributes(display_, frame, &geo);
  drag_start_pos_.x = e.x_root;
  drag_start_pos_.y = e.y_root;
  drag_start_frame_pos_.x = geo.x;
  drag_start_frame_pos_.y = geo.y;
  drag_start_frame_size_.width = geo.width;
  drag_start_frame_size_.height = geo.height;

  XRaiseWindow(display_, frame);
}

void WindowManager::OnButtonRelease(const XButtonEvent& e) {}

void WindowManager::OnMotionNotify(const XMotionEvent& e) {
  CHECK(clients_.count(e.window));
  const Window frame = clients_[e.window];
  int dx = e.x_root - drag_start_pos_.x;
  int dy = e.y_root - drag_start_pos_.y;

  if (e.state & Button1Mask) {
    XMoveWindow(
        display_,
        frame,
        drag_start_frame_pos_.x + dx,
        drag_start_frame_pos_.y + dy);
  } else if (e.state & Button3Mask) {
    int new_w = max(drag_start_frame_size_.width + dx, 1);
    int new_h = max(drag_start_frame_size_.height + dy, 1);
    XResizeWindow(display_, frame, new_w, new_h);
    XResizeWindow(display_, e.window, new_w, new_h);
  }
}

void WindowManager::OnKeyPress(const XKeyEvent& e) {
  // alt + f4: close
  if ((e.state & Mod1Mask) &&
      (e.keycode == XKeysymToKeycode(display_, XK_F4))) {
    Atom* protocols;
    int n;
    if (XGetWMProtocols(display_, e.window, &protocols, &n) &&
        (std::find(protocols, protocols + n, WM_DELETE_WINDOW) !=
         protocols + n)) {
      LOG(INFO) << "Gracefully deleting window " << e.window;
      XEvent msg;
      memset(&msg, 0, sizeof(msg));
      msg.xclient.type = ClientMessage;
      msg.xclient.message_type = WM_PROTOCOLS;
      msg.xclient.window = e.window;
      msg.xclient.format = 32;
      msg.xclient.data.l[0] = WM_DELETE_WINDOW;
      CHECK(XSendEvent(display_, e.window, false, 0, &msg));
    } else {
      LOG(INFO) << "Killing window " << e.window;
      XKillClient(display_, e.window);
    }
  }
  // alt + tab: switch
  else if ((e.state & Mod1Mask) &&
           (e.keycode == XKeysymToKeycode(display_, XK_Tab))) {
    auto it = clients_.find(e.window);
    CHECK(it != clients_.end());
    ++it;
    if (it == clients_.end()) it = clients_.begin();
    XRaiseWindow(display_, it->second);
    XSetInputFocus(display_, it->first, RevertToPointerRoot, CurrentTime);
  }
  // alt + return: spawn xterm
  else if ((e.state & Mod1Mask) &&
           (e.keycode == XKeysymToKeycode(display_, XK_Return))) {
    pid_t pid = fork();
    if (pid < 0) {
      std::perror("fork");
    } else if (pid == 0) {
      execlp("xterm", "xterm", nullptr);
      std::perror("execlp xterm");
      _exit(EXIT_FAILURE);
    }
  }
  // alt + d: run rofi -show drun
  else if ((e.state & Mod1Mask) &&
           (e.keycode == XKeysymToKeycode(display_, XK_d))) {
    pid_t pid = fork();
    if (pid < 0) {
      std::perror("fork");
    } else if (pid == 0) {
      execlp("rofi", "rofi", "-show", "drun", nullptr);
      std::perror("execlp rofi");
      _exit(EXIT_FAILURE);
    }
  }
  // alt + F11: toggle fullscreen (basic)
  else if ((e.state & Mod1Mask) &&
           (e.keycode == XKeysymToKeycode(display_, XK_F11))) {
    auto it = clients_.find(e.window);
    if (it != clients_.end()) {
      Window client = it->first;
      Window frame  = it->second;
      static bool is_full = false;
      static int prev_x, prev_y, prev_w, prev_h;
      if (!is_full) {
        XWindowAttributes geo;
        XGetWindowAttributes(display_, frame, &geo);
        prev_x = geo.x; prev_y = geo.y;
        prev_w = geo.width; prev_h = geo.height;
        int sw = XDisplayWidth(display_, DefaultScreen(display_));
        int sh = XDisplayHeight(display_, DefaultScreen(display_));
        XMoveResizeWindow(display_, frame, 0, bar_height_, sw, sh - bar_height_);
        XResizeWindow(display_, client, sw, sh - bar_height_);
        is_full = true;
      } else {
        XMoveResizeWindow(display_, frame, prev_x, prev_y, prev_w, prev_h);
        XResizeWindow(display_, client, prev_w, prev_h);
        is_full = false;
      }
    }
  }
}

void WindowManager::OnKeyRelease(const XKeyEvent& e) {}

int WindowManager::OnXError(Display* display, XErrorEvent* e) {
  const int MAX_ERROR_TEXT_LENGTH = 1024;
  char error_text[MAX_ERROR_TEXT_LENGTH];
  XGetErrorText(display, e->error_code, error_text, sizeof(error_text));
  LOG(ERROR) << "Received X error:\n"
             << "    Request: " << int(e->request_code)
             << " - " << XRequestCodeToString(e->request_code) << "\n"
             << "    Error code: " << int(e->error_code)
             << " - " << error_text << "\n"
             << "    Resource ID: " << e->resourceid;
  return 0;
}

int WindowManager::OnWMDetected(Display* display, XErrorEvent* e) {
  CHECK_EQ(static_cast<int>(e->error_code), BadAccess);
  wm_detected_ = true;
  return 0;
}
