# GDI and USER counts

Before the guard and before the reading it asserts, a GDI count test runs `SettleGdi`
(`gdi_settle.h`). It pumps until, for 5 s, the GDI count has not changed, no window of the UI thread
has painted and no `Button` window has received a message other than `WM_TIMER`, at most three
holds. A stable count alone is not enough: uxtheme keeps the DCs and bitmaps of buffered paints and
animations (comctl32's buttons take that path) in a cache that a timer clears some time after their
last use, and a paint can reuse a cached buffer with no count change.

Any message but `WM_TIMER` to a button restarts the hold, since a button also paints directly from a
state change such as `WM_ENABLE`. Not seen: a window of another class drawing outside a paint
message, and a button drawing from `WM_TIMER`. `QI_GUI_SETTLE_HOLD_MS=<ms>` sets the hold for a
diagnostic run, and every settle then prints its text.

A worker that builds an icon cache becomes a GUI thread on its first `user32` call and keeps the
USER objects Windows gives a GUI thread (assumed one per thread, for the thread's life), so the
count tests make the held CPU workers GUI threads before their guard and record the USER count's
change as the XML property `gui_thread_user_objects`. Each settle's count change, and each count
failure from the guard to the reading, also give the change in the process's GUI threads
(`GuiThreads`) and each GUI thread that ended: id, name and the module of its start address.

Every test that settles holds its counts in a `CountsGuard`. `ExpectFlat` requires GDI back at its
baseline and discounts two USER changes; any other change fails:

- -N when exactly N GUI threads ended, none named `qi-` and each starting in a module other than the
  test executable (`EndedThreadsAccountFor`). Observed in Release runs: USER -1 while one GUI thread
  of `ntdll.dll` ended. Assumed: the thread was one the system created and ended on an idle
  timeout.
- +N when exactly N `qi-` threads are GUI threads now and were not at the guard's construction
  (`BecameGuiThreadsAccountFor`): threads that ran then and became GUI threads
  (`BecameGuiThreads`), and threads started since (`StartedGuiThreads`), which a Workers pool does
  on demand when its queue passes its idle threads. A worker becomes one at its first dispatcher
  post that calls `PostMessageW`. Which pool thread that is varies: idle pool threads wait on one
  condition variable and `notify_one` wakes either, and `Win32Dispatcher::Post` calls
  `PostMessageW` only when no wake is pending. Observed in Debug on the Handles tab switch test:
  USER +1 while `qi-io-2` became a GUI thread; in both presets on the theme switch test, USER +1
  with a new `qi-io-2` a GUI thread at its first sighting. `GuiThreadCalibrationTest` measures
  the +1 per conversion.

A count failure names the threads of each kind.

Under `QI_GUI_STALLS` a GDI count test also writes a delta other than 0 to the file
(`RecordGdiReading`), and `gui-stalls` lists from the trace (`scripts/qi-gdi.wprp`) each object
whose ownership by the test process changed between the guard and the reading.
