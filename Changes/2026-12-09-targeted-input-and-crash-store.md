- Hardened targeted keyboard actions and timed chords against lost foreground ownership and stale timer
  notifications. Each chord stays within one input batch and a short send cancels the sequence. Crash
  retention now prunes unpaired dumps and handles missing markers safely. Regression coverage uses a hidden
  input fixture, Zoom forwarding tests, and an isolated crash store with strict handle checks.
