#ifndef WM_HPP
#define WM_HPP

#include <X11/Xlib.h>
#include <map>
#include <memory>
#include <mutex>
#include <string>

class WindowManager {
 public:
  // Factory method
  static std::unique_ptr<WindowManager> Create(const std::string& display_str);

  // Entry point
  void Run();

  ~WindowManager();

 private:
  explicit WindowManager(Display* display);

  // Drawing the top bar
  void DrawBar();

  // Frame (reparent) a window
  void Frame(Window w, bool was_created_before_window_manager);
  void Unframe(Window w);

  // Event handlers
  void OnCreateNotify(const XCreateWindowEvent& e);
  void OnDestroyNotify(const XDestroyWindowEvent& e);
  void OnReparentNotify(const XReparentEvent& e);
  void OnMapNotify(const XMapEvent& e);
  void OnUnmapNotify(const XUnmapEvent& e);
  void OnConfigureNotify(const XConfigureEvent& e);
  void OnMapRequest(const XMapRequestEvent& e);
  void OnConfigureRequest(const XConfigureRequestEvent& e);
  void OnButtonPress(const XButtonEvent& e);
  void OnButtonRelease(const XButtonEvent& e);
  void OnMotionNotify(const XMotionEvent& e);
  void OnKeyPress(const XKeyEvent& e);
  void OnKeyRelease(const XKeyEvent& e);

  // X error handlers
  static int OnXError(Display* display, XErrorEvent* e);
  static int OnWMDetected(Display* display, XErrorEvent* e);

  Display* display_;
  Window root_;

  Atom WM_PROTOCOLS;
  Atom WM_DELETE_WINDOW;

  // Map from client window → frame window
  std::map<Window, Window> clients_;

  // Dragging state
  struct Position { int x, y; };
  struct Size { int width, height; };
  Position drag_start_pos_;
  Position drag_start_frame_pos_;
  Size drag_start_frame_size_;

  // Synchronization
  static bool wm_detected_;
  static std::mutex wm_detected_mutex_;

  // ── New fields for top bar ──
  Window bar_;         // The bar window (override-redirect at top)
  GC bar_gc_;          // Graphics Context for drawing in the bar
  XFontStruct* font_;  // Loaded font for bar text
  int bar_height_;     // Height of the bar in pixels
};

#endif  // WM_HPP
