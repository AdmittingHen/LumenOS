# Blockers

Format: `BLOCKER-nn` — symptom — attempts — hypothesis — status.

## BLOCKER-01 — LeakSanitizer kills lwp_demo_app at exit (open, low priority)
- **Symptom:** in `test_lwp_session`, the LVGL demo app exits correctly but its status is SIGKILL. With
  `LSAN_OPTIONS=verbosity=2` the leak checker's tracer attaches to the main thread and the process dies right after.
- **Tried:** a minimal LVGL init/deinit program under ASan exits 0; sealed memfd mappings under ASan exit 0;
  LVGL joins its draw thread on `lv_deinit`; strace is impossible (LSan refuses to run under ptrace).
- **Hypothesis:** an interaction between LSan's StopTheWorld tracer and something in the app's state at exit
  (open sockets, large shared mappings) in this VM.
- **Workaround:** the test runs the app with `detect_leaks=0`; ASan memory-error and UBSan checks stay on.
- **Next step:** check whether it reproduces on the GitHub runner; try a fake compositor in Python to bisect.
